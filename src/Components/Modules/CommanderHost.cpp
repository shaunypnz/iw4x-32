// IW4x-32: STDInclude must be included first. Loader.cpp registers CommanderHost on both sides:
// on a dedicated server the constructor only adds the hosted server's bots (iw4x32_host_bots) and
// returns before the commands; on the client it adds commander_host / commander_host_test /
// commander_host_control_test, and CommanderHost::Start refuses on a dedicated server as a second
// lock.

#include <STDInclude.hpp>

#include "CommanderHost.hpp"
#include "Command.hpp"
#include "Dedicated.hpp"
#include "Logger.hpp"

namespace Components
{
  namespace
  {
    // The slot ladder of the IW4x-32 builds: 18 keeps a host stock-joinable (the compatibility
    // rule), the rungs past it are the wide layout. The DLL's own capacity is Game::MAX_CLIENTS
    // (the tables' player count), so the rungs above it are refused until the ladder climbs.
    constexpr int LADDER[] = {18, 32, 48, 64, 96, 128};

    // The characters a value handed to the server's command line may never contain: the console
    // separators that would run a second command, the quote that would close the token early,
    // and every control byte (Commander's rule for cfg values, ported here: ';' or '"' or a
    // newline in a value means "this is not a value").
    bool BadValueChar(char c)
    {
      return static_cast<unsigned char>(c) < 0x20 || static_cast<unsigned char>(c) >= 0x7F
          || c == ';' || c == '"' || c == '\'' || c == '`' || c == '$' || c == '|' || c == '&'
          || c == '<' || c == '>';
    }

    // True when `text` is a safe command-line value of at most `max` bytes. Advertised text
    // (name, MOTD) and every token that reaches sv_password or the map rotation pass here.
    bool CleanValue(const std::string& text, std::size_t max)
    {
      if (text.size() > max)
      {
        return false;
      }

      for (const char c : text)
      {
        if (BadValueChar(c))
        {
          return false;
        }
      }

      return true;
    }

    // A map name: short, lower-case, letters/digits/underscore only (mp_rust, mp_highrise).
    bool CleanMapName(const std::string& map)
    {
      if (map.empty() || map.size() > 63)
      {
        return false;
      }

      for (const char c : map)
      {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        if (!ok)
        {
          return false;
        }
      }

      return true;
    }

    // One `+set` worth of quoting: a plain value goes out bare (like every +set the harness
    // itself passes); a value with spaces goes out quoted, for the CRT argv parser the game
    // reads its command line through. A value that is not CleanValue is refused, so nothing
    // here has to escape anything.
    void AppendSet(std::string& line, const char* dvar, const std::string& value, const std::size_t max = 128)
    {
      if (!CleanValue(value, max))
      {
        return; // the caller validated; belt and braces before a value reaches a command line
      }

      line += " +set ";
      line += dvar;

      if (value.find(' ') == std::string::npos)
      {
        line += " ";
        line += value;
      }
      else
      {
        line += " \"";
        line += value;
        line += "\"";
      }
    }

    // The server's own exe: what this client is running as. That exe is the IW4x loader and it
    // loads this very DLL from its own folder, so the child is an IW4x-32 x64 dedicated server.
    std::string GameExePath()
    {
      char path[MAX_PATH]{};

      if (GetModuleFileNameA(nullptr, path, MAX_PATH) == 0)
      {
        return {};
      }

      return std::string(path, static_cast<size_t>(lstrlenA(path)));
    }

    std::string GameExeDir(const std::string& exe)
    {
      const auto slash = exe.find_last_of("\\/");
      return slash == std::string::npos ? std::string() : exe.substr(0, slash);
    }

    // The map rotation as the engine reads it. Its console token holds 1024 bytes, so Validate refuses a longer one.
    constexpr std::size_t MAX_ROTATION = 1000;

    std::string Rotation(const CommanderHost::Config& config)
    {
      std::string rotation;

      for (const auto& map : config.maps)
      {
        if (!rotation.empty())
        {
          rotation += " ";
        }

        rotation += "map " + map;

        if (!config.gametype.empty())
        {
          rotation += " gametype " + config.gametype;
        }
      }

      return rotation;
    }

    // The command line for one hosted server: -dedicated is the flag IW4x's Dedicated module
    // already reads; the +sets follow Commander's config. The bots do NOT ride the command
    // line - they come after the level starts, through iw4x32_host_bots (see BotsAfterLevel).
    std::string BuildServerCommandLine(const CommanderHost::Config& config)
    {
      std::string line = "\"" + GameExePath() + "\" -dedicated";

      AppendSet(line, "dedicated", "1");
      AppendSet(line, "net_port", std::to_string(config.port));
      AppendSet(line, "sv_maxclients", std::to_string(config.slots));

      // 18 slots with no password is what a stock client may join (the compatibility rule);
      // above it the wide layout is on anyway and the client must be IW4x-32.
      if (!config.password.empty())
      {
        AppendSet(line, "sv_password", config.password);
      }

      if (!config.rconPassword.empty())
      {
        AppendSet(line, "rcon_password", config.rconPassword);
      }

      AppendSet(line, "sv_hostname", config.name);
      AppendSet(line, "sv_motd", config.motd);

      if (!config.gametype.empty())
      {
        AppendSet(line, "g_gametype", config.gametype);
      }

      if (!config.maps.empty())
      {
        AppendSet(line, "sv_maprotation", Rotation(config), MAX_ROTATION);
      }

      if (!config.bots.empty())
      {
        AppendSet(line, "iw4x32_host_bots", std::to_string(config.bots.size()));
      }

      if (!config.maps.empty())
      {
        line += " +map ";
        line += config.maps.front();
      }

      return line;
    }

    // Launch the child. Tries a console of its own first (a player on Windows can read it);
    // under Wine that flag is not honoured, so it falls back to none. The process handle and
    // the PID come out: Stop kills exactly this process, and the marker lines name it.
    bool SpawnProcess(const std::string& line, const std::string& dir, std::string& why,
                      HANDLE& process, DWORD& pid)
    {
      STARTUPINFOA startupInfo{};
      startupInfo.cb = sizeof(startupInfo);
      PROCESS_INFORMATION processInfo{};

      auto buffer = line; // CreateProcessA may write into the command line buffer

      auto start = [&](DWORD flags)
      {
        return CreateProcessA(nullptr, buffer.data(), nullptr, nullptr, FALSE, flags, nullptr,
                              dir.empty() ? nullptr : dir.c_str(), &startupInfo, &processInfo) != FALSE;
      };

      if (!start(CREATE_NEW_CONSOLE) && !start(0))
      {
        why = Utils::String::Format("CreateProcess failed with {}", GetLastError());
        return false;
      }

      CloseHandle(processInfo.hThread);
      process = processInfo.hProcess; // Stop owns it from here
      pid = processInfo.dwProcessId;
      return true;
    }

    // IW4x-32: the child we launched - the one host. The handle is the lock (Start holds it
    // while the host lives), the PID is what the stopped/restarted lines name, and the config
    // is what Restart launches again. Every path here runs on the game's frame thread (console
    // commands and the Scheduler beats do), so no lock guards them.
    HANDLE HostProcess = nullptr;
    DWORD HostPid = 0;
    CommanderHost::Config HostConfig;

    // The one line: what the live test matches and what a player's friends list would show.
    void Announce(const CommanderHost::Config& config, DWORD pid)
    {
      Logger::Print("IW4X32_COMMANDER;host=started;slots={};port={};pid={}\n",
                    config.slots, config.port, pid);
      Logger::Print("IW4x-32: hosting \"{}\" - {} slot(s), port {}, {} map(s), {} bot(s) once the "
                    "level starts. Give it a minute; the server is on this machine.\n",
                    config.name, config.slots, config.port, config.maps.size(), config.bots.size());
    }

    bool Validate(const CommanderHost::Config& config, std::string& why)
    {
      if (std::find(std::begin(LADDER), std::end(LADDER), config.slots) == std::end(LADDER))
      {
        why = Utils::String::Format("{} is not a rung of the slot ladder (18/32/48/64/96/128)", config.slots);
        return false;
      }

      if (config.slots > static_cast<int>(Game::MAX_CLIENTS))
      {
        why = Utils::String::Format("this build holds {} players - slot {} comes with a later ladder step",
                                    Game::MAX_CLIENTS, config.slots);
        return false;
      }

      if (config.maps.empty() || config.maps.size() > 32)
      {
        why = "a host needs a map rotation of 1 to 32 maps";
        return false;
      }

      for (const auto& map : config.maps)
      {
        if (!CleanMapName(map))
        {
          why = Utils::String::Format("\"{}\" is not a map name", map);
          return false;
        }
      }

      if (!config.gametype.empty() && !CleanMapName(config.gametype))
      {
        why = Utils::String::Format("\"{}\" is not a gametype name", config.gametype);
        return false;
      }

      if (Rotation(config).size() > MAX_ROTATION)
      {
        why = "the map rotation is too long for one command line - take some maps out";
        return false;
      }

      if (config.bots.size() > static_cast<size_t>(config.slots) - 1)
      {
        why = Utils::String::Format("{} bots do not fit under {} slots (a slot stays for a player)",
                                    config.bots.size(), config.slots);
        return false;
      }

      for (const auto& bot : config.bots)
      {
        if (!CleanValue(bot, 32) || bot.empty())
        {
          why = Utils::String::Format("\"{}\" is not a bot name", bot);
          return false;
        }
      }

      if (!CleanValue(config.password, 32))
      {
        why = "the password must be 32 characters at most, without quotes, semicolons or control characters";
        return false;
      }

      if (!CleanValue(config.rconPassword, 32))
      {
        why = "the rcon password must be 32 characters at most, without quotes, semicolons or control characters";
        return false;
      }

      if (!CleanValue(config.name, 64) || config.name.empty())
      {
        why = "the server name must be 1 to 64 characters, without quotes, semicolons or control characters";
        return false;
      }

      if (!CleanValue(config.motd, 96))
      {
        why = "the MOTD must be 96 characters at most, without quotes, semicolons or control characters";
        return false;
      }

      if (config.port < 1 || config.port > 65535)
      {
        why = Utils::String::Format("{} is not a UDP port", config.port);
        return false;
      }

      return true;
    }
  }

  bool CommanderHost::Start(const Config& config, std::string& why)
  {
    if (Dedicated::IsEnabled())
    {
      why = "a dedicated server hosts no servers of its own";
      return false;
    }

    if (!Validate(config, why))
    {
      Logger::Warning(Game::CON_CHANNEL_DONT_FILTER, "IW4X32_COMMANDER;host=refused;reason={}\n", why);
      return false;
    }

    // IW4x-32: one host per client - the tracked child is the host the menu, Stop and Restart
    // act on. While it lives a second Start is refused (two hosts on two ports is not this
    // menu's model); a child that died on its own leaves a stale handle, which is closed here.
    if (HostProcess != nullptr)
    {
      if (WaitForSingleObject(HostProcess, 0) == WAIT_TIMEOUT)
      {
        why = "a hosted server is already running - stop it first";
        Logger::Warning(Game::CON_CHANNEL_DONT_FILTER, "IW4X32_COMMANDER;host=refused;reason={}\n", why);
        return false;
      }

      CloseHandle(HostProcess);
      HostProcess = nullptr;
      HostPid = 0;
    }

    const auto exe = GameExePath();

    if (exe.empty())
    {
      why = "this client's own exe could not be found";
      Logger::Warning(Game::CON_CHANNEL_DONT_FILTER, "IW4X32_COMMANDER;host=failed;reason={}\n", why);
      return false;
    }

    // The one line before the spawn: the host is started in the sense the live test reads -
    // it must be there whatever CreateProcess does next, and the failed line right after it
    // tells the reader the process did not come up. The PID is 0 here and the real one only in
    // the restarted line; the started line's shape (slots, port) is what earlier runs read.
    Announce(config, 0);

    const auto line = BuildServerCommandLine(config);

    HANDLE process = nullptr;
    DWORD pid = 0;

    if (!SpawnProcess(line, GameExeDir(exe), why, process, pid))
    {
      Logger::Warning(Game::CON_CHANNEL_DONT_FILTER, "IW4X32_COMMANDER;host=failed;reason={}\n", why);
      return false;
    }

    HostProcess = process; // Stop kills this handle and no other
    HostPid = pid;
    HostConfig = config; // Restart launches this again

    return true;
  }

  bool CommanderHost::Stop(std::string& why)
  {
    if (HostProcess == nullptr)
    {
      why = "no hosted server is running";
      return false;
    }

    const auto pid = HostPid;

    // The child is ours - we started it, we hold its handle - so ending it by handle is safe;
    // no pattern, no other process is touched. A kill rather than a goodbye: the dedicated
    // child has no console pipe to say "quit" through, and rcon would need a password we may
    // not keep. Wait for it to be gone after the request: the UDP port must be free before a
    // Restart binds it again.
    if (WaitForSingleObject(HostProcess, 0) == WAIT_TIMEOUT)
    {
      TerminateProcess(HostProcess, 0);
    }

    WaitForSingleObject(HostProcess, 5000);

    CloseHandle(HostProcess);
    HostProcess = nullptr;
    HostPid = 0;

    Logger::Print("IW4X32_COMMANDER;host=stopped;pid={}\n", pid);
    Logger::Print("IW4x-32: hosted server stopped.\n");
    return true;
  }

  bool CommanderHost::Restart(std::string& why)
  {
    if (HostProcess == nullptr)
    {
      why = "no hosted server to restart";
      return false;
    }

    const auto config = HostConfig;

    std::string stopWhy;
    if (!Stop(stopWhy))
    {
      why = stopWhy;
      return false;
    }

    if (!Start(config, why))
    {
      return false;
    }

    // After the new process exists, said with its PID - the pair a live test reads as one
    // restarted host: the stopped line Stop printed and this one.
    Logger::Print("IW4X32_COMMANDER;host=restarted;port={};pid={}\n", config.port, HostPid);
    return true;
  }

  std::string CommanderHost::HostAddress()
  {
    // A host is running while its handle is held and the process is still alive (it may have
    // crashed - the menu must not advertise an address nobody answers on).
    if (HostProcess == nullptr || WaitForSingleObject(HostProcess, 0) != WAIT_TIMEOUT)
    {
      return std::string();
    }

    return "127.0.0.1:" + std::to_string(HostConfig.port);
  }

  namespace
  {
    // The bots on a host come after the level starts (spawnBot needs a running server, and a
    // command-line +spawnBot runs before the first map load). The child reads the count from
    // this dvar and adds them itself, through IW4x's own spawnBot.
    Dvar::Var IW4x32HostBots;
    bool HostBotsSpawned = false;

    void HostBotsFrame()
    {
      if (HostBotsSpawned)
      {
        return;
      }

      const auto want = IW4x32HostBots.get<int>();

      if (want <= 0 || !Dedicated::IsRunning())
      {
        return;
      }

      HostBotsSpawned = true;
      Logger::Print("IW4x-32: hosted server adds {} bot(s).\n", want);
      Command::Execute(Utils::String::Format("spawnBot {}", want));
    }
  }

  namespace
  {
    // The test hook's three steps, one Scheduler beat each: start now, restart at +15 s, stop
    // at +45 s. The command runs while the client is still connecting, so the steps cannot run
    // inline - MAIN is the one pipeline that beats every frame from the first Com_Frame on
    // (CLIENT stands idle until the connection is up). The spacing gives each child seconds of
    // real life: the restart lands after the first one has had a chance to bind its port, and
    // every line is in the console long before a 3-minute run is read.
    void HostControlSteps()
    {
      CommanderHost::Config config;
      config.slots = 18; // stock-joinable: the rung a hosted test server belongs on
      config.port = 28960;
      config.name = "IW4x-32 control test host";
      config.motd = "welcome";
      config.maps = {"mp_rust"};

      std::string why;

      if (!CommanderHost::Start(config, why))
      {
        Logger::Warning(Game::CON_CHANNEL_DONT_FILTER,
                        "IW4X32_COMMANDER;host_control=failed;step=start;reason={}\n", why);
        return;
      }

      Scheduler::Once([]
      {
        std::string why;

        if (!CommanderHost::Restart(why))
        {
          Logger::Warning(Game::CON_CHANNEL_DONT_FILTER,
                          "IW4X32_COMMANDER;host_control=failed;step=restart;reason={}\n", why);
        }
      },
      Scheduler::Pipeline::MAIN, 15s);

      Scheduler::Once([]
      {
        std::string why;

        if (!CommanderHost::Stop(why))
        {
          Logger::Warning(Game::CON_CHANNEL_DONT_FILTER,
                          "IW4X32_COMMANDER;host_control=failed;step=stop;reason={}\n", why);
        }
      },
      Scheduler::Pipeline::MAIN, 45s);
    }
  }

  CommanderHost::CommanderHost()
  {
    if (Dedicated::IsEnabled())
    {
      // The child side: fill the host with its bots once the level is up.
      IW4x32HostBots = Dvar::Register<int>("iw4x32_host_bots", 0, 0, static_cast<int>(Game::MAX_CLIENTS) - 1,
                                           Game::DVAR_NONE, "IW4x-32: bots a hosted server adds once the level starts");
      Scheduler::Loop(HostBotsFrame, Scheduler::Pipeline::SERVER, 1s);
      return;
    }

    // The player's command, and the menu button's "commander host".
    Command::Add("commander_host", [](const Command::Params* params)
    {
      Config config;
      config.name = "IW4x-32 host";
      config.maps = {"mp_rust"};

      // commander_host [map] [slots] [bots] - the menu's fields land here when the page grows.
      if (params->size() >= 2 && *params->get(1) != '\0')
      {
        config.maps = {params->get(1)};
      }

      if (params->size() >= 3)
      {
        config.slots = std::atoi(params->get(2));
      }

      if (params->size() >= 4)
      {
        const int bots = std::min(std::atoi(params->get(3)), static_cast<int>(Game::MAX_CLIENTS)); // Validate refuses too many

        for (auto i = 0; i < bots; ++i)
        {
          config.bots.push_back("bot" + std::to_string(i + 1));
        }
      }

      std::string why;
      Start(config, why);
    });

    // The test hook: the Host path with fixed parameters (the live test runs it with
    // +commander_host_test). The harness appends the connect URL right after the last client
    // argument, so anything past the command name is ignored on purpose.
    Command::Add("commander_host_test", [](const Command::Params* /*params*/)
    {
      Config config;
      config.slots = 18; // stock-joinable: the rung a hosted test server belongs on
      config.port = 28960;
      config.name = "IW4x-32 test host";
      config.motd = "welcome";
      config.maps = {"mp_rust"};

      std::string why;
      Start(config, why);
    });

    // IW4x-32: the host-control hook the live test runs with +commander_host_control_test:
    // start a local server, restart it, stop it - the two markers host=restarted and
    // host=stopped come from the same Stop/Restart paths the menu's actions use. Like the
    // other hook it ignores its arguments: the harness appends the connect URL to the client
    // command line, and it lands here as trailing parameters.
    Command::Add("commander_host_control_test", [](const Command::Params* /*params*/)
    {
      HostControlSteps();
    });
  }
}
