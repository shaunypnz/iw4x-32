# IW4x-32

Modern Warfare 2 (2009) multiplayer with up to <!--iw4x32:slots-->128<!--/iw4x32:slots--> players on a server instead of 18.

It's a modified version of [IW4x](https://github.com/iw4x/iw4x-client). The maps, guns and killstreaks are the ones you know, and
you can still join normal IW4x servers with it.

Current version: <!--iw4x32:version-->v2.56-r5510<!--/iw4x32:version-->, built on IW4x <!--iw4x32:iw4x-->r5510<!--/iw4x32:iw4x-->. [Release notes](https://github.com/shaunypnz/iw4x-32/releases/latest)

## v2.60 is on the way

v2.60 is being tested now and should be out soon. It's the first 64-bit version, and the biggest update so far:

- Our own Vulkan renderer. It's optional: Direct3D 9 stays the default, and you can switch in the graphics menu.
- Ray traced shadows, ambient light and reflections if your graphics card supports it. Off by default, and it does cost
  frame rate.
- FSR 1 upscaling for more frames, or a higher render scale if you have power to spare.
- New blood, wounds and dismemberment, with a switch to turn them off.

Two things to know before you update. The 64-bit version is limited to 32 players for now, while v2.56 goes up to 128. And
on Linux and Steam Deck it still runs through Proton or Wine. A native Linux version is being worked on but isn't in v2.60.

If you already play IW4x-32, it will update itself when v2.60 comes out.

## Install

You need Call of Duty: Modern Warfare 2 (2009) from Steam. The Microsoft Store version doesn't work.

- **Windows:** download [IW4x-32.bat](https://github.com/shaunypnz/iw4x-32/releases/latest/download/IW4x-32.bat) and double-click it. If Windows says it protected your PC, click
  "More info" and then "Run anyway".
- **Linux and Steam Deck:** download [IW4x-32.sh](https://github.com/shaunypnz/iw4x-32/releases/latest/download/IW4x-32.sh) and run `sh IW4x-32.sh` in a terminal.

The first time, it finds your game, installs IW4x with the [official launcher](https://github.com/iw4x/launcher), adds
IW4x-32 and makes a shortcut. After that, use the shortcut. It checks for updates every time you start it.

The shortcut opens a small menu where you can play IW4x-32, play normal IW4x, host a server or uninstall. If you don't
press anything it starts IW4x-32 after 5 seconds.

## Host a server

Pick "Host a <!--iw4x32:slots-->128<!--/iw4x32:slots-->-player server" in the menu. The first start creates `userraw\server_iw4x32.cfg` in your game folder. Set
the server name, rcon password and maps there, then restart the server.

Forward UDP port 28960 on your router so other people can join. To add bots, type `spawnBot 10` in the server console.

## What we're working on

- a native Linux version, without Proton or Wine
- HDR and SMAA
- map voting, squads and better match stats
- more than 32 players on 64-bit

## What we changed

<!--iw4x32:patches-->
IW4x-32 is official IW4x r5510 with these changes:

- The player limit goes from 18 to 128.
- The game's per-player tables are made bigger in memory when it starts. The game's own exe is not modified.
- Networking, the server browser and server status can count past 18 players.
- Voice, votes, UAV and the game scripts work for the extra players too.
- Bot aiming and pathfinding can run in the DLL instead of in scripts, which leaves room for more bots.
- Updates come from this repo, and only signed ones are installed. Crash reports are switched off.

Every change in the source has a comment starting with `IW4x-32:`, so `git grep "IW4x-32:"` finds them all.
When IW4x puts out a new version we merge it, rebuild, and test on a 128-slot server with bots and a real client before releasing.
<!--/iw4x32:patches-->

## Is it safe?

The source is all here, under GPL-3.0. IW4x-32 replaces one file in your game folder, `iw4x.dll`, and keeps a
backup of the official one. It also makes a shortcut. It doesn't touch the registry or install any services, and it doesn't send crash reports.

Updates have to be signed, and every file is checked before anything gets replaced. The checksums are in `files\SHA256SUMS.txt`.

Most of our testing is on Linux with Proton and Wine. If you hit a problem on Windows, please
[open an issue](https://github.com/shaunypnz/iw4x-32/issues).

## Credits

Thanks to the IW4x team, whose work this is built on. IW4x-32 is by shaunypnz. It isn't affiliated with Activision, Infinity Ward or the IW4x team.

---

<details>
<summary>IW4x's own readme, for building from source</summary>

![license](https://img.shields.io/github/license/iw4x/iw4x-client.svg)
[![build](https://github.com/iw4x/iw4x-client/actions/workflows/build.yml/badge.svg?branch=develop)](https://github.com/iw4x/iw4x-client/actions)

# IW4x: Client

<img src=".github/assets/readme/icon.png" align="right" width="100" height="100">

IW4x is a community-driven project that aims to revitalize and enhance the [Call of Duty: Modern Warfare 2 (2009)](https://store.steampowered.com/app/10180/Call_of_Duty_Modern_Warfare_2_2009/) multiplayer experience by providing a stable platform with support for dedicated servers and modding.

A [__Steam__](https://store.steampowered.com/app/10180/Call_of_Duty_Modern_Warfare_2_2009/) installation of Modern Warfare 2 is required to run IW4x, copies from the Microsoft Store are **not compatible**.

IW4x is distributed through the [IW4x Launcher](https://github.com/iw4x/launcher).

## Compiling from Source

> [!IMPORTANT]
> **Clone** the git repository instead of downloading the ZIP, as the latter will not work.

1. Clone the repository - `git clone https://github.com/iw4x/iw4x-client.git`
2. Run `generate.bat` to initialize and update submodules and generate the Visual Studio solution
3. Open/build the generated solution file `build\iw4x.sln` with Visual Studio

To use the `iw4x.dll`, you must have a valid Modern Warfare 2 installation with the [IW4x Rawfiles](https://github.com/iw4x/iw4x-rawfiles) installed.

<details>
<summary>Development Setup</summary>

### Build to MW2 Directory

1. Right-click the IW4x solution in Visual Studio
2. Select Properties
3. Set the output directory to your MW2 install path

![](.github/assets/readme/output_directory.png)

### Setup Debugger

1. Right-click the IW4x solution in Visual Studio
2. Select Properties
3. Select Debugging
4. Set the Command value to the path of your `iw4x.exe` inside your MW2 game files

> Tip:
> - Switch to Windowed mode in-game, as breakpoints will lock the window.
> - Pressing `F5` will launch the game and attach the debugger.
> - The default hotkey for stopping the debugger is `Shift+F5`.

![](.github/assets/readme/debug_command.png)
</details>

## Premake arguments

| Argument                    | Description                                    |
|:----------------------------|:-----------------------------------------------|
| `--copy-to=PATH`            | Optional, copy the DLL to a custom folder after build, define the path here if wanted. |
| `--copy-pdb`                | Copy debug information for binaries as well to the path given via --copy-to. |
| `--disable-binary-check`    | Do not perform integrity checks on the exe. |
| `--sentry-dsn=URL`          | Submit crash reports to this Sentry DSN. Crash reporting is compiled out when it is not given. |

## Command line arguments

| Argument                | Description                                    |
|:------------------------|:-----------------------------------------------|
| `-entries`              | Print to the console a list of every asset as they are loaded from zonefiles. |
| `-stdout`               | Redirect all logging output to the terminal iw4x is started from, or if there is none, creates a new terminal window to write log information in. |
| `-console`              | Allow the game to display its own separate interactive console window. |
| `-dedicated`            | Starts the game as a headless dedicated server. |
| `-dump`                 | Write info of loaded assets to the raw folder as they are being loaded. |
| `-nointro`              | Skip game's cinematic intro.                   |
| `-version`              | Print IW4x build info on startup.              |
| `-steam`                | Enable friends feature and other Steam integrations. |
| `-unprotect-dvars`      | Allow the server to modify saved/archive dvars. |
| `-zonebuilder`          | Start the interactive zonebuilder tool console instead of starting the game. |
| `-original-str-parsing` | (ZoneBuilder mode only) Parse .str files in the same manner as the CoD4 Mod Tools. |
| `-disable-notifies`     | Disable "Anti-CFG" checks |
| `-disable-mongoose`     | Disable Mongoose HTTP server |
| `-disable-rate-limit-check` | Disable RCon rate limit checks |
| `-disable-mod-unloading` | Disable automatic mod (fs_game) unloading when disconnecting |
| `-sentryfull`           | Capture full process memory in crash reports rather than the stack and its surroundings. |
| `-sentrystack`          | Capture only stack memory in crash reports. |
| `-sentrydebug`          | Print the crash reporter's own diagnostics to the console. |

## Crash reporting

Crash reports are submitted to [Sentry](https://sentry.io) through the
[Sentry Native SDK](https://docs.sentry.io/platforms/native/), using its
out-of-process `native` backend. Three binaries make up the client side of it:

| Binary             | Role                                                                      |
|:-------------------|:--------------------------------------------------------------------------|
| `iw4x.dll`         | Holds the SDK, the scope and the in-process crash handler.                 |
| `sentry-crash.exe` | Started at launch and parked until a crash. Writes the minidump against the crashed game from the outside and uploads it, so a corrupted heap or an exhausted stack cannot take the report down with it. |
| `sentry-wer.dll`   | Registered with Windows Error Reporting. Catches fail-fast exceptions, stack buffer overruns and heap corruption, none of which reach a top level exception filter. |

All three are published with each release and must be installed side by side.

### Enabling it in a development build

Crash reporting is compiled out unless a DSN is passed to premake, so it
is off by default and release builds take the DSN from a repository
secret. To point a local build at Sentry, copy the example configuration
and fill in the DSN:

```sh
cp sentry.bash.example sentry.bash
sh generate-linux.sh release
```

Note that `sentry.bash` is ignored by git and is picked up automatically
by `generate-linux.sh`, which passes the DSN on to premake and exports
the rest of the file so `sentry-cli` can upload debug symbols from the
same shell.

On Windows the same is done with a user script, which git ignores as well.
Create `user.bat` next to `generate.bat` containing:

```bat
@echo off
call generate.bat --sentry-dsn=https://...
```

## Disclaimer

This software has been created purely for the purposes of
academic research. It is not intended to be used to attack
other systems. Project maintainers are not responsible or
liable for misuse of the software. Use responsibly.

</details>
