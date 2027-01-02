IW4x-32 v3.25-r5562 - Modern Warfare 2 (2009) multiplayer with up to 128 players instead of 18
==================================================================================

  WINDOWS:  double-click  IW4x-32.bat
  LINUX / STEAM DECK:  run  ./IW4x-32.sh  in a terminal

That is all. The first time, it:
  1. finds your Modern Warfare 2 in Steam (asks if it is in more than one place),
  2. installs official IW4x with the official IW4x launcher if you do not have it,
  3. installs IW4x-32 and puts an "IW4x-32" shortcut on your desktop
     (Linux: in your applications menu).
After that the shortcut checks for a new IW4x and a new IW4x-32, shows both, installs a new
IW4x-32 and opens this menu - press a number, or wait 5 seconds:
  [1] Play IW4x-32            IW4x-32 servers up to 128 players, and normal ones
  [2] Play vanilla IW4x       the official IW4x
  [3] Renderer: Direct3D 9, Vulkan, or Vulkan + ray tracing - 3 goes to the next one
  [4] Game crashed / stuck
  [5] Uninstall IW4x-32
Without internet the game just starts.

You need: Call of Duty: Modern Warfare 2 (2009) from Steam. Nothing else.

WHAT IT IS
  One file, an iw4x.dll built from public source. The official IW4x launcher puts IW4x's
  own 64-bit game (iw4x.exe) in your MW2 folder, and that loads the iw4x.dll next to it.
  IW4x-32 installs only that dll; Steam's own iw4mp.exe is never touched, so Steam's Play
  button still starts plain MW2 - start IW4x-32 with its shortcut. Scoreboard, minimap,
  kill feed, voice and killstreaks work for all players (up to 128), and normal 18-player IW4x
  servers keep working. IW4x-32 servers show in the in-game server browser.
  The dll is made for one IW4x game file (its SHA-256 is pinned, every engine address in
  it is for that image). When IW4x brings a new one, IW4x-32 changes nothing and starts
  nothing of itself until the matching IW4x-32 update is out - vanilla IW4x keeps
  working all the while (IW4x-32.bat --vanilla).
  Coming from the old 32-bit IW4x-32? Start it twice: the first start gets the new launcher
  and still plays the old version, the second moves you to 64-bit. The old 32-bit files
  are kept in IW4x-32\files\backup-x86\.

XI (IW4X'S OWN INSTALLER)
  IW4x also has its own installer, xi (alpha, github.com/iw4x/xi): it keeps IW4x in a folder
  of its own and updates IW4x itself. IW4x-32 finds that folder (through xi's record, or the
  default ones) and works with it like any other: its iw4x.dll goes next to xi's iw4x.exe and
  starts it directly - the official IW4x launcher never runs in an xi folder, and nothing
  under xi's .xi folder is written. xi updating, or an IW4x older than this IW4x-32? It says
  "open xi once, it updates IW4x, then start IW4x-32 again" and changes nothing. On Linux it
  starts with xi's own Proton (Wine only when xi has none). Have both copies? It lists them
  and asks which one. Start IW4x-32 with its shortcut, not from xi.

HOSTING A SERVER
  In a terminal:  IW4x-32.bat --server  (Linux: ./IW4x-32.sh --server; it runs under Wine).
  It asks how many players; or say it: --slots 32, 64, 96 or 128. A normal 18-player IW4x
  server: --vanilla-server
  The first start makes userraw\server_iw4x32.cfg in your game folder: set the server
  name, an rcon password and the map rotation there, then restart the server.
  Forward the port (UDP 28960) on your router. Bots: type  spawnBot 10  in the console.
  Another port / a second server:  IW4x-32.bat --server 28961

OPTIONS (for your own shortcuts, or a terminal)
  --play  --vanilla  --server [port]  --vanilla-server [port]  --uninstall
  --setup [game folder]   set up again (another game folder)
  --no-update             skip the update check
  --renderer d3d9 | vulkan | vulkan-rt    what draws this start
  anything else goes to the game, e.g.  IW4x-32.bat --play +connect 1.2.3.4:28960

GOOD TO KNOW
  - Start the game with IW4x-32, not the IW4x launcher: the launcher's file check puts
    the 18-player iw4x.dll back (IW4x-32 puts itself back on its next start).
  - When IW4x releases something newer than this IW4x-32, you get a warning and it
    starts anyway; the matching IW4x-32 update follows by itself.
  - Linux + Steam: it runs the game with the game's own Proton. Start "Modern Warfare 2 -
    Multiplayer" once from Steam first if you never have, so Steam sets that up.
  - Windows "protected your PC" message: More info -> Run anyway (the files are
    plain scripts; read them first if you like).
  - Tested: servers with 32 and 128 players (most of them bots) and the client under Wine/Proton on Linux.
    The Windows client has not been tested by us yet - please report how it goes.

IS IT SAFE?
  - Source: https://github.com/shaunypnz/iw4x-32 (a fork of IW4x, GPL-3.0). The DLL
    is built from it; files\CHANGES.txt explains every change it makes.
  - Updates come only from a latest.json signed with the IW4x-32 release key, and every
    file's SHA-256 is checked before anything is replaced; files are swapped in only
    after all of them verified. Every file's SHA-256 is also in files\SHA256SUMS.txt.
  - It only writes to your game folder: one dll (the official one is backed up in
    IW4x-32\files\backup\), plus a shortcut. No services, no registry.
  - The DLL changes the game in memory only, and only when it recognises the IW4x
    engine it was built for.

Not affiliated with Activision, Infinity Ward or the IW4x team. Made with AI help -
see files\AI_CREDITS.txt.
