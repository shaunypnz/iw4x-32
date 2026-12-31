#include "Singleton.hpp"
#include "ConnectProtocol.hpp"
#include "Console.hpp"
#include "IW4x32Vk.hpp"

#include <version.hpp>

// IW4x-32: the --version text is read by the player too (see Branding.cpp; same fallback there)
#if !defined(IW4X32_VERSION_STR) && defined(__has_include) && __has_include(<version.h>)
#include <version.h>
#endif
#if defined(IW4X32_VERSION_STR)
#define IW4X32_NAME IW4X32_VERSION_STR
#else
#define IW4X32_NAME REVISION_STR
#endif

namespace Components
{
  HANDLE Singleton::Mutex;

  bool Singleton::FirstInstance = true;

  bool Singleton::IsFirstInstance()
  {
    return FirstInstance;
  }

  Singleton::Singleton()
  {
    if (Flags::HasFlag("version"))
    {
#ifdef EXPERIMENTAL_BUILD
      printf("%s", IW4X32_NAME "-develop (built " __DATE__ " " __TIME__ ")\n");
#else
      printf("%s", IW4X32_NAME " (built " __DATE__ " " __TIME__ ")\n");
#endif

      ExitProcess(EXIT_SUCCESS);
    }

    Console::FreeNativeConsole();

    if (Dedicated::IsEnabled()) return;

    // IW4x-32: "Apply now" started this game to change the renderer: the old one closes first
    IW4x32Vk::WaitForPrevious();

    Mutex = CreateMutexA(nullptr, FALSE, "iw4x_mutex");
    FirstInstance = ((INVALID_HANDLE_VALUE != Mutex) && GetLastError() != ERROR_ALREADY_EXISTS);

    if (!FirstInstance && !ConnectProtocol::Used() && MessageBoxA(nullptr, "Do you want to start another instance?\nNot all features will be available!", "Game already running", MB_ICONEXCLAMATION | MB_YESNO) == IDNO)
    {
      ExitProcess(EXIT_SUCCESS);
    }
  }
}
