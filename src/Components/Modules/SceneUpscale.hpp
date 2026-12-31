#pragma once

namespace Components
{
  // IW4x-32: r_renderScale, r_upscaler, r_sharpness and r_framegen - render the 3D scene smaller and
  // let the screen be filled by an upscaler instead of by the scene itself, and (r_framegen) put a
  // generated frame between two rendered ones.
  //
  // The four names, their ranges and their defaults sit in ONE table (CVAR_SPECS) and the
  // constructor parses it. That is deliberate: the numbers a player's settings are bounded by are
  // then the bytes we shipped, and a check can read them out of iw4x.dll without running the game -
  // which is what iw4x32/tools/check_upscale.py does, since the live image gate still waits for the
  // x64 harness.
  //
  // What is wired here: the settings, what they mean to the frame path (SceneScale/UpscalerMode/
  // RcasSharpness) and the CPU side of AMD's two shader passes (RcasCon/EasuCon, from
  // UpscaleShaders/ffx_fsr1.h). What is NOT wired yet: the scene render target and the pass that
  // draws the upscaled frame. Nothing claims a run of fsr1: with the pass
  // missing, Active() is answered but no frame is touched, and SceneUpscale::ResolvePlan() says so.
  class SceneUpscale : public Component
  {
  public:
    // The modes r_upscaler answers for, in the order of its value list in CVAR_SPECS. The order is
    // not ours alone: iw4x32/vkrender/upscale.h numbers the SAME modes for the renderer's probe, and
    // the static_asserts in SceneUpscale.cpp tie the two enums together so a name inserted in one list
    // cannot mean a different upscaler in the other. iw4x32/vkrender/tools/check_mvec.py then reads
    // the same three lists back out of the tree and out of the built dll.
    enum Mode
    {
      MODE_OFF = 0,
      MODE_BILINEAR,
      MODE_FSR1,
      MODE_FSR2,
      MODE_FSR3,
      MODE_DLSS,
      MODE_XESS,
      MODE_COUNT,
    };

    // The answers of r_framegen, in the order of its value list in CVAR_SPECS, and tied to the
    // renderer's own table (iw4x32/vkrender/upscale.h: iw4x32_framegen_names, enum iw4x32_framegen) by
    // the static_asserts next to the definition. A frame generator is NOT another value of
    // r_upscaler: an upscaler fills the pixels of a frame and a generator fills the gap between two
    // of them, they need different data, and the thing a generator gets wrong is a moment that never
    // happened rather than a soft edge. Default off, in both tables.
    enum FrameGenerator
    {
      FRAMEGEN_OFF = 0,
      FRAMEGEN_MVFG,
      FRAMEGEN_COUNT,
    };

    SceneUpscale();

    // IW4x-32: registers r_upscaler/r_renderScale/r_sharpness/r_framegen from CVAR_SPECS
    // (Events::OnDvarInit).
    static void RegisterDvars();

    // IW4x-32: the settings' answer, told to the console again once the client game is up
    // (Events::OnCGameInit, every FS/vid restart), because a `+set` on the command line is applied
    // after RegisterDvars() and is otherwise never reported at all. Says nothing when nothing changed
    // and nothing extra when both settings are off.
    static void ReportFramePath();

    static Dvar::Var RenderScale;
    static Dvar::Var Upscaler;
    static Dvar::Var Sharpness;
    static Dvar::Var FrameGen;

    // The value list of r_upscaler, so the menu and the dvar cannot drift apart. MODE_COUNT rows,
    // and the static_assert next to the definition says so at compile time.
    static const char* const Upscalers[MODE_COUNT];

    // The value list of r_framegen, for the same reason as above: FRAMEGEN_COUNT rows, so the menu,
    // the dvar and the renderer's table cannot each carry their own spelling of "mvfg".
    static const char* const FrameGenerators[FRAMEGEN_COUNT];

    // What the frame path is asked for: the size of the 3D scene as a fraction of the output
    // (1.0 = the output size), the upscaler, and RCAS' sharpness in stops. All three read the
    // archived dvars, so a config change takes effect on the next frame.
    static float SceneScale();
    static Mode SceneMode();
    static float RcasSharpness();

    // True when the frame would have to be drawn differently than stock: an extra scene target and
    // an extra pass. `r_upscaler off` with `r_renderScale 1` is false, which is the zero-cost case -
    // the frame path is not just cheap then, it is not entered at all.
    static bool Active();

    // The frame generator the player asked for, and whether it is anything to do. `FrameGenActive()`
    // is deliberately NOT folded into Active(): Active() asks "does the SCENE have to be drawn
    // differently", and a generator leaves the scene alone - it costs a frame the scene never rendered
    // and a place in the present order, which is a question the frame path answers, not the scene.
    static FrameGenerator FrameGenMode();
    static bool FrameGenActive();

    // FsrRcasCon() and FsrEasuCon() of UpscaleShaders/ffx_fsr1.h, the CPU half of the two passes.
    // The shaders read these from constant registers; iw4x32/tools/fsr1_cpu.py ports the same two
    // functions and the CHECK compiles this one with the same compiler and compares the numbers.
    static void RcasCon(unsigned int con[4], float sharpnessStops);
    static void EasuCon(float con[4][4], float viewportX, float viewportY,
                        float sizeX, float sizeY, float outX, float outY);

    // A one-line answer for `upscaleStatus`: what the DLL has, and what it can therefore run. Asked
    // of the renderer's own probe (iw4x32/vkrender/upscale.h), so the answer is about the machine the
    // game is running on rather than about the setting - a mode that cannot run names what is missing
    // and says which mode is drawn instead.
    static const char* ResolvePlan();

    // The same, about r_framegen: the generator asked for, whether this machine and this renderer can
    // hand it a frame pair, and what the player sees when it cannot. Off answers in one clause and
    // costs nothing, which is the case every start that never heard of this setting takes.
    static const char* FrameGenPlan();

  private:
    // The settings table. "name min max default" for a number, "name a|b|c default" for a string.
    static const char* const CVAR_SPECS[4];

    // A row of CVAR_SPECS, split: name, then either three numbers or a value list and a default.
    struct Spec
    {
      std::string name;
      std::vector<std::string> values; // strings: the value list, then the default
      float numbers[3]; // min, max, default
      bool numeric;
    };

    static bool ParseSpec(const char* spec, Spec& out);

    // What the renderer is, handed to iw4x32_framegen_scene() before FrameGenPlan() asks the
    // renderer whether a generator can run on it. The definition says what each of the two answers
    // reads and why the second one is 0 while our Vulkan device keeps one target per extent.
    static void SyncFrameGenScene();
  };
}
