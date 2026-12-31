#include "IW4x32Vk.hpp"
#include "IW4x32Rays.hpp"
#include "Components/Modules/Events.hpp"
// IW4x-32 (task 1075): the MAIN-pipeline poll that tells the frame layer when a match is on.
#include "Components/Modules/Scheduler.hpp"
#include "Game/Client.hpp"
#include <cstdlib> // IW4x-32: atoi for the command line's r_shadowQuality token
// IW4x-32: r_shadowQuality's levels answer from the same table the lighting passes read, so the
// console line and the renderer cannot disagree about what a level asks for.
#include "Components/Modules/LightingShaders/lighting_math.h"

extern "C"
{
#include "vkrender.h"
int vk_target_device_lost(void); // backend/vk_target.h, whose types stay out of this file
// IW4x-32 (feat/x64-modern-lighting-p4): the bloom/tonemap policy door - r_bloomQuality and
// r_tonemap, pushed at the frame. Same reason as the line above: the types stay out of this file.
void vk_target_set_postfx_policy(int quality, int tonemap);
// IW4x-32: the ray-tracing module's policy door (r_rtEffects, the caps answer) - vk_rt.h is the
// mirror's plain-C header and vk_rt_vk.h the device probe's; neither pulls a Vulkan type in.
#include "vk_rt.h"
#include "vk_rt_vk.h"
// IW4x-32: the frame layer's popup policy for the game's CreateWindowExA import (vkwin_frame.c),
// installed below at Init - before the renderer, so before the engine's window exists.
#include "vkwin_frame.h"
}

namespace Components
{
  const char* const IW4x32Vk::BACKENDS[3] = {"d3d9", "vulkan", nullptr};

  static Dvar::Var RBackend;
  // IW4x-32: what this start draws with, fixed at the renderer's first question: the page can change
  // r_backend at any time, and a vid_restart must not swap renderers under a running game.
  static int RBackendRunning = -1;
  static bool RBackendUp = false;   // IW4x-32: set once r_backend is registered (Events::OnDvarInit)
  // IW4x-32: r_shadowQuality - 0 stock (the game's own map and filter), 1/2 a bigger sun map (2048/
  // 4096) with PCF, 3 the PCSS blocker search and penumbra on top of the 4096 map.
  static Dvar::Var RShadowQuality;
  static bool RShadowQualityUp = false; // IW4x-32: same rule as RBackendUp: registered at OnDvarInit
  // IW4x-32: r_rtEffects - which ray-traced effects the player asks for (bit 0 sun shadows, 1 AO,
  // 2 reflections). 0 is the stock look and costs nothing; a GPU without ray queries (the test
  // host's RX 570) reads the caps answer and runs feat/x64-modern-lighting whatever the bits say.
  static Dvar::Var RRtEffects;
  static bool RRtEffectsUp = false; // IW4x-32: same rule as RBackendUp: registered at OnDvarInit
  // IW4x-32 (feat/x64-modern-lighting-p4): r_bloomQuality - 0 the game's own composite (stock),
  // 1 the threshold-based HDR bloom chain. r_tonemap - 0 stock/gamma, 1 ACES (Narkowicz), 2 AgX.
  // Both default to 0: the frame costs what it cost before the module existed.
  static Dvar::Var RPostfxQuality, RPostfxTonemap;
  static bool RPostfxUp = false; // IW4x-32: set once both are registered (Events::OnDvarInit)
  // IW4x-32: what the command line's `+set r_shadowQuality N` asked for, or -1 nobody did. The same
  // engine habit RBackendCmdLine guards: a +set's value runs to the next `+`, so the engine's own
  // parse of it is not the number to trust when the renderer asks.
  static int RShadowQualityCmdLine = -1;
  // IW4x-32: what the command line's `+set r_backend X` asked for, or nullptr. The dvar alone cannot be
  // trusted at the call: the engine gives a +set everything up to the next `+`, so the harness's
  // `+set r_backend vulkan iw4x://127.0.0.1:29142` (connect URL last) made the value "vulkan iw4x://..."
  // and strcmp said d3d9 (live test: "the dvar reads vulkan iw4x: at the call").
  static const char* RBackendCmdLine = nullptr;

  namespace
  {
    // The renderer's lines into the game console. It hands over one finished line with no newline of
    // its own, and Logger::Print wants its format string to end with one.
    void IW4x32VkLog(const char* line)
    {
      Logger::Print("{}\n", line);
    }

    // What r_backend says, asked by the renderer at the call and not before it: the game applies a
    // `+set r_backend vulkan` from its own command line after this DLL was loaded, so a decision made
    // here at load time would read the default of a dvar the player already overrode.
    int IW4x32VkWanted()
    {
      const bool vulkan = IW4x32Vk::Vulkan();

      if (RBackendUp && RBackendRunning < 0)
      {
        RBackendRunning = vulkan ? 1 : 0;
        Logger::Print("r_backend: this start draws with {}\n", vulkan ? "vulkan" : "d3d9");
      }

      return vulkan ? 1 : 0;
    }

    // IW4x-32: the renderer's question at its sun-shadow path - the dvar's level, asked at the call
    // (a dedicated server registers no dvar; a null policy on the renderer side answers 0 there).
    int IW4x32VkShadowQuality()
    {
      if (!RShadowQualityUp || !IW4x32Vk::Vulkan())
        return 0; // an upgrade: Direct3D 9 keeps the game's own shadow map

      if (RShadowQualityCmdLine >= 0 && RShadowQuality.get<int>() != RShadowQualityCmdLine)
      {
        // The command line wins, as for r_backend: the game's own +set parse can carry whatever
        // followed it on the line, and the level the player asked for is the one the renderer runs.
        Logger::Print("r_shadowQuality: the dvar reads {} at the call but the command line asked for "
                      "{} - using {}\n", RShadowQuality.get<int>(), RShadowQualityCmdLine, RShadowQualityCmdLine);
        RShadowQuality.set(RShadowQualityCmdLine);
      }
      RShadowQualityCmdLine = -1; // once, at the start: what the player picks in the menu later is theirs

      return RShadowQuality.get<int>();
    }

    // IW4x-32: the RT policy, pushed at the call like the two above read their dvars: the dvar's
    // bits (asked), the device probe's answer (caps, vk_rt_vk.c at vkCreateDevice - 0 on the RX
    // 570, which is the whole fallback rule in one argument), and whether a Vulkan device is open
    // at all (dev - asked of vkrender_device_opened, NOT vkrender_available: a d3d9 start must not
    // answer this question by loading vulkan-1.dll). Every LIGHTING answer is the modern-lighting
    // path; RAY_QUERY needs the bit AND the caps. The lighting passes of this task are not wired
    // yet, so today the push decides nothing on screen - but it decides it right, in one place.
    void IW4x32VkRtAsk()
    {
      const int ask = RRtEffectsUp ? RRtEffects.get<int>() : 0;
      const int caps = IW4X32VkRtCapable();
      const int dev = vkrender_device_opened();

      vk_rt_set_policy(ask, caps, dev);
    }

    // IW4x-32 (feat/x64-modern-lighting-p4): the bloom/tonemap policy, pushed at the frame like the
    // RT one above. A dedicated server registers no dvar and never gets here: the renderer's own
    // defaults are 0/0 - the stock path - and the null policy answers that by construction.
    void IW4x32VkPostfxAsk()
    {
      const int quality = RPostfxUp ? RPostfxQuality.get<int>() : 0;
      const int tonemap = RPostfxUp ? RPostfxTonemap.get<int>() : 0;

      vk_target_set_postfx_policy(quality, tonemap);
    }
  } // namespace

  // Checks if the Vulkan backend is active by comparing runtime settings against expected values.
  bool IW4x32Vk::Vulkan()
  {
    // IW4x-32: nullptr until the engine's dvars are up (see the constructor) - that is a d3d9 answer.
    if (!RBackendUp)
      return false;

    if (RBackendRunning >= 0)
      return RBackendRunning == 1;

    const char* dvar = RBackend.get<const char*>();
    const char* asked = RBackendCmdLine ? RBackendCmdLine : dvar;

    if (RBackendCmdLine && strcmp(dvar, RBackendCmdLine) != 0)
    {
      // The command line wins at the call and the dvar is put back to what it asked for, so `r_backend`
      // typed in the console afterwards says what this start really runs.
      Logger::Print("r_backend: the dvar reads {} at the call but the command line asked for {} - using {}\n",
                    dvar, RBackendCmdLine, RBackendCmdLine);
      RBackend.set(RBackendCmdLine);
    }

    return strcmp(asked, BACKENDS[1]) == 0;
  }

  // Checks if a restart is necessary by comparing the current backend string with a specific backend index's
  // expected value.
  bool IW4x32Vk::RestartNeeded()
  {
    return RBackendRunning >= 0 && (strcmp(RBackend.get<const char*>(), BACKENDS[1]) == 0) != (RBackendRunning == 1);
  }

  // Restarts the game by modifying and re-executing the command line with new settings.
  void IW4x32Vk::Restart(const std::vector<std::pair<std::string, std::string>>& settings)
  {
    char exe[MAX_PATH]{};
    const auto length = GetModuleFileNameA(nullptr, exe, sizeof(exe));

    if (length == 0 || length >= sizeof(exe))
    {
      Logger::Print("r_backend: cannot find the game's own exe ({}) - close the game and start it again\n", GetLastError());
      return;
    }

    // The same command line with the settings' new values in front and their old ones gone (a shortcut's
    // own +set would win over the player's choice). In front: a +set's value runs to the next `+`, so
    // the end of the line, behind a connect URL, is no place for them.
    std::string line = GetCommandLineA();
    std::size_t end = 0;

    for (bool quoted = false; end < line.size() && (quoted || (line[end] != ' ' && line[end] != '\t')); end++)
      if (line[end] == '"')
        quoted = !quoted;

    std::string rest = line.substr(end);
    line = std::format("\"{}\"", exe);

    for (const auto& [name, value] : settings)
    {
      const std::regex old("\\s\\+?seta?\\s+\"?" + name + "\"?\\s+(\"[^\"]*\"|[^\\s\"]+)(?=\\s|$)", std::regex::icase);
      rest = std::regex_replace(rest, old, "");
      line += std::format(" +set {} {}", name, value);
    }

    line += rest;

    // The new game asks for the mutex and the window only after this process is gone.
    SetEnvironmentVariableA("IW4X32_WAIT_PID", std::to_string(GetCurrentProcessId()).c_str());

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const auto start = [&](DWORD flags)
    {
      auto buffer = line;
      return CreateProcessA(exe, buffer.data(), nullptr, nullptr, FALSE, flags, nullptr, nullptr, &startup, &process) != FALSE;
    };

    const bool started = start(CREATE_BREAKAWAY_FROM_JOB) || start(0);
    const auto error = GetLastError();
    SetEnvironmentVariableA("IW4X32_WAIT_PID", nullptr);

    if (!started)
    {
      Logger::Print("r_backend: the game could not start itself again ({}) - close it and start it by hand\n", error);
      return;
    }

    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    Logger::Print("r_backend: restarting the game with the {} renderer\n", RBackend.get<const char*>());
    Game::Com_Quit_f();
  }

  // Waits for a specified process to exit, terminating it if it hangs after a timeout.
  void IW4x32Vk::WaitForPrevious()
  {
    char text[32]{};

    if (GetEnvironmentVariableA("IW4X32_WAIT_PID", text, sizeof(text)) == 0)
      return;

    SetEnvironmentVariableA("IW4X32_WAIT_PID", nullptr);

    if (const auto process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, strtoul(text, nullptr, 10)))
    {
      // It quits by itself; one that hangs on the way out would leave the player with no game at all.
      if (WaitForSingleObject(process, 20000) == WAIT_TIMEOUT)
      {
        TerminateProcess(process, 0);
        WaitForSingleObject(process, 3000);
      }

      CloseHandle(process);
    }
  }

  // Searches loaded modules for a specific function pointer within the module's import table.
  void** IW4x32Vk::ImportSlot(HMODULE module_handle, const char* module, const char* function)
  {
    const auto* image = reinterpret_cast<const IMAGE_DOS_HEADER*>(module_handle);

    if (image == nullptr || image->e_magic != IMAGE_DOS_SIGNATURE)
      return nullptr;

    const auto* base = reinterpret_cast<const std::byte*>(image);
    const auto* headers = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + image->e_lfanew);

    if (headers->Signature != IMAGE_NT_SIGNATURE)
      return nullptr;

    const auto& directory = headers->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];

    if (directory.VirtualAddress == 0)
      return nullptr;

    for (auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress);
         descriptor->Name != 0; descriptor++)
    {
      if (_stricmp(reinterpret_cast<const char*>(base + descriptor->Name), module) != 0)
        continue;

      // An unbound import keeps its names in the lookup table only - the loader writes the addresses
      // over the thunks the calls read - while a bound one carries both and the calls read FirstThunk.
      // So the names come off whichever table still has them and the answer is always the FirstThunk
      // slot, which is the one the jmp thunk in the game's code reads.
      const auto* thunks = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
        base + (descriptor->OriginalFirstThunk != 0 ? descriptor->OriginalFirstThunk : descriptor->FirstThunk));
      auto* slot = reinterpret_cast<void**>(const_cast<std::byte*>(base) + descriptor->FirstThunk);

      for (; thunks->u1.AddressOfData != 0; thunks++, slot++)
      {
        if ((thunks->u1.Ordinal & IMAGE_ORDINAL_FLAG64) != 0)
          continue;

        // Every named import carries a 2-byte hint in front of the name.
        const auto* named = reinterpret_cast<const char*>(base + (thunks->u1.AddressOfData & ~IMAGE_ORDINAL_FLAG64)) + 2;

        if (strcmp(named, function) == 0)
          return slot;
      }
    }

    return nullptr;
  }

  // Waits for the engine's dvar system to initialize before proceeding.
  IW4x32Vk::IW4x32Vk()
  {
    if (Dedicated::IsEnabled())
      return;

    // IW4x-32: everything below waits until the engine's dvar system is up, not the DLL load.
    // Dvar_RegisterNew copies the name with CopyString, whose allocator lock the engine has not
    // initialised yet at load time: the x64 client then waits on that lock forever with an empty
    // console and never joins a server (2026-12-04, winedbg on the test box: main thread in
    // Dvar_RegisterNew -> CopyString -> EnterCriticalSection, called from here). The renderer is
    // created long after dvar init, so the import is still taken in time.
    Events::OnDvarInit(Init);
  }

  // Initializes renderer variables and sets up a loop to check connection state and call rendering functions.
  void IW4x32Vk::Init()
  {
    // All three are DVAR_ARCHIVE: a config read before this point has already made them with `seta`, and the engine's
    // Dvar_Reregister (0x140284FC0) puts such a dvar back to its default when it is registered without the flag. The
    // choice made in the menu then lasted for that one restart and was lost at the next start.
    RBackend = Dvar::Register<const char*>(
      "r_backend", BACKENDS[0], Game::DVAR_ARCHIVE,
      "Renderer: d3d9, or vulkan for the IW4x-32 Vulkan renderer");
    RBackendUp = true;

    // IW4x-32: the sun-shadow quality level. The engine clamps it to the table's range, and the
    // level is handed to the renderer as a question (vkrender_shadow_quality), not a push: the game
    // applies its own command line after this DLL was loaded, so the renderer must ask, not be told.
    RShadowQuality = Dvar::Register<int>(
      "r_shadowQuality", 0, 0, 3, Game::DVAR_ARCHIVE,
      "Sun shadow quality: 0 stock map and hard edge, 1 2048 PCF, 2 4096 PCF, 3 4096 PCSS "
      "(the PCSS pass draws with the Vulkan renderer's shadow step, not before)");
    RShadowQualityUp = true;

    // IW4x-32: r_rtEffects. 0 (the default) is the stock look and costs nothing; the bits ask for
    // ray-traced sun shadows (1), AO (2) and reflections (4). Where the GPU has no ray queries the
    // answer is feat/x64-modern-lighting whatever the bits say - the console line at device
    // creation says which world this start lives in.
    RRtEffects = Dvar::Register<int>("r_rtEffects", 0, 0, 7, Game::DVAR_ARCHIVE, "Ray-traced effects: bit 0 sun shadows, 1 ambient occlusion, 2 reflections; 0 = the modern lighting path (stock look)");
    RRtEffectsUp = true;
    IW4x32VkRtAsk(); // IW4x-32: defaults in - asked 0, no device yet: the policy starts stock

    // IW4x-32 (feat/x64-modern-lighting-p4): r_bloomQuality and r_tonemap. Both 0 by default: the
    // stock bloom and the stock/gamma frame, zero cost - the renderer's scene_done path does not
    // run at all. 1 asks for the threshold bloom chain; 1/2 for the ACES/AgX curve.
    RPostfxQuality = Dvar::Register<int>("r_bloomQuality", 0, 0, 1, Game::DVAR_ARCHIVE,
      "Bloom: 0 the game's own composite (stock), 1 threshold-based HDR bloom (soft knee, "
      "5-level down/up chain before the HUD)");
    RPostfxTonemap = Dvar::Register<int>("r_tonemap", 0, 0, 2, Game::DVAR_ARCHIVE,
      "Tonemap: 0 stock/gamma, 1 ACES filmic (Narkowicz), 2 AgX");
    RPostfxUp = true;
    IW4x32VkPostfxAsk(); // defaults in: 0/0, the stock path

    // IW4x-32 (task 1075): the frame layer's in-match gate. The engine's connection state is a
    // question only this half can answer - CA_ACTIVE means joined, past the load screen, not the
    // menu - and the renderer's IW4X32_VK_PERF line counts its seconds only while it is on. The
    // MAIN pipeline runs once a frame with everything else, the menu included, so a disconnect
    // clears the flag as surely as a join sets it; the frame layer itself never asks the engine.
    // IW4x-32: the game limits itself to 85 frames a second out of the box, far below what this renderer does. The
    // first start with Vulkan lifts that to 333 - once, and only from the untouched 85: a limit the player chose,
    // then or later (85 again included), stays.
    static Dvar::Var limitLifted;
    limitLifted = Dvar::Register<bool>("r_vkLimitLifted", false, Game::DVAR_ARCHIVE, "The first Vulkan start raised the stock limit of 85 fps");
    Scheduler::Loop([]
    {
      static bool done = false;
      if (done || vkrender_answered() != 1) return;
      done = true;
      Dvar::Var limit("com_maxfps");
      if (limitLifted.get<bool>() || std::strstr(GetCommandLineA(), "com_maxfps")) return;
      limitLifted.set(true);
      if (limit.get<int>() != 85) return;
      limit.set(333);
      Logger::Print("IW4X32_FPS;limit 85 -> 333 (change it with com_maxfps)\n");
    }, Scheduler::Pipeline::MAIN, std::chrono::milliseconds(250));

    Scheduler::Loop([]
    {
      // The renderer cannot come back from this one, and closing the normal way waits for a renderer that is gone:
      // the picture would stand still for good, over a game that runs on. So: say what happened, and end.
      if (vk_target_device_lost())
      {
        Logger::Print("r_backend: the graphics driver reset the card - the game has to close\n");
        MessageBoxA(nullptr, "The graphics driver stopped working and was reset, so the game has to close.\n\n"
                             "Start it again to go on. If this keeps happening, turn ray tracing down in the graphics "
                             "menu, or start IW4x-32 with DirectX 9.",
                    "IW4x-32", MB_OK | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
        TerminateProcess(GetCurrentProcess(), 1);
      }

      const bool inMatch = Game::CL_GetLocalClientConnectionState(0) == Game::CA_ACTIVE;

      vkwin_frame_ingame(inMatch ? 1 : 0);
      IW4x32VkPostfxAsk(); // IW4x-32 (feat/x64-modern-lighting-p4): the dvars' values, asked at the frame
      IW4x32Rays::Frame(vkrender_answered() == 1 && RRtEffectsUp ? RRtEffects.get<int>() : 0, inMatch);
    }, Scheduler::Pipeline::MAIN, std::chrono::milliseconds(250));

    // IW4x-32 (2026-12-10): the command line's own r_backend token, read here because the engine's +set
    // value runs to the next `+` and so can carry whatever follows it on the line (the connect URL, see
    // RBackendCmdLine). Last one wins, as in the engine, and only a value BACKENDS names is taken.
    if (const char* line = GetCommandLineA())
    {
      std::vector<std::string> tokens;
      std::string cur;
      bool quoted = false;

      for (const char* c = line; ; c++)
      {
        if (*c == '"')
          quoted = !quoted;
        else if (*c == '\0' || (!quoted && (*c == ' ' || *c == '\t')))
        {
          if (!cur.empty())
            tokens.push_back(cur);
          cur.clear();
          if (*c == '\0')
            break;
        }
        else
          cur += *c;
      }

      const char* wanted = nullptr;
      int quality = -1; // IW4x-32: r_shadowQuality, asked from the same tokens

      for (std::size_t i = 0; i + 2 < tokens.size(); i++)
      {
        const auto& cmd = tokens[i];

        if ((cmd == "+set" || cmd == "+seta" || cmd == "set" || cmd == "seta") && _stricmp(tokens[i + 1].c_str(), "r_backend") == 0)
        {
          for (std::size_t b = 0; BACKENDS[b] != nullptr; b++)
            if (_stricmp(tokens[i + 2].c_str(), BACKENDS[b]) == 0)
              wanted = BACKENDS[b];
        }
        // IW4x-32: the same line's r_shadowQuality: last one wins, as in the engine, and only a
        // level the table answers for is taken.
        else if ((cmd == "+set" || cmd == "+seta" || cmd == "set" || cmd == "seta") &&
                 _stricmp(tokens[i + 1].c_str(), "r_shadowQuality") == 0)
        {
          const int level = atoi(tokens[i + 2].c_str());

          if (level >= 0 && level <= 3)
            quality = level;
        }
      }

      if (wanted != nullptr)
      {
        RBackend.set(wanted);
        RBackendCmdLine = wanted;
        Logger::Print("r_backend: {} from the command line, before the renderer is created\n", wanted);
      }

      // IW4x-32: r_shadowQuality, from the same tokens - and then what it means, in the player's own
      // words, from the same table the renderer answers from. The line is plain about the half that
      // does not run yet: a level that changes nothing on screen must not read like a promise kept,
      // and this is the line a live run's console carries.
      if (quality >= 0)
      {
        RShadowQuality.set(quality);
        RShadowQualityCmdLine = quality;
      }

      const int level = RShadowQuality.get<int>();

      if (level <= 0)
        Logger::Print("r_shadowQuality: 0 - the game's own sun shadow (stock)\n");
      else
        Logger::Print("r_shadowQuality: {} - sun map {} texels, penumbra clamp {} (drawn with r_backend vulkan)\n",
                      level, IW4x32Lighting::ShadowEdgeFor(level), IW4x32Lighting::ShadowMaxTexelsFor(level));
    }

    vkrender_set_logger(&IW4x32VkLog);
    vkrender_set_policy(&IW4x32VkWanted);
    vkrender_set_shadow_quality_policy(&IW4x32VkShadowQuality); // IW4x-32: r_shadowQuality

    // The import is taken whatever r_backend says, and the renderer is opened only if it is asked
    // for: what a d3d9 start pays for is the game's own call routed through one thunk of ours, while
    // vulkan-1.dll is never even loaded. Opening the device here instead would make every normal
    // start carry a Vulkan device it will not use - and a machine with no vulkan-1.dll, no Vulkan
    // driver, or a driver that refuses our create info then says so in the game console at the call
    // where it matters, and keeps the renderer it has.
    //
    // IW4x-32 (2026-12-10): the slot taken is THIS DLL's import, not the exe's. The client's D3D9Ex
    // component (registered before us) replaces the game's own call in R_InitGraphicsApi
    // (0x140032646) with R_InitDirect3D_Hk, and points the exe's IAT slot at its
    // Direct3DCreate9Stub; both end in that stub's plain `Direct3DCreate9(sdk)`, which is a call
    // through iw4x.dll's own import of d3d9.dll. The exe's slot is therefore never read: taking it
    // (as step 1 did) logged "took ..." on every start while not one Direct3DCreate9 reached the
    // stub, and a `+set r_backend vulkan` start drew with D3D9. Our own slot sits behind every path.
    // With r_useD3D9Ex 1 the stub calls Direct3DCreate9Ex instead, which this does not answer - the
    // stub below never logs then, and the line here says why.
    HMODULE self = nullptr;

    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&IW4x32Vk::Init), &self))
    {
      Logger::Print("r_backend: GetModuleHandleEx on iw4x.dll failed ({}), so no vulkan answer\n", GetLastError());
      return;
    }

    void** slot = ImportSlot(self, "d3d9.dll", "Direct3DCreate9");

    if (slot == nullptr)
    {
      Logger::Print("r_backend: iw4x.dll imports no d3d9.dll!Direct3DCreate9, so no vulkan answer\n");
      return;
    }

    char why[256] = "";
    void* previous = nullptr;

    if (!vkrender_take_import(slot, &previous, why, sizeof(why)))
    {
      Logger::Print("r_backend: {}\n", why);
      return;
    }

    Logger::Print("r_backend: the handover is iw4x.dll's own import slot (+0x{:x}); r_useD3D9Ex 1 bypasses it\n",
                  reinterpret_cast<std::uintptr_t>(slot) - reinterpret_cast<std::uintptr_t>(self));

    Logger::Print("r_backend: d3d9 ({} is the other answer, vulkan takes this import)\n",
                  vkrender_version());

    // IW4x-32 (2026-12-16, the reparenting-clip task): the game's window, decided before it exists.
    // The harness hosts the client in a `wine explorer /desktop=<name>,1280x720` whose whole screen
    // is the panel, and the engine's windowed r_displayMode 2 is a captioned window bigger than that
    // - the desktop clips it and the hud-bounds gate sees part of the picture (t1797215876). Changing
    // a window after it exists froze this box's Wine (moves t1797254847..t1797303560, one restyle
    // t1797366002), so the frame layer takes the CreateWindowExA import instead and hands the window
    // maker r_displayMode 1's popup at (0,0) - under Wine only, game class + windowed style only.
    //
    // IW4x-32 (2026-12-17, run t1797470019): the same lesson as the Direct3DCreate9 handover above,
    // learned twice. The EXE's slot was taken and logged, yet not ONE CreateWindowExA reached the
    // stub and the window arrived captioned and clipped: the client's game window is made INSIDE
    // this DLL - the Window module's CreateMainWindow answers the engine's window creation and calls
    // user32 through iw4x.dll's own import. Ours is the slot that sits behind the game's call; the
    // exe's stays taken too, as the second pair of hands for any window call that still travels
    // that road (on a build without that redirect it would be the live one).
    {
      HMODULE windowImages[2] = {self, GetModuleHandleA(nullptr)};
      int windowTaken = 0;

      for (int i = 0; i < 2; i++)
      {
        char windowWhy[256] = "";
        void** windowSlot =
          windowImages[i] != nullptr ? ImportSlot(windowImages[i], "user32.dll", "CreateWindowExA") : nullptr;

        if (windowSlot != nullptr && vkwin_take_window_import(windowSlot, nullptr, windowWhy, sizeof(windowWhy)))
          windowTaken++;
        else if (windowWhy[0] != '\0')
          Logger::Print("vkframe popup: {}\n", windowWhy);
      }

      if (windowTaken == 0)
        Logger::Print("vkframe popup: no user32!CreateWindowExA import to take, so the window stays as asked\n");
    }
  }
}
