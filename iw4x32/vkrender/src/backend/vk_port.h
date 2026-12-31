/* IW4x-32: vk_port.h - what the vendored src/backend includes on the x64 DLL (step 2).
 *
 * src/backend came from the 32-bit native line, which is a Linux program: it locked with
 * pthread_mutex, opened its Vulkan loader with dlopen and printed with printf to a terminal the
 * harness reads. This tree is a Windows DLL inside the game's process, and all three of those have
 * another answer here:
 *
 *   - the lock is an SRWLOCK (the same exclusivity, no POSIX thread library),
 *   - the loader is vulkan-1.dll through LoadLibraryExA (the same "no link-time Vulkan import"),
 *   - printf goes to the game console, because stdout of a DLL loaded by iw4x.exe is captured
 *     nowhere the CHECK can read (every vkrender line already reaches the console through
 *     vkrender_log; this is the same door with the loader's spelling of "print").
 *
 * Nothing here is a renderer and nothing here is a type the backend source redefines: the Win32
 * types come from the platform header (vk_win32.h) and the Vulkan types from the vendored headers.
 *
 * Included through vk_sys.h, which takes the POSIX path on the 32-bit line. Never include this
 * file from a source both lines compile without that guard.
 *
 */
#ifndef IW4X32_VK_PORT_H
#define IW4X32_VK_PORT_H

#if !defined(_WIN32)
#error "vk_port.h is the x64 shim: include vk_sys.h, which takes <dlfcn.h>/<pthread.h> on the native line"
#endif

#include "../vk_win32.h"

/* <stdio.h> is pulled in HERE, before the printf route below: a macro named printf defined after
 * the platform header declares it would rename the declaration too (C2733). A source that later
 * includes <stdio.h> itself gets the include guard and the declaration this one already saw. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The Win32 surface of Vulkan, for the swap chain on the game's own HWND. The native line never
 * needed it: its surface came from the SDL window its loader made. */
#ifndef VK_USE_PLATFORM_WIN32_KHR
#define VK_USE_PLATFORM_WIN32_KHR 1
#endif

/* ---- printf: the loader's print, into the game console ----
 *
 * Declared like printf so a call site keeps compiling as it was written: it returns the number of
 * characters formatted (or a negative when the console is not up yet and nothing was written -
 * no call site reads the value). One line per call: a partial line in a log is worse than a short
 * one, so a line longer than the buffer is truncated with the tail counted, not split. */
int vk_port_printf(const char* format, ...);
#define printf vk_port_printf

/* IW4x-32 (2026-12-13): the same line, written unbuffered to the run's error stream (see
 * vkrender_log_now). A frame refusal and the watch thread's beat use it: the console buffer keeps
 * them only while the process lives, and they are the lines a dead run is asked to explain. */
int vk_port_now(const char* format, ...);

/* ---- the library loader: dlopen of vulkan-1.dll ----
 *
 * The native line's IW4X_VULKAN_LIB override stays honoured: a name that is not a POSIX shared
 * object is passed through as given (a player or a test can point it at one loader's dll), and the
 * loader's own default ("libvulkan.so.1", or the name "libvulkan.so.1" spelled into the string)
 * becomes Windows' own name for the same library. */
#define RTLD_NOW 0x0000
#define RTLD_LOCAL 0x0000
#define RTLD_GLOBAL 0x0100

void* vk_port_dlopen(const char* name, int flags);
void* vk_port_dlsym(void* handle, const char* symbol);
int vk_port_dlclose(void* handle);
const char* vk_port_dlerror(void);

#define dlopen(name, flags) vk_port_dlopen((name), (flags))
#define dlsym(handle, sym) vk_port_dlsym((handle), (sym))
#define dlclose(handle) vk_port_dlclose((handle))
#define dlerror() vk_port_dlerror()

/* ---- the locks: pthread_mutex / pthread_once over the platform's own ----
 *
 * The backend's mutexes are plain exclusive locks held over a Vulkan call, and its once is a probe
 * that must run exactly once. SRWLOCK is the platform's exclusive lock with a static initializer
 * (no loader call, which matters: g_resLock is initialised before DllMain runs) and INIT_ONCE-like
 * semantics are spelled here with an interlocked three-state word.
 *
 * An SRWLOCK is not recursive. The backend's own notes say a resource call never nests inside
 * another resource call (uploads and read-backs are separate submissions on purpose); a nested
 * lock would show as a deadlock in the run, and the census line that names the last row answered
 * is where it would be visible. */
typedef SRWLOCK pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER SRWLOCK_INIT

// Acquires an exclusive write lock on the provided mutex to ensure exclusive access.
static inline void vk_port_mutex_lock(pthread_mutex_t* m)
{
  AcquireSRWLockExclusive(m);
}

// Releases an exclusive write lock held by the provided mutex pointer.
static inline void vk_port_mutex_unlock(pthread_mutex_t* m)
{
  ReleaseSRWLockExclusive(m);
}

#define pthread_mutex_lock(m) vk_port_mutex_lock(m)
#define pthread_mutex_unlock(m) vk_port_mutex_unlock(m)

/* the thread witness the layer counts, not an id that means anything outside the run */
#define pthread_self() ((void*)(uintptr_t)GetCurrentThreadId())

/* pthread_once: 0 nobody has run it, 1 one thread is running it, 2 it has run. A second thread
 * waits for the first, which is what the loader's probe_once relies on (two threads must not
 * probe the adapter at once, and neither may answer before the probe finished). */
typedef long vk_port_once_state;
#define pthread_once_t vk_port_once_state
#define PTHREAD_ONCE_INIT 0L

// Ensures a routine runs exactly once across multiple threads by using atomic operations and polling.
static inline void vk_port_once(vk_port_once_state* once, void (*routine)(void))
{
  volatile long* state = (volatile long*)once;

  if (InterlockedCompareExchange(once, 1L, 0L) == 0L)
  {
    routine();
    InterlockedExchange(once, 2L); /* 2 = it has run: every other thread reads that and returns */
    return;
  }
  while (*state != 2L)
  {
    Sleep(1); /* the first thread is still inside: a probe of one run, never a hot path */
  }
}

#define pthread_once(once, routine) vk_port_once((once), (routine))

#endif /* IW4X32_VK_PORT_H */
