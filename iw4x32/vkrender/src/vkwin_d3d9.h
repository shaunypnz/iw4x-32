/* IW4x-32: vkwin_d3d9.h - the display-state answer src/backend asks the loader for, on the x64 DLL.
 *
 * On the 32-bit line the loader's d3d9 proxy (src/d3d9.c there) watched the game's own d3d9 calls
 * and answered the question from what it had seen. This DLL has no proxy to watch: the backend IS
 * the d3d9 layer, so the answer is the desktop the game's window sits on, read the way step 1
 * reads the desktop for its adapter-mode answer.
 *
 * The header is not named d3d9.h: the DirectX SDK's d3d9.h is the real one for this build, and a
 * seam of the same name would sit in the same include directory as the sources that mean it.
 *
 */
#ifndef IW4X32_VKWIN_D3D9_H
#define IW4X32_VKWIN_D3D9_H

#include "vk_win32.h"

void d3d9_display_state(int* fullscreen, u32* width, u32* height, u32* applied);

#endif /* IW4X32_VKWIN_D3D9_H */
