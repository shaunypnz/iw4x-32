/* IW4x-32: vk_port.c - the three answers vk_port.h promises, on the x64 DLL.
 *
 * The print: every line src/backend prints becomes ONE line of the game console, through the same
 * sink IW4x32Vk.cpp installed for vkrender_log. That is deliberate - the CHECKs read the run's
 * console file, and stdout of a DLL loaded by iw4x.exe is a stream nobody captures (a printf here
 * reaches no log the harness copies). The backend's lines keep their "vkdev " prefix and their own
 * wording, so a gate written against the native line's census still finds them.
 *
 * The loader: vulkan-1.dll, by LoadLibraryExA, so the DLL keeps no Vulkan import (the same rule the
 * native line's dlopen served). The loader's own IW4X_VULKAN_LIB override still works: a name that
 * is not a POSIX soname is used as given, so a test can point the run at one particular loader dll.
 *
 */

/* the macro of vk_port.h renames printf, so the stdio header is read before it is defined (and the
 * two functions below spell what they call: vsnprintf and vkrender_log) */
#include <stdio.h>
#include <string.h>

#include "../vkrender.h"

#include "vk_port.h"

// Formats and prints a message to the log, truncating it if it exceeds the buffer size to indicate overflow.
int vk_port_printf(const char* format, ...)
{
  char line[1024];
  va_list args;
  int written;

  va_start(args, format);
  written = vsnprintf(line, sizeof(line), format, args);
  va_end(args);

  /* the loader's lines end in "\n"; the console adds its own, so the newline is cut here. A line
   * longer than the buffer keeps the front of it (the prefix and the numbers come first in every
   * one of them) and says how much was dropped, so a truncated census line cannot read as a
   * shorter fact than it is. */
  {
    size_t len = strlen(line);

    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r'))
    {
      line[--len] = 0;
    }
    if (written >= (int)sizeof(line))
    {
      snprintf(line + (len > 24u ? len - 24u : 0), 25, "...+%d TRUNCATED", written - (int)len);
    }
  }
  vkrender_log_line(line);
  return written;
}

/* One line, formatted like the console's, written past every buffer (vkrender_log_now). Same
 * truncation rule: the front of the line carries the prefix and the numbers. */
int vk_port_now(const char* format, ...)
{
  char line[512];
  va_list args;
  int written;

  va_start(args, format);
  written = vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  vkrender_log_now(line);
  return written;
}

/* the soname the native line opens by default, and the only one that is renamed here */#define VK_PORT_POSIX_SONAME "libvulkan"

// Loads a Vulkan library dynamically, defaulting to "vulkan-1.dll" if the provided name is empty or null.
void* vk_port_dlopen(const char* name, int flags)
{
  const char* chosen = name && *name ? name : "vulkan-1.dll";

  (void)flags; /* RTLD_NOW | RTLD_LOCAL: LoadLibrary is eager, and nothing here wants a global scope */
  if (strstr(chosen, VK_PORT_POSIX_SONAME))
  {
    chosen = "vulkan-1.dll";
  }
  return (void*)LoadLibraryExA(chosen, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
}

// Retrieves the address of a symbol from a loaded module handle, returning NULL if either handle or symbol is null.
void* vk_port_dlsym(void* handle, const char* symbol)
{
  if (!handle || !symbol)
  {
    return NULL;
  }
  return (void*)GetProcAddress((HMODULE)handle, symbol);
}

// Unloads a dynamically loaded library handle, returning an error if the handle is null or unloading fails.
int vk_port_dlclose(void* handle)
{
  if (!handle)
  {
    return -1;
  }
  return FreeLibrary((HMODULE)handle) ? 0 : -1;
}

// Retrieves the last Windows error code and formats it into a string for reporting.
const char* vk_port_dlerror(void)
{
  /* the loader's dlerror() answers the LAST failure of THIS thread; a Windows error code is the
   * same kind of fact and the backend prints it in the same sentence */
  static __declspec(thread) char why[96];
  DWORD code = GetLastError();

  if (code == 0)
  {
    return NULL;
  }
  snprintf(why, sizeof(why), "win32 error %lu", (unsigned long)code);
  return why;
}
