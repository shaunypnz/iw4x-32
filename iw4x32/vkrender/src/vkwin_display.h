/* IW4x-32: vkwin_display.h - what the x64 DLL knows about the game's display, the shape
 * src/backend asks in (d3d9_display_state).
 *
 * On the 32-bit native line that question is answered by the loader's own header
 * (iw4x32/native/src/d3d9.h), and its numbers come from the D3D9 PROXY: that line still answers the
 * engine with d3d9.dll, patches the device's vtable, and can therefore watch ChangeDisplaySettings
 * and read a frame back off the runtime. The x64 DLL has no runtime under our IDirect3D9 - nothing
 * to proxy and nothing measured that way - so the one question src/backend asks gets the honest
 * Windows answer instead (src/vkwin_frame.c), and the proxy's counters stay on the line that has them.
 *
 * Why this file is NOT called d3d9.h, which is the name the loader's header has and the name the
 * include would read best: the renderer project adds iw4x32/vkrender/src to its include path, and a
 * file of that name in it then answers EVERY `#include <d3d9.h>` in the project too - the SDK's
 * D3DADAPTER_IDENTIFIER9, D3DLOCKED_RECT and D3DCAPS9 disappear behind our two-line header, and the
 * x64 struct layouts the renderer needs are simply undeclared (measured: C2065 on
 * D3DADAPTER_IDENTIFIER9 in vk_d3d9.c, and vkrender_device.c would have been next). A name that
 * cannot collide is part of the fix.
 *
 */
#ifndef IW4X32_VKWIN_DISPLAY_H
#define IW4X32_VKWIN_DISPLAY_H

#include "vk_win32.h"

/* The display state this run shows: fullscreen 0/1, the size (0 x 0 = unknown, and the caller's own
 * fallback stands), and `applied` - how many of the game's mode requests reached a real display
 * (0 on this line: the DLL applies none, it answers the desktop it was given). */
void d3d9_display_state(int* fullscreen, u32* width, u32* height, u32* applied);

#endif /* IW4X32_VKWIN_DISPLAY_H */
