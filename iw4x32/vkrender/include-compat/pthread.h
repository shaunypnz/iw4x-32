/* IW4x-32: pthread.h - the mutexes src/backend keeps, on this Windows DLL.
 *
 * The backend holds two, briefly (a pool walk while the presenting thread fills it, a list while a
 * fill lands on it). A spin on a 32-bit word is the whole API the source uses, and it is what
 * PTHREAD_MUTEX_INITIALIZER needs to stay a C constant: no structure of Windows handles is
 * constant-initializable in C, so the initializer cannot name one.
 *
 */
#ifndef IW4X32_COMPAT_PTHREAD_H
#define IW4X32_COMPAT_PTHREAD_H

#include <windows.h>

typedef struct
{
  long taken; /* 0 = free, -1 = held; a waiter spins until the compare-and-swap hands it over */
} pthread_mutex_t;

#define PTHREAD_MUTEX_INITIALIZER {0}

static int pthread_mutex_lock(pthread_mutex_t* m)
{
  while (InterlockedCompareExchange(&m->taken, -1, 0) != 0)
    SwitchToThread();
  return 0;
}

static int pthread_mutex_unlock(pthread_mutex_t* m)
{
  m->taken = 0;
  return 0;
}

static int pthread_mutex_destroy(pthread_mutex_t* m)
{
  m->taken = 0;
  return 0;
}

#endif /* IW4X32_COMPAT_PTHREAD_H */
