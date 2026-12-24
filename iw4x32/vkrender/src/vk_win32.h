/* IW4x-32: vk_win32.h - the types the generated vtable sources spell, for the x64 build.
 *
 * The 32-bit native loader includes ../win32.h, which is the loader's own copy of the Win32 types:
 * the loader is a Linux program and had to define them itself. This tree is a Windows DLL, so every
 * one of them comes from the platform's own header and this file is left with the single spelling the
 * generator writes (u32) plus <windows.h> itself, so that a generated source can be included by any
 * unit of ours without each of them having to pull in the platform headers first.
 *
 * One calling convention, so nothing here names WINAPI or __stdcall: on x64 the caller cleans up and
 * the arity of a slot is only there so that a stub can hand its arguments on (see the generated
 * vk_d3d9_stubs.inc).
 */
#ifndef IW4X32_VK_WIN32_H
#define IW4X32_VK_WIN32_H

#include <windows.h>
#include <stdint.h>

typedef uint32_t u32; /* the loader's spelling, which the generated row table uses */
typedef uint64_t u64;

#endif /* IW4X32_VK_WIN32_H */
