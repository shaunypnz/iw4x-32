#pragma once

namespace Components
{
  // IW4x-32: the Host page of the Commander menu (the epic: host, manage, join). This is the
  // Host path: it takes a full server config (gametype, map rotation, a slot-ladder rung, bots,
  // passwords, name and MOTD), launches this game's own exe as an x64 dedicated server carrying
  // this very DLL - IW4x's existing dedicated-server start, the "-dedicated" flag the Dedicated
  // module already reads - and prints the one line the live test reads:
  //
  //   IW4X32_COMMANDER;host=started;slots=<N>;port=<P>
  //
  // Every new server this starts is stock-joinable while it holds at most 18 slots with no
  // password and no IW4x-32 extras (the compatibility rule).
  class CommanderHost : public Component
  {
  public:
    CommanderHost();

    // One hosted server, as the menu or the test command fills it.
    struct Config
    {
      std::string gametype; // an mp gametype name; empty = the server's default
      std::vector<std::string> maps; // the map rotation; the first one starts
      std::vector<std::string> bots; // one name per bot
      int slots = 18; // a rung of the ladder: 18/32/48/64/96/128
      int port = 28960; // the UDP port the host should serve on
      std::string password; // sv_password; empty = open
      std::string rconPassword; // the rcon password Manage will use later; empty = none
      std::string name; // sv_hostname
      std::string motd; // sv_motd
    };

    // Start one hosted server: validate, launch, print the line. `why` names the reason on a
    // false answer (and the client console says the same). Safe to call from any thread.
    static bool Start(const Config& config, std::string& why);

    // IW4x-32: Stop ends the hosted server this client launched - exactly the process it
    // tracked by PID, never a name pattern - and prints host=stopped. Restart stops it and
    // launches the same config again, and prints host=restarted. With no host running both
    // refuse with `why`; the menu's stop/restart actions call these.
    static bool Stop(std::string& why);
    static bool Restart(std::string& why);

    // IW4x-32: "127.0.0.1:28960" while a hosted server runs, "" when none does - the address
    // to show for the host (a friend on this machine joins it; a port-forwarded one elsewhere).
    static std::string HostAddress();
  };
}
