/* IW4x-32: vkwin_frame.h - the x64 DLL's own frame: the swap chain on the game's window, and the one
 * line per second that says the renderer is really submitting.
 *
 * The 32-bit native line reached the screen through the loader: its SDL half owned the surface and the
 * swap chain, and src/backend drew into that. The x64 DLL has no loader half - our IDirect3D9 answers
 * the engine and one VkDevice (src/backend/vk_res.c) holds everything - so the surface, the swap chain
 * and the present are this file's, on the game's own HWND and that one device.
 *
 * `vkwin_frame_present()` is called by vkrun_on_present below, which is the hook src/backend/vk_d3d9.c
 * already calls on BOTH of the engine's present paths (the device's Present and the swap chain object
 * it hands out with GetSwapChain). That is why the status line is printed there and nowhere else: it is
 * the one place in the renderer that a frame actually went to the queue, so the count cannot be a
 * setting, a dvar reading or a startup wish.
 *
 */
#ifndef IW4X32_VKWIN_FRAME_H
#define IW4X32_VKWIN_FRAME_H

#include "vk_win32.h"

/* Put the frame that has just been recorded in front of the device, on the window the engine created
 * its device with. 1 = presented; 0 with the reason recorded (and said, once, in the run's console -
 * see vkwin_frame_why). Called on the engine's present; never from a setting. */
int vkwin_frame_present(void);

/* IW4x-32: whether the engine's present waits for the screen (D3DPRESENT_PARAMETERS' interval, at
 * CreateDevice and Reset). The next present rebuilds the swap chain when the answer changed. */
void vkwin_frame_vsync(int wait);

/* Why nothing is on the screen: "" while it works, and the refusal after the first one (no window yet,
 * no surface extension on this instance, no VK_KHR_swapchain on the device, vkCreateSwapchainKHR
 * answered N). The frame status line carries it so a run that presents 0 frames says why. */
const char* vkwin_frame_why(void);

/* Frames this object presented to the screen. */
u64 vkwin_frame_presented(void);

/* IW4x-32 (task 1075): the game's own answer to "is a match on". IW4x32Vk.cpp pushes it from the
 * client's connection state (CA_ACTIVE: joined, past the load screen, not the menu) twice a
 * second; the frame layer only READS it, to decide which seconds the IW4X32_VK_PERF line may
 * report. 0 until the first push - a run that never joined prints no perf line. */
void vkwin_frame_ingame(int active);

/* The line the gates read, at most once a second, from the present path:
 * `IW4X32_VK;presented=<frames in the last second>;draws=<draw calls in the last second>;unanswered=<N>`.
 * Called by vkwin_frame_present; `force` prints one on the way out (the census), with the totals. */
void vkwin_frame_status(int force);

/* IW4x-32 (2026-12-16, the reparenting-clip task): take the exe's user32!CreateWindowExA import so the
 * game's own window is created borderless (WS_POPUP) at the display's (0,0) under Wine - the popup
 * half of the engine's own r_displayMode switch - because the harness' virtual desktop clips a
 * captioned one, and changing a window after it exists has frozen this box's runs (t1797366002).
 * Ask from the component's Init, before the renderer and so before any window; outside Wine the
 * import is left alone. 1 = the popup policy now answers that import; 0 = it does not, and why[0]
 * says why ("" on real Windows, where there is nothing to answer for). Mirrors vkrender_take_import. */
int vkwin_take_window_import(void** iat_slot, void** previous, char* why, size_t why_length);

#endif /* IW4X32_VKWIN_FRAME_H */
