#include "SceneUpscale.hpp"
#include "UpscaleCon.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "IW4x32Vk.hpp"
#include "Logger.hpp"

#include <cstdlib>
#include <cstring>
#include <string>

// IW4x-32: the renderer's upscaler interface - the mode numbers the probe answers for, and the
// answer itself. Relative because the header is the renderer's and sits one level above its src/;
// the client project needs no new include path for it.
#include "../../../iw4x32/vkrender/upscale.h"

// IW4x-32 (mvfg p2): the Vulkan renderer's frame generator, asked and told across the C seam
// (iw4x32/vkrender/src/vk_present_framegen.c). Prototypes rather than the header: that one brings
// win32.h and vulkan.h, and this project needs neither to say one number in and read one back.
// Both answers come from the renderer's own state, so a tree without the unit links against the
// two lines below and nothing else (the vkrender project drops vk_present_framegen.c when the
// mvfg module is not in the tree - premake5.lua asks the disk).
extern "C" void vk_framegen_set_enabled(int want);
extern "C" int vk_framegen_pair_ready(void);

namespace Components
{
  // IW4x-32: the settings, and the only place their ranges are written down. check_upscale.py reads
  // these four strings out of the built DLL, so a change here is seen by the check - and a range
  // that drifted out of the task's spec fails the build instead of a player's afternoon.
  const char* const SceneUpscale::CVAR_SPECS[4] = {
      "r_renderScale 0.5 2.0 1.0", // above 1.0: supersampling (UpscalePass, task 1038)
      // The temporal four are in the list because the renderer is being built to feed them; whether
      // one of them can RUN on a given machine is the renderer's answer, not this row's (ResolvePlan).
      "r_upscaler off|bilinear|fsr1|fsr2|fsr3|dlss|xess off",
      "r_sharpness 0.0 2.0 0.2",
      // The frame generator, on its own row for its own reasons (SceneUpscale.hpp): an upscaler fills a
      // frame's pixels, this fills the time between two frames. `mvfg` is the one every card can run -
      // our own Vulkan compute passes, no vendor's runtime - so it is the answer an AMD box gets while
      // fsr3's and DLSS's generation stay vendor-gated. Default off: a presented frame the game did not
      // render is something to ask for, and FrameGenActive() is false until it is.
      "r_framegen off|mvfg off",
  };

  const char* const SceneUpscale::Upscalers[SceneUpscale::MODE_COUNT] =
      {"off", "bilinear", "fsr1", "fsr2", "fsr3", "dlss", "xess"};

  const char* const SceneUpscale::FrameGenerators[SceneUpscale::FRAMEGEN_COUNT] = {"off", "mvfg"};

  // One list, three spellings: the words above, the numbers the renderer's probe takes, and the
  // count that ties them. A mode added to one and not the others fails the build here rather than
  // meaning two different things in a player's config file.
  static_assert(sizeof(SceneUpscale::Upscalers) / sizeof(SceneUpscale::Upscalers[0]) == SceneUpscale::MODE_COUNT,
                "Upscalers[] and Mode must name the same upscalers");
  // The numbers are cast on purpose: comparing two different enumeration types is deprecated in
  // C++20 (C5054), and this build treats every warning as an error.
  static_assert(static_cast<int>(SceneUpscale::MODE_OFF) == IW4X32_UPSCALE_OFF &&
                    static_cast<int>(SceneUpscale::MODE_BILINEAR) == IW4X32_UPSCALE_BILINEAR &&
                    static_cast<int>(SceneUpscale::MODE_FSR1) == IW4X32_UPSCALE_FSR1 &&
                    static_cast<int>(SceneUpscale::MODE_FSR2) == IW4X32_UPSCALE_FSR2 &&
                    static_cast<int>(SceneUpscale::MODE_FSR3) == IW4X32_UPSCALE_FSR3 &&
                    static_cast<int>(SceneUpscale::MODE_DLSS) == IW4X32_UPSCALE_DLSS &&
                    static_cast<int>(SceneUpscale::MODE_XESS) == IW4X32_UPSCALE_XESS,
                "SceneUpscale::Mode and iw4x32_upscale_mode disagree about which number is which upscaler");

  // The same tie for the generator, and the same reason: the words of CVAR_SPECS' r_framegen row, the
  // words SceneUpscale::FrameGenerators[] spells, and the numbers iw4x32/vkrender/upscale.h gives the
  // renderer must be one list. mvfg is the only generator either of us offers today, which is why
  // both lists are TWO long - and why a third name added to one side stops the build here.
  static_assert(sizeof(SceneUpscale::FrameGenerators) / sizeof(SceneUpscale::FrameGenerators[0]) ==
                    SceneUpscale::FRAMEGEN_COUNT,
                "FrameGenerators[] and FrameGenerator must name the same generators");
  static_assert(static_cast<int>(SceneUpscale::FRAMEGEN_OFF) == IW4X32_FRAMEGEN_OFF &&
                    static_cast<int>(SceneUpscale::FRAMEGEN_MVFG) == IW4X32_FRAMEGEN_MVFG &&
                    SceneUpscale::FRAMEGEN_COUNT == IW4X32_FRAMEGEN_COUNT,
                "SceneUpscale::FrameGenerator and iw4x32_framegen disagree about which number is which");
  static_assert(IW4X32_FRAMEGEN_COUNT == 2,
                "r_framegen's value list in CVAR_SPECS and iw4x32_framegen_names must be the same list");

  Dvar::Var SceneUpscale::RenderScale;
  Dvar::Var SceneUpscale::Upscaler;
  Dvar::Var SceneUpscale::Sharpness;
  Dvar::Var SceneUpscale::FrameGen;

  bool SceneUpscale::ParseSpec(const char* spec, Spec& out)
  {
    out.numeric = false;
    out.values.clear();

    std::string text(spec);
    const auto firstSpace = text.find(' ');

    if (firstSpace == std::string::npos)
    {
      return false;
    }

    out.name = text.substr(0, firstSpace);
    std::string rest = text.substr(firstSpace + 1);

    // "a|b|c default" or "min max default": the value list is the field that holds a '|'.
    std::vector<std::string> fields;
    for (std::size_t at = 0; at <= rest.size();)
    {
      auto next = rest.find(' ', at);
      if (next == std::string::npos)
      {
        next = rest.size();
      }
      if (next > at)
      {
        fields.push_back(rest.substr(at, next - at));
      }
      at = next + 1;
    }

    // A string row is "a|b|c default" - two fields, the list and its default. A numeric row is
    // "min max default" - THREE. Both counts are checked here rather than in the caller because the
    // table is the only place these numbers are written down, and a row this refuses is a row the
    // player never gets a dvar for (SceneUpscale::RegisterDvars logs it and moves on).
    //
    // It asked for four until 2026-12-07, and the two numeric rows of CVAR_SPECS carry three: every
    // x64 client console since then reads "SceneUpscale: bad setting 'r_renderScale 0.5 1.0 1.0', not
    // registered", so r_renderScale and r_sharpness did not exist and r_upscaler - a string row, two
    // fields, the one shape this accepted - was the only setting that did. iw4x32/tools/check_upscale.py's
    // `cvars` gate could not see it: it looks for the ROW, which is in the binary either way, and the
    // row was fine while the parser was not.
    if (fields.size() != 2 && fields.size() != 3)
    {
      return false;
    }

    if (fields[0].find('|') != std::string::npos)
    {
      for (auto& value : fields)
      {
        out.values.push_back(value);
      }
      return out.values.size() >= 2;
    }

    if (fields.size() != 3)
    {
      return false;
    }

    for (int i = 0; i < 3; ++i)
    {
      // strtof and not from_chars: the table is three numbers we wrote ourselves, and this answers
      // "did the whole field parse" without pulling <charconv>'s floating-point form into the build.
      const auto* begin = fields[i].c_str();
      char* end = nullptr;
      const float value = std::strtof(begin, &end);
      if (end == begin || *end != '\0')
      {
        return false;
      }
      out.numbers[i] = value;
    }

    // A min above the max, or a default outside the range, is a row we wrote wrong rather than a
    // setting: Dvar::Register<float> takes (default, min, max) and clamps whatever it is given, so a
    // swapped pair registers a dvar whose range is empty and whose default lands on an end.
    const auto low = out.numbers[0], high = out.numbers[1], def = out.numbers[2];
    if (!(low <= high) || def < low || def > high)
    {
      return false;
    }

    out.numeric = true;
    out.values.push_back(fields[2]);
    return true;
  }

  namespace
  {
    // What the console was last told about each of the two settings. OnCGameInit runs on every
    // FS/vid restart, and a restart that changed nothing must not repeat itself; a start that asked
    // for neither setting never gets here at all (the caller checks Active()/FrameGenActive() first).
    std::string LastUpscalePlan;
    std::string LastFrameGenPlan;

    void ReportOnce(const char* const plan, std::string& last)
    {
      if (plan == nullptr || strcmp(plan, last.c_str()) == 0)
      {
        return;
      }

      last = plan;

      // IW4x-32: `{}`, not `%s`. Logger::Print formats with std::vformat (Logger.hpp), and a
      // printf-style `%s` is not a replacement field to it: the call printed those two characters
      // and dropped the plan. Measured on the test box, 2026-12-10, in the client console of a run whose
      // own command line carried both settings - the line between the renderer's own answer and the
      // command-line echo was a bare `%s`, and no IW4x32-upscale-inputs or IW4x32-framegen line
      // existed in any run's console (grep of every console file the harness keeps). The plan is
      // passed as an argument, so a `{` or `}` inside the renderer's sentence cannot be read as a
      // format field either. Com_PrintMessage writes what it is given, so the line ends here, as
      // every other caller's does.
      Logger::Print("{}\n", plan);
    }
  } // namespace

  SceneUpscale::SceneUpscale()
  {
    // IW4x-32: the dvars are registered once the engine's dvar system is up, not when the DLL loads.
    // Dvar_RegisterNew copies the name with CopyString, whose allocator lock the engine has not
    // initialised yet at load time: the x64 game then waits on that lock forever, with no console
    // output (2026-12-03: every build with this component hung at start on the test box).
    Events::OnDvarInit(RegisterDvars);

    // ... and the answer is asked again once the client game is up. A `+set r_upscaler fsr1` on the
    // command line is applied AFTER RegisterDvars() runs, so the question asked there reads the
    // default of a setting the player already changed - measured 2026-12-10 on the test box, where a
    // client whose own command line carried `+set r_upscaler fsr1 +set r_framegen mvfg` printed no
    // answer at that moment at all. CL_InitCGame is later than the command line, later than
    // config.cfg, and is the first moment the renderer has anything to answer with. (The same day's
    // console showed this hook's own line coming out as a bare `%s` - see ReportOnce, which is what
    // made the answer readable.)
    Events::OnCGameInit(ReportFramePath);
  }

  void SceneUpscale::RegisterDvars()
  {
    // IW4x-32: DVAR_ARCHIVE only. 2026-12-10 RX 9070: registered with DVAR_SAVED (bit 6) too, the x64
    // engine's Dvar_SetVariant (0x140286030) refused every console change on a client - the flag is
    // outside the thread's allowed mask and FUN_140208E10 says no - so `r_upscaler off` was silently
    // ignored and only a +set on the command line ever took effect.
    for (const auto* spec : CVAR_SPECS)
    {
      Spec parsed;
      if (!ParseSpec(spec, parsed))
      {
        Logger::Print("SceneUpscale: bad setting '{}', not registered\n", spec);
        continue;
      }

      if (!parsed.numeric)
      {
        // The last field is the default, the ones before it are what the dvar answers for.
        const auto* def = parsed.values.back().c_str();
        // IW4x-32 (2026-12-22, the RX 9070 persistence report): the name is a literal, never
        // parsed.name.c_str(). Dvar_RegisterNew (0x140284790, read off the pinned x64 image) keeps
        // the name of a NON-external dvar BY REFERENCE - it copies only when flags & DVAR_EXTERNAL -
        // and parsed dies at the end of every row, so a run-time-built name left the dvar named
        // after whatever the stack held next.
        if (parsed.name == "r_upscaler")
        {
          Upscaler = Dvar::Register<const char*>("r_upscaler", def,
                                                 Game::DVAR_ARCHIVE,
                                                 "How the screen is filled when r_renderScale is below 1: off, bilinear, fsr1, fsr2, fsr3, dlss, xess");
        }
        else if (parsed.name == "r_framegen")
        {
          // Same DVAR_ARCHIVE-only rule as the row above (RX 9070, 2026-12-10).
          FrameGen = Dvar::Register<const char*>("r_framegen", def,
                                                 Game::DVAR_ARCHIVE,
                                                 "Frames shown between the rendered ones: off, or mvfg (our own generator, every card)");
        }
        continue;
      }

      const auto min = parsed.numbers[0], max = parsed.numbers[1], def = parsed.numbers[2];
      if (parsed.name == "r_renderScale")
      {
        RenderScale = Dvar::Register<float>("r_renderScale", def, min, max,
                                            Game::DVAR_ARCHIVE,
                                            "Size of the 3D scene as a fraction of the screen (1 = native, no upscaling)");
      }
      else if (parsed.name == "r_sharpness")
      {
        Sharpness = Dvar::Register<float>("r_sharpness", def, min, max,
                                          Game::DVAR_ARCHIVE,
                                          "RCAS sharpening in stops: 0 is the most, each stop halves it");
      }
    }

    // IW4x-32 (2026-12-22, the RX 9070 persistence report): re-assert the archive bit. A
    // `+set r_upscaler off` command line mints the dvar as an external BEFORE this runs (the kit's
    // own launch line did exactly that), and the engine's Dvar_Reregister (0x140284FC0, same image)
    // only CLEARS the external bit of an existing dvar - the flags our registration passed never
    // land. What survived the flag drop was a client whose r_upscaler / r_renderScale / r_sharpness
    // / r_framegen were never written to the config: the menu chose, the restart forgot. Forcing
    // the bit here covers every route that can mint one of ours early.
    for (const char* name : {"r_renderScale", "r_upscaler", "r_sharpness", "r_framegen"})
    {
      if (auto* dvar = Game::Dvar_FindVar(name); dvar != nullptr && !(dvar->flags & Game::DVAR_ARCHIVE))
      {
        dvar->flags |= Game::DVAR_ARCHIVE;
      }
    }

    // Two sentences, each about its own setting, and only when the player moved it: an off answer
    // costs a snprintf of one clause, and a start that never touched either setting prints nothing.
    // This is the early report - a config.cfg value that was already in effect when the dvar was
    // registered; ReportFramePath() is the one that catches the command line.
    if (Active())
    {
      ReportOnce(ResolvePlan(), LastUpscalePlan); // IW4x-32: "{}", not printf - "%s" printed itself (base's fix, inside ReportOnce)
    }
    if (FrameGenActive())
    {
      ReportOnce(FrameGenPlan(), LastFrameGenPlan);
    }
  }

  void SceneUpscale::ReportFramePath()
  {
    // Dedicated servers draw nothing, and both answers are about the screen (see SyncFrameGenScene).
    if (Dedicated::IsEnabled())
    {
      return;
    }

    if (Active())
    {
      ReportOnce(ResolvePlan(), LastUpscalePlan);
    }
    if (FrameGenActive())
    {
      ReportOnce(FrameGenPlan(), LastFrameGenPlan);
    }
  }

  // IW4x-32: every graphics upgrade is the Vulkan renderer's (owner, 2026-12-26). Direct3D 9 draws the game as it
  // came: these two answers are what every pass and hook asks, so nothing of ours is entered there.
  float SceneUpscale::SceneScale()
  {
    if (!IW4x32Vk::Vulkan())
      return 1.0f;

    return RenderScale.get<float>();
  }

  SceneUpscale::Mode SceneUpscale::SceneMode()
  {
    if (!IW4x32Vk::Vulkan())
      return MODE_OFF;

    const auto* value = Upscaler.get<const char*>();

    for (auto i = 0; i < SceneUpscale::MODE_COUNT; ++i)
    {
      if (_stricmp(value, Upscalers[i]) == 0)
      {
        return static_cast<Mode>(i);
      }
    }

    return MODE_OFF;
  }

  float SceneUpscale::RcasSharpness()
  {
    return Sharpness.get<float>();
  }

  bool SceneUpscale::Active()
  {
    // Zero cost when off: nothing below 1.0 means no extra target, and MODE_OFF means no extra
    // pass. The frame path is not entered at all, which is the whole point of the two switches.
    return SceneScale() < 1.0f || SceneMode() != MODE_OFF;
  }

  SceneUpscale::FrameGenerator SceneUpscale::FrameGenMode()
  {
    const auto* value = FrameGen.get<const char*>();

    for (auto i = 0; i < SceneUpscale::FRAMEGEN_COUNT; ++i)
    {
      if (_stricmp(value, FrameGenerators[i]) == 0)
      {
        return static_cast<FrameGenerator>(i);
      }
    }

    // An answer that is not in the list is `off` rather than the last thing the loop looked at: a
    // generator shows frames the game did not render, so the safe reading of a word we do not know is
    // the one that shows nothing extra.
    return FRAMEGEN_OFF;
  }

  bool SceneUpscale::FrameGenActive()
  {
    // Zero cost when off, in the same sense Active() means it: FrameGenPlan() is the only thing that
    // reads this on a settings path, and the frame path is not entered at all for a start that never
    // asked. Whether the machine can actually run the generator is the renderer's answer (FrameGenPlan),
    // not this one - this only says the player asked for something other than stock.
    return FrameGenMode() != FRAMEGEN_OFF;
  }

  void SceneUpscale::RcasCon(unsigned int con[4], const float sharpnessStops)
  {
    // AMD's own FsrRcasCon(), compiled with A_CPU in UpscaleCon.cpp - see UpscaleCon.hpp. There is
    // deliberately no formula here: a local copy of the stops-to-weight maths is one compiler flag
    // away from a different pixel than the shader's, and the CHECK compares this answer with the
    // Python port of the same AMD function (iw4x32/tools/fsr1_cpu.py).
    ::SceneUpscale::RcasCon amd;

    ::SceneUpscale::FsrRcasCon(amd, sharpnessStops);
    std::memcpy(con, amd.u32, sizeof(amd.u32));
  }

  void SceneUpscale::EasuCon(float con[4][4], const float viewportX, const float viewportY,
                        const float sizeX, const float sizeY, const float outX, const float outY)
  {
    // The same for FsrEasuCon(): AMD's code, and the float view of the words it answers is what the
    // pass reads (a D3D9 constant register is a float, so the bits need no moving - UpscaleCon.cpp
    // fills both views from one memcpy).
    ::SceneUpscale::EasuCon amd;

    ::SceneUpscale::FsrEasuCon(amd, viewportX, viewportY, sizeX, sizeY, outX, outY);
    std::memcpy(con, amd.f32, sizeof(amd.f32));
  }

  const char* SceneUpscale::ResolvePlan()
  {
    // What the renderer can do with the mode the setting asks for, from the renderer's own probe: a
    // mode whose inputs do not exist is named with the input that is missing, and the mode that will
    // really be drawn instead. Until step 2 of the x64 renderer has a scene of its own (upscale.h:
    // the device exists, nothing is drawn) that answer is "off" for every temporal mode, which is
    // the truth the log says out loud instead of a native frame with no word about it.
    static char plan[512];

    iw4x32_upscale_status(static_cast<int>(SceneMode()), plan, static_cast<int>(sizeof(plan)));

    return plan;
  }

  const char* SceneUpscale::FrameGenPlan()
  {
    // The renderer's answer, from the same private header as the upscaler's: the generator asked for,
    // whether THIS renderer has the frame pair to generate from, and what is drawn when it does not.
    // Asked once per settings question, never per frame: `r_framegen off`, which is every start that
    // never heard of the setting, answers in one clause and touches no device.
    static char plan[512];

    SyncFrameGenScene();

    iw4x32_framegen_status(static_cast<int>(FrameGenMode()), plan, static_cast<int>(sizeof(plan)));

    return plan;
  }

  void SceneUpscale::SyncFrameGenScene()
  {
    // What the renderer is, told to the renderer's own table before it is asked whether a generator
    // can run on it. Two answers, both read rather than assumed:
    //
    //   vulkan - the frames on screen are ours only when r_backend says vulkan. A d3d9 start hands
    //     the engine's device to the runtime, and nothing of ours sits between the scene and the
    //     screen, so no generator has a frame to join however complete the rest of its inputs are.
    //   two scene targets of each - the generator reads a frame PAIR (iw4x32/vkrender/src/post/
    //     mvfg_vk.h: a slot is one A/B arrangement of the caller's targets), and the renderer that
    //     has the pair IS the generator's owner: vk_framegen_pair_ready answers 1 only when the
    //     two picture/depth/motion sets, the output and the seven passes actually stand on the
    //     device. That is the mvfg p2 answer; step 1's renderer built ONE target per extent and
    //     answered 0 here.
    //
    // The renderer is also TOLD which generator to run, from the same two reads: with r_framegen
    // off (or on a d3d9 start) it creates no object and records no pass; mvfg asked of a Vulkan
    // start builds its pair on the spot - the extent is the renderer's own, recorded at every
    // CreateDevice/Reset whether the setting was on or not.
    //
    // Read on the settings path and never per frame: a question that is asked when a human changes
    // a setting cannot cost a frame.
    const bool vulkan = IW4x32Vk::Vulkan();

    vk_framegen_set_enabled(vulkan && FrameGenActive() ? 1 : 0);
    iw4x32_framegen_scene(vulkan ? 1 : 0, vk_framegen_pair_ready());
  }
}
