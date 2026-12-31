#pragma once

namespace Components
{
  // IW4x-32: the frame half of r_renderScale / r_upscaler on the D3D9 path (stock D3D9 on Windows,
  // DXVK under Wine/Proton) - the part SceneUpscale.cpp's settings were waiting for.
  //
  // 1. The 3D scene is drawn smaller by the engine itself: while active, r_renderScale is written
  //    into the engine's own r_scaleViewport every frame. The engine then shrinks every 3D viewport
  //    about its centre (FUN_14003a790 and its three siblings scale the rect, 2D mode excepted).
  // 2. R_Set2D (0x1400670A0) is detoured. When the backend leaves a scaled 3D view for 2D, the D3D
  //    viewport still holds that view's scaled rect: it is copied out, upscaled back to the rect the
  //    view would have had (bilinear: one StretchRect; fsr1: EASU into a full-size texture, then RCAS
  //    back into the frame) - before the HUD and menus are drawn, so they stay at full resolution.
  // 3. The render thread only counts the passes it really ran. The main thread prints
  //    IW4X32_UPSCALE;<mode>;<scene>;<output>;<passes this second> once a second, and
  //    IW4X32_UPSCALE;off once when nothing is active - the CHECK reads those lines, never the setting.
  //
  // Off (r_upscaler off, r_renderScale 1) touches nothing: r_scaleViewport is left at 1 and the
  // detour returns at its first compare.
  //
  // Supersampling (r_renderScale above 1, task 1038): the engine is told the display is scale x the
  // window. R_SetWndParms (0x1400322B0) is wrapped at its one call (Vid_CreateWindow, 0x140032795), so
  // the device's backbuffer, every scene and post target and vidConfig follow the bigger size, while
  // Window::CreateMainWindow keeps the window at the size the player chose (WindowSize). Every frame,
  // just before Present, the whole frame is resolved into a texture and drawn back down into the
  // backbuffer's top-left output-sized rect (one bilinear tap per output pixel: an exact 2x2 box at
  // 2.0, a tent below that), and RB_SwapBuffers' swap-chain Present (0x14004FD2F..41) presents only
  // that rect. Latched: a new r_renderScale above 1 takes effect at the next vid_restart. Exclusive
  // fullscreen (r_displayMode 0) cannot have a backbuffer bigger than its display mode: refused.
  class UpscalePass : public Component
  {
  public:
    UpscalePass();

    // The window size CreateWindowExA gets: the supersampled display size back down to the output.
    static void WindowSize(int& width, int& height);

    // IW4x-32: a cursor point in the window's client pixels, up into the engine's display space.
    // With supersampling on the engine normalizes the cursor by the size we told it the display is
    // (the backbuffer one), so the window's point has to scale by the same ratio or menu clicks
    // land up and left of where the item is drawn. No-op when supersampling is off.
    static void MousePos(int& x, int& y);
  };
}
