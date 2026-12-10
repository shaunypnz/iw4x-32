<div align="center">

# IW4x-32

### Modern Warfare 2 multiplayer, but way bigger.

**Up to 128 players on one server, bots included.** Same 2009 maps, guns and killstreaks, with a lot more people in them.

[![Latest release](https://img.shields.io/github/v/release/shaunypnz/iw4x-32?label=latest&style=for-the-badge)](https://github.com/shaunypnz/iw4x-32/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/shaunypnz/iw4x-32/total?style=for-the-badge)](https://github.com/shaunypnz/iw4x-32/releases)
[![License](https://img.shields.io/badge/license-GPL--3.0-blue?style=for-the-badge)](LICENSE)

**[⬇ Download the latest release](https://github.com/shaunypnz/iw4x-32/releases/latest)** · [What's new](iw4x32/RELEASE_NOTES.md) · [Host a server](#host-a-server) · [Coming next](#-coming-next)

</div>

---

## Why IW4x-32?

Stock MW2 stops at 18 players. IW4x-32 lifts the cap to **128**. Scrapyard turns into a war zone, Rust becomes a
meat grinder, and Wasteland finally has enough people to fill it.

|  |  |
|---|---|
| 🎯 **128-player servers** | Scoreboard, minimap, kill feed, voice and killstreaks all handle a full 128-player lobby. |
| 🤖 **Fill it with bots** | Bots fill the empty slots, so a big server never feels empty. `spawnBot 10` and go. |
| 🔁 **Still plays normal IW4x** | Join ordinary 18-player IW4x servers with the same install. Nothing breaks. |
| 📦 **One file, official exe** | IW4x-32 is a single `iw4x.dll` on top of a normal IW4x install. Your `iw4x.exe` stays the official one. |
| ⚡ **Updates itself** | Every release is built and live-tested on full servers before it ships, then installs itself. |
| 🐧 **Windows, Linux, Steam Deck** | One zip. `.bat` on Windows, `.sh` on Linux and Steam Deck (Proton or Wine). |

## Install

You only need **Call of Duty: Modern Warfare 2 (2009) from Steam**. Everything else is installed for you.

| Windows | Linux / Steam Deck |
|---|---|
| Extract the zip, double-click **`IW4x-32.bat`** | Extract the zip, run **`./IW4x-32.sh`** |

The first start finds your game, installs official IW4x with the [official IW4x launcher](https://github.com/iw4x/launcher),
adds IW4x-32 and puts an **IW4x-32** shortcut on your desktop. From then on the shortcut opens a menu:

```
[1] Play IW4x-32          IW4x-32 servers up to 128 players, and normal ones
[2] Play vanilla IW4x     the official IW4x
[3] Host a 128-player server
[4] Host a normal IW4x server
[5] Uninstall IW4x-32
```

`IW4x-32.bat` / `IW4x-32.sh` also works downloaded on its own from the release page; it fetches the rest itself.

## Host a server

Pick **[3]** in the menu, or run `IW4x-32.bat --server 28961`. The first start creates `userraw\server_iw4x32.cfg` in your
game folder (server name, rcon password, map rotation). Forward the port (UDP, default 28960) and type `spawnBot 10` in
the console to add bots. IW4x-32 servers show up in the in-game server browser. More in `README.txt` inside the zip.

## 🔭 Coming next

There's a lot happening behind the scenes. A few things we're working on, with no dates promised:

- **🖥️ A 64-bit client and server.** MW2 without the 32-bit memory ceiling, which is what's been holding the player count back.
- **🎨 A modern renderer.** A new graphics backend with upscaling, HDR and proper ultrawide support. MW2 hasn't looked like this before.
- **🐧 Native Linux.** Running natively instead of through Wine.
- **🗳️ Better big-lobby play.** Map voting, squads, and a scoreboard and match stats that actually fit 100+ players.
- **🧨 Something much, much bigger.** 128 isn't the end goal. That's all we'll say for now.

⭐ **Star or watch the repo** to see these land as they ship.

## Is it safe?

- **Open source.** A fork of [iw4x/iw4x-client](https://github.com/iw4x/iw4x-client), GPL-3.0. The DLL in every release is
  built from this repo, and `files\CHANGES.txt` explains every change it makes.
- **Verified updates.** Every file's SHA-256 is in `files\SHA256SUMS.txt`, and updates are checked against those hashes
  before anything is replaced.
- **Light touch.** It only writes to your game folder (one DLL, with the official one backed up) plus a shortcut. No
  services, no registry.
- **No telemetry.** IW4x-32 builds have no crash-report DSN, so upstream's Sentry reporting stays off and nothing is uploaded.

<details>
<summary><b>For developers and the IW4x team</b></summary>

- This is the real IW4x client source with the IW4x-32 changes applied on top as ordinary commits. Search the code for
  `IW4x-32:` to find every one. That keeps it easy to follow and to rebase on new IW4x releases.
- The engine's player limits are lifted in memory at start-up by the `IW4x32` component. There is no patched `iw4x.exe`.
- The engine changes are documented entry by entry in [`iw4x32/reference/`](iw4x32/reference/README.md) (patch tables,
  each tagged `role: client` or `role: server`).
- **Branches:** `iw4x-32` (default) is upstream IW4x plus IW4x-32. `main` is the updater channel (`latest.json` only).
- **Releases** are published by GitHub Actions from version tags: `IW4x-32-<version>.zip` (client and server kit), the
  launcher scripts on their own, `latest.json` and `iw4x.dll`.
- The original binary-patched v1.x releases live at [shaunypnz/iw4x-32-old](https://github.com/shaunypnz/iw4x-32-old).
  Installed players keep auto-updating, with nothing to do.

Everything here is GPL-3.0, like IW4x. Take whatever is useful.
</details>

**Credits:** the IW4x team for IW4x. IW4x-32 by shaunypnz.

---

*Upstream IW4x README follows.*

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
