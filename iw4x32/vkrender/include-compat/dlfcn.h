/* IW4x-32: dlfcn.h - the POSIX loader names src/backend spells, on this Windows DLL.
 *
 * The 32-bit line dlopened the Vulkan loader by the name Linux gives it; this is a Windows DLL,
 * where the same library has the loader's own spelling. The mapping is the one the line intended:
 * a name it spelled for another loader is answered by the library that is the same loader here,
 * and a name it spelled for this loader is answered as-is. Only the four calls the backend makes
 * are spelled (dlopen/dlsym/dlclose/dlerror), so what the port depends on is what is written.
 *
 */
#ifndef IW4X32_COMPAT_DLFNC_H
#define IW4X32_COMPAT_DLFNC_H

#include <stdio.h>
#include <string.h>

#include <windows.h>

#define RTLD_LAZY 0x1
#define RTLD_NOW 0x2
#define RTLD_LOCAL 0x4
#define RTLD_GLOBAL 0x8

static void* dlopen(const char* name, int mode)
{
  (void)mode;

  if (!name || !name[0])
    return NULL;

  if (strcmp(name, "libvulkan.so.1") == 0 || strcmp(name, "libvulkan.so") == 0)
    name = "vulkan-1.dll";

  return (void*)LoadLibraryA(name);
}

static const char* dlerror(void)
{
  static char line[160];

  snprintf(line, sizeof(line), "LoadLibrary failed (%lu)", (unsigned long)GetLastError());
  return line;
}

static void* dlsym(void* handle, const char* name)
{
  if (!handle || !name)
    return NULL;
  return (void*)GetProcAddress((HMODULE)handle, name);
}

static int dlclose(void* handle)
{
  if (!handle)
    return 0;
  FreeLibrary((HMODULE)handle);
  return 0;
}

#endif /* IW4X32_COMPAT_DLFNC_H */
