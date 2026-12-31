#include "Logger.hpp"
#include "Branding.hpp"
#include "Console.hpp"
#include "Events.hpp"
#include "GSC/Script.hpp" // IW4x-32
#include "Sentry.hpp"

#include <version.hpp>

// IW4x-32: the start-up echo below carries our own build name (see Branding.cpp; same fallback there)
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
  using namespace Utils::String;

  void (*Logger::PipeCallback)(const std::string&) = nullptr;

  std::mutex Logger::MessageMutex;
  std::vector<std::string> Logger::MessageQueue;

  std::recursive_mutex Logger::LoggingMutex;
  std::vector<Network::Address> Logger::LoggingAddresses[2];

  Dvar::Var Logger::IW4x_one_log;
  Dvar::Var Logger::IW4x_fail2ban_location;


  bool Logger::IsConsoleReady()
  {
    return (IsWindow(Console::GetWindow()) != FALSE || (Dedicated::IsEnabled() && !Flags::HasFlag("console")));
  }

  void Logger::Print_Stub(const int channel, const char* message, ...)
  {
    char buf[4096]{};

    va_list va;
    va_start(va, message);
    vsnprintf_s(buf, _TRUNCATE, message, va);
    va_end(va);

    MessagePrint(channel, std::string{ buf });
  }

  void Logger::MessagePrint(int channel, const std::string& msg)
  {
    static const auto shouldPrint = []() -> bool
    {
      return Flags::HasFlag("stdout");
    }();

      if (shouldPrint)
      {
        if (channel == Game::CON_CHANNEL_LOGFILEONLY)
        {
          channel = Game::CON_CHANNEL_DONT_FILTER;
        }
      }

#ifdef _DEBUG
      if (!IsConsoleReady())
      {
        OutputDebugStringA(msg.data());
      }
#endif

      if (!Game::Sys_IsMainThread())
      {
        EnqueueMessage(msg);
      }
      else
      {
        Game::Com_PrintMessage(channel, msg.data(), 0);
      }
  }

  void Logger::DebugInternal(const std::string_view& fmt, std::format_args&& args, [[maybe_unused]] const std::source_location& loc)
  {
#ifdef LOGGER_TRACE
    const auto msg = std::vformat(fmt, args);
    const auto out = std::format("Debug:\n    {}\nFile:    {}\nLine:    {}\n", msg, loc.file_name(), loc.line());
#else
    const auto msg = std::vformat(fmt, args);
    const auto out = std::format("^2{}\n", msg);
#endif

    MessagePrint(Game::CON_CHANNEL_DONT_FILTER, out);
  }

  void Logger::PrintInternal(Game::conChannel_t channel, const std::string_view& fmt, std::format_args&& args)
  {
    const auto msg = std::vformat(fmt, args);

    MessagePrint(channel, msg);
  }

  void Logger::ErrorInternal(const Game::errorParm_t error, const std::string_view& fmt, std::format_args&& args)
  {
    const auto msg = std::vformat(fmt, args);

#ifdef _DEBUG
    if (IsDebuggerPresent()) __debugbreak();
#endif

    Sentry::CaptureError(error, msg);

    Game::Com_Error(error, "%s", msg.data());
  }

  void Logger::PrintErrorInternal(Game::conChannel_t channel, const std::string_view& fmt, std::format_args&& args)
  {
    const auto msg = "^1Error: " + std::vformat(fmt, args);

    ++Game::com_errorPrintsCount;
    MessagePrint(channel, msg);

    if (Game::cls->uiStarted && (*Game::com_fixedConsolePosition == 0))
    {
      Game::CL_ConsoleFixPosition();
    }
  }

  void Logger::WarningInternal(Game::conChannel_t channel, const std::string_view& fmt, std::format_args&& args)
  {
    const auto msg = "^3" + std::vformat(fmt, args);

    MessagePrint(channel, msg);
  }

  void Logger::PrintFail2BanInternal(const std::string_view& fmt, std::format_args&& args)
  {
    static const auto shouldPrint = []() -> bool
    {
      return Flags::HasFlag("fail2ban");
    }();

    if (!shouldPrint)
    {
      return;
    }

    auto msg = std::vformat(fmt, args);

    static auto log_next_time_stamp = true;
    if (log_next_time_stamp)
    {
      auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
      // Convert to local time
      std::tm timeInfo = *std::localtime(&now);

      std::ostringstream ss;
      ss << std::put_time(&timeInfo, "%Y-%m-%d %H:%M:%S ");

      msg.insert(0, ss.str());
    }

    log_next_time_stamp = (msg.find('\n') != std::string::npos);

    Utils::IO::WriteFile(IW4x_fail2ban_location.get<std::string>(), msg, true);
  }

  void Logger::Frame()
  {
    std::unique_lock _(MessageMutex);

    for (auto i = MessageQueue.begin(); i != MessageQueue.end();)
    {
      Game::Com_PrintMessage(Game::CON_CHANNEL_DONT_FILTER, i->data(), 0);

#ifdef _DEBUG
      if (!IsConsoleReady())
      {
        OutputDebugStringA(i->data());
      }
#endif

      i = MessageQueue.erase(i);
    }
  }

  // IW4x-32
  void (*Logger::MirrorCallback)(const char*) = nullptr;

  void Logger::MirrorOutput(void(*callback)(const char*))
  {
    MirrorCallback = callback;
  }

  void Logger::PipeOutput(void(*callback)(const std::string&))
  {
    PipeCallback = callback;
  }

  void Logger::PrintMessagePipe(const char* data)
  {
    if (PipeCallback)
    {
      PipeCallback(data);
    }
  }

  // Pass each printed message on to Sentry and then either to the pipe,
  // which takes it, or to the network log.
  //
  bool Logger::InterceptPrintMessage([[maybe_unused]] int channel, const char* msg)
  {
    PrintMessageSentry(msg);

    // IW4x-32: a copy of every console line for whoever asked (the x64 client's own log file)
    if (MirrorCallback)
    {
      MirrorCallback(msg);
    }

    if (PipeCallback)
    {
      PrintMessagePipe(msg);
      return true;
    }

    NetworkLog(msg, false);
    return false;
  }

  const Game::dvar_t* Logger::Dvar_RegisterLogfile(const char* dvarName, [[maybe_unused]] int value, int min, int max, std::uint16_t flags, const char* description)
  {
    return Game::Dvar_RegisterInt(dvarName, 1, min, max, flags, description);
  }

  void Logger::PrintMessageSentry(const char* data)
  {
    Sentry::Print(data);
  }

  void Logger::NetworkLog(const char* data, bool gLog)
  {
    if (!data)
    {
      return;
    }

    std::unique_lock lock(LoggingMutex);
    for (const auto& addr : LoggingAddresses[gLog & 1])
    {
      Network::SendCommand(addr, "print", data);
    }
  }

  namespace
  {
    std::vector<Logger::GameLogListener>& GameLogListeners()
    {
      static std::vector<Logger::GameLogListener> listeners;
      return listeners;
    }
  }

  // Listeners are added from component constructors (the main thread, before the game runs).
  void Logger::AddGameLogListener(GameLogListener listener)
  {
    GameLogListeners().push_back(listener);
  }

  void Logger::G_LogPrintf_Hk(const char* fmt, ...)
  {
    char string[1024]{};
    char string2[1024]{};

    va_list ap;
    va_start(ap, fmt);
    vsnprintf_s(string2, _TRUNCATE, fmt, ap);
    va_end(ap);

    for (const auto listener : GameLogListeners())
    {
      listener(string2);
    }

    const auto time = Game::level->time / 1000;
    // Format the line, truncating if necessary. The prefix plus a message of
    // up to 1023 characters may not fit, and sprintf_s() would invoke the
    // invalid parameter handler (and terminate us) in that case.
    //
    if (_snprintf_s(string, _TRUNCATE, "%3i:%i%i %s", time / 60, time % 60 / 10, time % 60 % 10, string2) < 0)
    {
      // Keep the line terminated.
      //
      string[sizeof(string) - 2] = '\n';
    }

    const auto len = static_cast<int>(std::strlen(string));

    if (Game::level->logFile)
    {
      Game::FS_Write(string, len, Game::level->logFile);
    }

    // Allow the network log to run even if logFile was not opened
    NetworkLog(string, true);
  }

  // IW4x-32: the script's own game-log line. x64 answers `logprint` with a stub - the
  // builtin at 0x140080E30 is `ret imm16` followed by int3 padding, so it returns before it
  // looks at its arguments and no script ever writes a line to games_mp.log. x86 has the
  // builtin and only needed the format string fixed (see Security.cpp), which is why every
  // script of ours that reports a number to a test reads it back from the log on x86 and on
  // nothing here. The shape below is the stock one, read out of iprintln (0x1401A2BF0):
  // join the script's arguments with the engine's own ConcatArgs (0x1401A7110 - it is what
  // iprintln calls, and it is the only argument joiner that knows how a float, a vector and
  // an integer print), then hand the line to G_LogPrintf with a "%s" format, because the
  // text came out of a script and must never be read as a format string.
  //
  void Logger::GScr_LogPrint()
  {
    char string[1024]{};

    // ConcatArgs(0, Scr_GetNumParam() - 1, "", string, sizeof(string))
    //
    Utils::Hook::Call<int(unsigned int, int, const char*, char*, int)>(0x1401A7110)(
        0u, static_cast<int>(Game::Scr_GetNumParam()) - 1, "", string, static_cast<int>(sizeof(string)));
    string[sizeof(string) - 1] = '\0';

    Game::G_LogPrintf("%s", string);
  }

  void Logger::EnqueueMessage(const std::string& message)
  {
    std::unique_lock _(MessageMutex);
    MessageQueue.push_back(message);
  }

  void Logger::RedirectOSPath(const char* file, char* folder)
  {
    const auto* g_log = (*Game::g_log) ? (*Game::g_log)->current.string : "";

    if (g_log) // This can be null - has happened before
    {
      if (std::strcmp(g_log, file) == 0)
      {
        if (std::strcmp(folder, "userraw") != 0)
        {
          if (IW4x_one_log.get<bool>())
          {
            strncpy_s(folder, 256, "userraw", _TRUNCATE);
          }
        }
      }
    }
  }

  void Logger::LSP_LogString_Stub([[maybe_unused]] int localControllerIndex, const char* string)
  {
    NetworkLog(string, false);
  }

  void Logger::LSP_LogStringAboutUser_Stub([[maybe_unused]] int localControllerIndex, std::uint64_t xuid, const char* string)
  {
    NetworkLog(VA("%" PRIx64 ";%s", xuid, string), false);
  }

  void Logger::AddServerCommands()
  {
    Command::AddSV("log_add", [](const Command::Params* params)
      {
        if (params->size() < 2) return;

        std::unique_lock lock(LoggingMutex);

        Network::Address addr(params->get(1));
        if (std::ranges::find(LoggingAddresses[0], addr) == LoggingAddresses[0].end())
        {
          LoggingAddresses[0].push_back(addr);
        }
      });

    Command::AddSV("log_del", [](const Command::Params* params)
      {
        if (params->size() < 2) return;

        std::unique_lock lock(LoggingMutex);

        const auto num = std::atoi(params->get(1));
        if (!std::strcmp(VA("%i", num), params->get(1)) && static_cast<unsigned int>(num) < LoggingAddresses[0].size())
        {
          auto addr = Logger::LoggingAddresses[0].begin() + num;
          Print("Address {} removed\n", addr->getString());
          LoggingAddresses[0].erase(addr);
        }
        else
        {
          Network::Address addr(params->get(1));

          if (const auto i = std::ranges::find(LoggingAddresses[0], addr); i != LoggingAddresses[0].end())
          {
            LoggingAddresses[0].erase(i);
            Print("Address {} removed\n", addr.getString());
          }
          else
          {
            Print("Address {} not found!\n", addr.getString());
          }
        }
      });

    Command::AddSV("log_list", []([[maybe_unused]] const Command::Params* params)
      {
        Print("# ID: Address\n");
        Print("-------------\n");

        std::unique_lock lock(LoggingMutex);

        for (unsigned int i = 0; i < LoggingAddresses[0].size(); ++i)
        {
          Print("#{:03d}: {}\n", i, LoggingAddresses[0][i].getString());
        }
      });

    Command::AddSV("g_log_add", [](const Command::Params* params)
      {
        if (params->size() < 2) return;

        std::unique_lock lock(LoggingMutex);

        const Network::Address addr(params->get(1));
        if (std::ranges::find(LoggingAddresses[1], addr) == LoggingAddresses[1].end())
        {
          LoggingAddresses[1].push_back(addr);
        }
      });

    Command::AddSV("g_log_del", [](const Command::Params* params)
      {
        if (params->size() < 2) return;

        std::unique_lock lock(LoggingMutex);

        const auto num = std::atoi(params->get(1));
        if (!std::strcmp(VA("%i", num), params->get(1)) && static_cast<unsigned int>(num) < LoggingAddresses[1].size())
        {
          const auto addr = LoggingAddresses[1].begin() + num;
          Print("Address {} removed\n", addr->getString());
          LoggingAddresses[1].erase(addr);
        }
        else
        {
          const Network::Address addr(params->get(1));
          const auto i = std::ranges::find(LoggingAddresses[1].begin(), LoggingAddresses[1].end(), addr);
          if (i != LoggingAddresses[1].end())
          {
            LoggingAddresses[1].erase(i);
            Print("Address {} removed\n", addr.getString());
          }
          else
          {
            Print("Address {} not found!\n", addr.getString());
          }
        }
      });

    Command::AddSV("g_log_list", []([[maybe_unused]] const Command::Params* params)
      {
        Print("# ID: Address\n");
        Print("-------------\n");

        std::unique_lock lock(LoggingMutex);
        for (std::size_t i = 0; i < LoggingAddresses[1].size(); ++i)
        {
          Print("#{:03d}: {}\n", i, LoggingAddresses[1][i].getString());
        }
      });
  }

  void Logger::Com_OpenLogFile_Stub()
  {
    // 16 should be enough as realistically someone will probably not run as many servers
    // the code below will try 16 times to find an open slot between any of the 'backup' slots
    constexpr auto MAX_LOGFILE_CREATE_ATTEMPTS = 16;

    std::string logfile;

    if (!Game::Sys_IsMainThread() || Game::opening_qconsole)
    {
      return;
    }

    Game::opening_qconsole = true;

    for (auto i = 0; i < MAX_LOGFILE_CREATE_ATTEMPTS; ++i)
    {
      logfile = (i == 0) ? Game::logFileName : std::format("{0}.{1:03}", Game::logFileName, i);

      if (!FileSystem::FileRotate(logfile))
      {
        continue;
      }

      Game::logfile = Game::FS_FOpenFileWrite(logfile.c_str());
      if (Game::logfile)
      {
        Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "\'%s\'\n", Game::Com_GetCommandLine());
        const auto time = Utils::GetTime();
        // IW4x-32: our name as ONE console line behind the fork prefix, printed right beside the engine
        // banner (x86 does the same from a stub at the exe's own banner call). The live harness' CLI_EVENT
        // filter keeps every line carrying `iw4x32: ` and can drop the banner itself, and check_branding.py
        // reads this exact literal from the dll; the banner keeps reading our name through GetBuildNumber().
        Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "iw4x32: " IW4X32_NAME "\n");
        Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "Build %s. Logfile opened on %s\n", Branding::GetBuildNumber(), time.c_str());
        break; // Stop attempting further backups
      }
    }

    Game::opening_qconsole = false;
    Game::com_consoleLogOpenFailed = Game::logfile == 0;
  }

  Logger::Logger()
  {
    // set logfile to 1 by default (logs enabled)
    Utils::Hook(0x1401F4A75, Dvar_RegisterLogfile, HOOK_CALL).install()->quick();

    // Hook FS_BuildOSPath() right after it falls back to the default game
    // folder, so that RedirectOSPath() can move the game log into userraw.
    // It's an odd place for a log redirect, admittedly, but this is where
    // the log file's path gets built. At that point the base path is in rbx,
    // the folder in r12, the file in r13, and the result in r14. The stub
    // passes the file and the folder, then puts the function's arguments
    // back into their registers (the call clobbers them, and the game goes
    // on to read rcx right away) and repeats the 'mov rsi, -1' we replaced.
    //
    Utils::Hook(0x140273B19, Logger_BuildOSPath_Stub, HOOK_JUMP).install()->quick();

    // IW4x-32: lines printed off the main thread are queued (MessagePrint) and only printed here. The
    // SERVER pipeline is the game frame (level time, entities), which runs only where a match is hosted -
    // so on a client joined to a remote server the queue was never printed: every line of the render
    // thread and of any worker was lost (2026-12-12, x64 Vulkan menu runs: the renderer's per-second
    // status line and its present trace never reached the console). MAIN runs on every build.
    Scheduler::Loop(Frame, Scheduler::Pipeline::MAIN);

    Utils::Hook(Game::G_LogPrintf, G_LogPrintf_Hk, HOOK_JUMP).install()->quick();
    Game::Com_PrintMessageInterceptor = InterceptPrintMessage;

    // On x86 we replace the call of Com_OpenLogFile(), but x64 compiles it out
    // along with the rest of the console log (presumably the later revision
    // logged somewhere else entirely), which Game::Com_PrintMessage() brings
    // back. So we open the log in its place.
    //
    Game::Com_OpenLogFileOverride = Com_OpenLogFile_Stub;

    Utils::Hook(0x1401A3108, LSP_LogString_Stub, HOOK_JUMP).install()->quick(); // Scr_LogString
    Utils::Hook(0x1401A3144, LSP_LogStringAboutUser_Stub, HOOK_JUMP).install()->quick(); // ScrCmd_LogString_Stub

    // IW4x-32: take over the engine's `logprint` (see GScr_LogPrint above). The `false` is
    // the type the game's own lookup entry carries for the name, and the `true` says this is
    // an answer to a builtin of the game rather than a name of ours, so it comes out of the
    // override list the Scr_GetFunction lookup consults first.
    //
    GSC::Script::AddFunction("logprint", GScr_LogPrint, false, true);

    Events::OnSVInit(AddServerCommands);
    Events::OnDvarInit([]
      {
        IW4x_one_log = Dvar::Register<bool>("iw4x_onelog", false, Game::DVAR_LATCH, "Only write the game log to the 'userraw' OS folder");
        IW4x_fail2ban_location = Dvar::Register<const char*>("iw4x_fail2ban_location", "/var/log/iw4x.log", Game::DVAR_NONE, "Fail2Ban logfile location");
      });
  }

  Logger::~Logger()
  {
    std::unique_lock lock_logging(LoggingMutex);
    LoggingAddresses[0].clear();
    LoggingAddresses[1].clear();

    std::unique_lock lock_message(MessageMutex);
    MessageQueue.clear();

    Game::Com_PrintMessageInterceptor = nullptr;
    Game::Com_OpenLogFileOverride = nullptr;

    // Flush the console log
    if (Game::logfile)
    {
      Game::FS_FCloseFile(Game::logfile);
    }
  }
}

void Logger_RedirectOSPath(const char* file, char* folder)
{
  Components::Logger::RedirectOSPath(file, folder);
}
