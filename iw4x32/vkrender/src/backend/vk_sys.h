/* IW4x-32: vk_sys.h - the lock and the library loader src/backend needs, on both lines.
 *
 * The 32-bit native line is a Linux program: pthread_mutex and dlopen are its own. The x64 DLL is
 * a Windows binary inside the game's process: vk_port.h gives the same three things with the
 * platform's calls (and routes the backend's printf into the game console). A source that includes
 * this file instead of <pthread.h>/<dlfcn.h> compiles on both, which is the only reason it exists.
 *
 */
#ifndef IW4X32_VK_SYS_H
#define IW4X32_VK_SYS_H

#ifdef _WIN32
#include "vk_port.h"
#else
#include <dlfcn.h>
#include <pthread.h>
#endif

/* IW4x-32: one counter bump as an atomic read-modify-write, on both lines. The draw counter the
 * IW4X32_VK line reads takes it at the real vkCmdDrawIndexed/vkCmdDraw call (vk_target.c), so the
 * number counts what the submit path ran whatever thread ran it. */
static inline void vk_sys_bump(unsigned int* v)
{
#ifdef _WIN32
  InterlockedIncrement((volatile long*)v);
#else
  __atomic_fetch_add(v, 1u, __ATOMIC_RELAXED);
#endif
}

#endif /* IW4X32_VK_SYS_H */
