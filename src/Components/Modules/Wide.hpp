#pragma once

namespace Components
{
  // IW4x-32: 21:9 and 32:9. The picture side of a wide monitor - what the HUD and
  // the menus do with the extra width, and what a test run can look at while it
  // happens. Everything here is client-side: it reads the ratio the renderer
  // already settled on (see QuickPatch's auto aspect) and changes nothing at all
  // until a dvar below says otherwise. The FOV needs nothing from us: it follows
  // the true ratio, with the server's svFOVMaximum/svFOVScale still the only
  // thing that limits it.
  class Wide final : public Component
  {
  public:
    Wide();

    // The two dvars below, from Events::OnDvarInit - a dvar registered while the DLL
    // loads hangs the x64 game on the CopyString allocator it has not initialised yet.
    static void RegisterDvars();

    // iw4x_wideHud: 0 = the stock look, 1 = the HUD and the menus inside a
    // centred 16:9 safe area on a screen wider than that.
    static Dvar::Var HudSafeArea;

    // iw4x32_wide_mode "WxH": the mode to switch to on the first frame, for a
    // test run that may not set r_mode itself. Empty = never.
    static Dvar::Var RenderMode;

    // The panel the current frame is drawn into, as the renderer settled on it.
    static int ViewWidth();
    static int ViewHeight();

    // The X factor a HUD coordinate keeps right now (1.0 = no change).
    static float HudScaleX();

    // IW4x-32: one feature's say on a 2D picture, asked on its way to the screen.
    //
    // Wide owns the only detour of R_AddCmdDrawStretchPic (0x14001BE70) - the rectangle log the test
    // harness reads its HUD bounds off. A second module detouring the same address would take its
    // trampoline out of the first one's stub, so one of the two would silently stop seeing the draws
    // (and which one is decided by component order); anything that wants to change or drop one of
    // the game's own 2D pictures registers here instead.
    //
    // The rectangle is in device pixels and may be rewritten in place; returning false keeps the
    // picture out. `context` is what the feature handed AddDrawFilter. A filter with nothing to do
    // costs one call and one test, which is what "off costs nothing" means on this path.
    //
    using DrawFilter = bool (*)(float* x, float* y, float* w, float* h, Game::Material* material,
      void* context);

    // Filters per process, and Minimap is the only one today: four says the seam is not a queue.
    //
    static constexpr int DRAW_FILTER_MAX = 4;

    // From a component's own constructor, before the first frame - the list is read on every 2D
    // draw and never written while the game is running.
    //
    static void AddDrawFilter(DrawFilter filter, void* context);

    // iw4x32_wide_report: the screen, the ratio, and the HUD plane as the game
    // wrote it and as we hand it to the 2D draws.
    static void ReportGeometry();

  private:
    // The frame's 2D rectangles, one line per material, in the form the test
    // harness reads off the client console (`iw4x32: rect <name> <x> <y> <w> <h>`).
    static void DrawStretchPic_Hk(float x, float y, float w, float h, float xScale, float yScale,
                                  float xay, float yay, const float* color, Game::Material* material);
    static void LogRects();
  };
}
