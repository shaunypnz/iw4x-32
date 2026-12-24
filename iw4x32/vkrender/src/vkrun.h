/* IW4x-32: vkrun.h - the present hook src/backend feeds the loader's Vulkan half, on the x64 DLL.
 *
 * On the 32-bit line the loader's own half timed on this count (src/vkrun.c there). This DLL has
 * no separate half - the call is kept so the backend source reads as the line wrote it, and the
 * answer counts the present the way the half timed on it.
 *
 */
#ifndef IW4X32_VKRUN_H
#define IW4X32_VKRUN_H

#include "vk_win32.h"

void vkrun_on_present(unsigned int presents);

#endif /* IW4X32_VKRUN_H */
