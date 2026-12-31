/* IW4x-32: win32.h - the header src/backend includes as ../win32.h, on the x64 DLL.
 *
 * On the 32-bit native line this file is the loader's own copy of the Win32 types: the loader is
 * a Linux program and had to spell them itself (and its WINAPI was a stdcall the Windows platform
 * has no second of). This tree is a Windows DLL, so the platform header owns every type the
 * backend source spells, and this file keeps only the loader's spellings that are not types of the
 * platform's own: the u8/u16/u32/u64 words. vk_win32.h is the x64 half of the same file (the
 * generated vtable sources include it, and it brings <windows.h> in).
 *
 */
#ifndef IW4X32_WIN32_H
#define IW4X32_WIN32_H

#include "vk_win32.h"

/* IW4x-32 step 2: the Vulkan Win32 surface platform, before any vulkan.h of this DLL is read.
 * vk_res.h includes THIS file and only then <vulkan/vulkan.h>, so every source of the DLL gets the
 * define through the same door (vk_port.h spells it too, but a source that reaches vulkan.h through
 * vk_res.h never sees vk_port.h). src/vkwin_frame.c is why it matters: the swap chain on the game's
 * HWND is VkWin32SurfaceCreateInfoKHR, and without the platform define that type - and the PFN of
 * vkCreateWin32SurfaceKHR - are simply not in the header. The 32-bit line compiles nothing of the
 * swap chain from these headers (its surface came from SDL), so the branch is the Windows line's. */
#if defined(_WIN32) && !defined(VK_USE_PLATFORM_WIN32_KHR)
#define VK_USE_PLATFORM_WIN32_KHR 1
#endif

typedef uint8_t u8;
typedef uint16_t u16;

#endif /* IW4X32_WIN32_H */
