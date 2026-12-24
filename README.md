<div align="center">

# IW4x-32

### Modern Warfare 2 multiplayer, but way bigger.

**Up to <!--iw4x32:slots-->32<!--/iw4x32:slots--> players on one server, bots included.** Same 2009 maps, guns and killstreaks, with a lot more people in them.

[![Latest release](https://img.shields.io/github/v/release/shaunypnz/iw4x-32?label=latest&style=for-the-badge)](https://github.com/shaunypnz/iw4x-32/releases/latest)
[![Downloads](https://img.shields.io/github/downloads/shaunypnz/iw4x-32/total?style=for-the-badge)](https://github.com/shaunypnz/iw4x-32/releases)
[![License](https://img.shields.io/badge/license-GPL--3.0-blue?style=for-the-badge)](LICENSE)

**[⬇ Download <!--iw4x32:version-->v2.57-r5562<!--/iw4x32:version-->](https://github.com/shaunypnz/iw4x-32/releases/latest)** · built on IW4x <!--iw4x32:iw4x-->r5562<!--/iw4x32:iw4x--> · [What's new](iw4x32/RELEASE_NOTES.md) · [Host a server](#host-a-server) · [What we change](#-what-we-change-in-iw4x) · [Coming next](#-coming-next)

</div>

---

## Why IW4x-32?

Stock MW2 stops at 18 players. IW4x-32 lifts the cap to **<!--iw4x32:slots-->32<!--/iw4x32:slots-->**. Scrapyard turns into a war zone, Rust becomes a
meat grinder, and Wasteland finally has enough people to fill it.

|  |  |
|---|---|
| 🎯 **<!--iw4x32:slots-->32<!--/iw4x32:slots-->-player servers** | Scoreboard, minimap, kill feed, voice and killstreaks all handle a full <!--iw4x32:slots-->32<!--/iw4x32:slots-->-player lobby. |
| 🤖 **Fill it with bots** | Bots fill the empty slots, so a big server never feels empty. `spawnBot 10` and go. |
| 🔁 **Still plays normal IW4x** | Join ordinary 18-player IW4x servers with the same install. Nothing breaks. |
| 📦 **One file, official exe** | IW4x-32 is a single 64-bit `iw4x.dll` for the 64-bit Steam game. Its own `iw4mp.exe` loads it and is never changed. |
| ⚡ **Updates itself** | Every release is built and live-tested on full servers before it ships, then installs itself. |
| 🐧 **Windows, Linux, Steam Deck** | One zip. `.bat` on Windows, `.sh` on Linux and Steam Deck (Proton or Wine). |

## Install

You only need **Call of Duty: Modern Warfare 2 (2009) from Steam** (the 64-bit build). Everything else is installed for you.

| Windows | Linux / Steam Deck |
|---|---|
| Extract the zip, double-click **`IW4x-32.bat`** | Extract the zip, run **`./IW4x-32.sh`** |

The first start finds your game, installs official IW4x with the [official IW4x launcher](https://github.com/iw4x/launcher),
adds IW4x-32 and puts an **IW4x-32** shortcut on your desktop. From then on the shortcut opens a menu:

1. **Play IW4x-32**: IW4x-32 servers up to <!--iw4x32:slots-->32<!--/iw4x32:slots--> players, and normal ones
2. **Play vanilla IW4x**: the official IW4x
3. **Host a <!--iw4x32:slots-->32<!--/iw4x32:slots-->-player server**
4. **Host a normal IW4x server**
5. **Uninstall IW4x-32**

`IW4x-32.bat` / `IW4x-32.sh` also works downloaded on its own from the release page; it fetches the rest itself.

## Host a server

Pick **[3]** in the menu, or run `IW4x-32.bat --server 28961`. The first start creates `userraw\server_iw4x32.cfg` in your
game folder (server name, rcon password, map rotation). Forward the port (UDP, default 28960) and type `spawnBot 10` in
the console to add bots. IW4x-32 servers show up in the in-game server browser. More in `README.txt` inside the zip.

## 🔭 Coming next

There's a lot happening behind the scenes. A few things we're working on, with no dates promised:

- **🎨 A modern renderer.** A new graphics backend with upscaling, HDR and proper ultrawide support. MW2 hasn't looked like this before.
- **🐧 Native Linux.** Running natively instead of through Wine.
- **🗳️ Better big-lobby play.** Map voting, squads, and a scoreboard and match stats that actually fit 100+ players.
- **🧨 Something much, much bigger.** <!--iw4x32:slots-->32<!--/iw4x32:slots--> isn't the end goal. That's all we'll say for now.

⭐ **Star or watch the repo** to see these land as they ship.

## 🔧 What we change in IW4x

<!--iw4x32:patches-->
IW4x-32 isn't a separate game. It's **official IW4x r5562** with a short list of changes on top. Each time IW4x releases an update, the same changes are applied again to the new version, rebuilt from this source and tested on full servers before anything ships. *This section is rewritten automatically with every release.*

| | What we change | Why |
|---|---|---|
| **🎯 Player limit** | The max-players number goes from 18 to **32**. | Everything IW4x sizes by it (scoreboard, voice, clan tags, server browser) follows on its own. |
| **⚙️ Game engine** | At start-up, in memory: the game's per-player tables are made bigger and the places that use them are pointed at the new ones. | The game's `iw4mp.exe` was built for 18 players. The file on disk stays the official one. |
| **🌐 Servers & networking** | Status queries, the server browser and dedicated-server networking count past 18. | So big servers show up, fill up and keep up. Normal 18-player servers still work. |
| **🎮 Gameplay** | Voice mute, vote-kick, UAV, weapon loading and game scripts read the bigger player tables. | Without this, players above #18 would be muted, kicked or shown wrong. |
| **🔒 Updates & privacy** | Loads the IW4x-32 parts, updates from IW4x-32's own signed channel, crash reports stay off. | You get IW4x-32 updates, and nothing is uploaded. |
| **📄 Other** | Small fixes. | See the `IW4x-32:` comments in the file. |

**On every IW4x update:**
1. The new official IW4x is merged in.
2. Our changes are applied on top again. Each one is marked `IW4x-32:` in the source, so they are easy to find.
3. The DLL is built from this public source, and a clean copy of the published tree must build the same DLL.
4. It's live-tested on full 32-slot servers with bots and a real player, and on a normal IW4x server.
5. Only then is it released, and the launchers update themselves.

<details><summary><b>Every file we touch</b>: 59 IW4x files changed, 78 files of our own</summary>

| File | Area | Changes | |
|---|---|---:|---|
| `src/Components/Loader.cpp` | 🔒 Updates & privacy | 39 | IW4x file |
| `src/Components/Modules/Auth.cpp` | 📄 Other | 3 | IW4x file |
| `src/Components/Modules/Branding.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/Chat.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Console.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/D3D9Ex.cpp` | 📄 Other | 4 | IW4x file |
| `src/Components/Modules/D3D9Ex.hpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/Debug.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Dedicated.cpp` | 🌐 Servers & networking | 8 | IW4x file |
| `src/Components/Modules/Dedicated.hpp` | 🌐 Servers & networking | 4 | IW4x file |
| `src/Components/Modules/Download.cpp` | 📄 Other | 9 | IW4x file |
| `src/Components/Modules/Download.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Dvar.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/FileSystem.cpp` | 📄 Other | 3 | IW4x file |
| `src/Components/Modules/FileSystem.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/ForceUAV.cpp` | 🎮 Gameplay | 4 | IW4x file |
| `src/Components/Modules/ForceUAV.hpp` | 🎮 Gameplay | 2 | IW4x file |
| `src/Components/Modules/Localization.cpp` | 📄 Other | 5 | IW4x file |
| `src/Components/Modules/Localization.hpp` | 📄 Other | 3 | IW4x file |
| `src/Components/Modules/Logger.cpp` | 📄 Other | 6 | IW4x file |
| `src/Components/Modules/Logger.hpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/Maps.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/Maps.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Menus.cpp` | 📄 Other | 9 | IW4x file |
| `src/Components/Modules/Menus.hpp` | 📄 Other | 6 | IW4x file |
| `src/Components/Modules/ModelCache.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Operator.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Party.cpp` | 📄 Other | 9 | IW4x file |
| `src/Components/Modules/Playlist.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/QuickPatch.asm` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/QuickPatch.cpp` | 📄 Other | 6 | IW4x file |
| `src/Components/Modules/QuickPatch.hpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/RCon.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/RCon.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/RawMouse.cpp` | 📄 Other | 9 | IW4x file |
| `src/Components/Modules/RawMouse.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Rumble.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/Security.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/ServerInfo.cpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/ServerList.cpp` | 📄 Other | 5 | IW4x file |
| `src/Components/Modules/ServerList.hpp` | 📄 Other | 2 | IW4x file |
| `src/Components/Modules/Singleton.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Stats.hpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/Voice.cpp` | 🎮 Gameplay | 9 | IW4x file |
| `src/Components/Modules/Voice.hpp` | 🎮 Gameplay | 1 | IW4x file |
| `src/Components/Modules/Vote.cpp` | 🎮 Gameplay | 1 | IW4x file |
| `src/Components/Modules/Weapon.cpp` | 🎮 Gameplay | 10 | IW4x file |
| `src/Components/Modules/Weapon.hpp` | 🎮 Gameplay | 3 | IW4x file |
| `src/Components/Modules/Window.cpp` | 📄 Other | 1 | IW4x file |
| `src/Components/Modules/ZoneConvert.cpp` | 📄 Other | 13 | IW4x file |
| `src/Game/Functions.hpp` | 🎯 Player limit | 1 | IW4x file |
| `src/Game/Server.cpp` | 🎯 Player limit | 1 | IW4x file |
| `src/Game/Structs.hpp` | 🎯 Player limit | 1 | IW4x file |
| `src/Sentry/Attachment.cpp` | 📄 Other | 1 | IW4x file |
| `src/Sentry/Attachment.hpp` | 📄 Other | 1 | IW4x file |
| `src/Sentry/Runtime.cpp` | 📄 Other | 1 | IW4x file |
| `src/Utils/Hooking.cpp` | 📄 Other | 3 | IW4x file |
| `src/Utils/Hooking.hpp` | 📄 Other | 1 | IW4x file |
| `src/Utils/WebIO.cpp` | 🌐 Servers & networking | 1 | IW4x file |
| `src/Components/Modules/AimResponse.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/AimResponse.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/BuildStat.cpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/BuildStat.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/CommanderHost.cpp` | 📄 Other | 8 | ours |
| `src/Components/Modules/CommanderHost.hpp` | 📄 Other | 3 | ours |
| `src/Components/Modules/CrashStat.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/CrashStat.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/DensityLayout.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Feed.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/GatewayCore.hpp` | 📄 Other | 3 | ours |
| `src/Components/Modules/GatewayRoute.cpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/GatewayRoute.hpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/Gore.cpp` | 📄 Other | 7 | ours |
| `src/Components/Modules/Gore.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/GoreArt.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/HdTextures.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/HdTextures.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/HookMap.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/HookMap.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/IW4x32BloodProbe.cpp` | ⚙️ Game engine | 2 | ours |
| `src/Components/Modules/IW4x32BloodProbe.hpp` | ⚙️ Game engine | 1 | ours |
| `src/Components/Modules/IW4x32CommanderMenu.cpp` | ⚙️ Game engine | 6 | ours |
| `src/Components/Modules/IW4x32CommanderMenu.hpp` | ⚙️ Game engine | 1 | ours |
| `src/Components/Modules/IW4x32GraphicsMenu.hpp` | ⚙️ Game engine | 1 | ours |
| `src/Components/Modules/IW4x32NativeBots.cpp` | ⚙️ Game engine | 4 | ours |
| `src/Components/Modules/IW4x32SunShadow.hpp` | ⚙️ Game engine | 1 | ours |
| `src/Components/Modules/IW4x32X64.asm` | ⚙️ Game engine | 1 | ours |
| `src/Components/Modules/IW4x32X64.cpp` | ⚙️ Game engine | 5 | ours |
| `src/Components/Modules/IW4x32X64.hpp` | ⚙️ Game engine | 3 | ours |
| `src/Components/Modules/Iw4x32ClientIdentCore.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32ClientIdentCore.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32Ident.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32Ident.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32PkiCore.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32PkiCore.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32PkiRoots.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32PlayerCore.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Iw4x32PlayerCore.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/LightingShaders/gtao_frag.glsl` | 📄 Other | 1 | ours |
| `src/Components/Modules/LightingShaders/lighting_math.glsl` | 📄 Other | 1 | ours |
| `src/Components/Modules/LightingShaders/lighting_math.h` | 📄 Other | 1 | ours |
| `src/Components/Modules/LightingShaders/shadow_pcss_frag.glsl` | 📄 Other | 2 | ours |
| `src/Components/Modules/LowLatency.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/MatchStats.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/MatchStats.hpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/Minimap.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/ModelStat.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/ModelStat.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/MouseStatCore.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/NetModelFields.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/NetModelFields.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/NetStats.cpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/NetStats.hpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/Oob.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Oob.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/OobLimiterCore.hpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/PerfGovernor.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/PerfGovernor.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/PerfGovernorCore.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/PlayerDataStat.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/PlayerDataStat.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/StatusApi.cpp` | 📄 Other | 4 | ours |
| `src/Components/Modules/StatusApi.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/Upscale.cpp` | 📄 Other | 6 | ours |
| `src/Components/Modules/Upscale.hpp` | 📄 Other | 3 | ours |
| `src/Components/Modules/UpscaleCon.cpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/UpscaleCon.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/UpscalePass.asm` | 📄 Other | 1 | ours |
| `src/Components/Modules/UpscalePass.hpp` | 📄 Other | 2 | ours |
| `src/Components/Modules/UpscaleShaders/Fsr1Shaders.hpp` | 📄 Other | 1 | ours |
| `src/Components/Modules/UpscaleShaders/build_shaders.sh` | 📄 Other | 2 | ours |
| `src/Components/Modules/UpscaleShaders/ffx_a_ps30.h` | 📄 Other | 1 | ours |
| `src/Components/Modules/UpscaleShaders/fsr1_ps_3_0.hlsl` | 📄 Other | 1 | ours |
| `src/Components/Modules/UpscaleShaders/fsr1_vs_3_0.hlsl` | 📄 Other | 1 | ours |
| `src/Components/Modules/Wide.cpp` | 📄 Other | 3 | ours |
| `src/Components/Modules/Wide.hpp` | 📄 Other | 2 | ours |
| `src/Game/IW4x32X64Engine.hpp` | 🎯 Player limit | 1 | ours |

</details>
<!--/iw4x32:patches-->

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

- This is the real IW4x client source with the IW4x-32 changes on top, one commit per release. Search the code for
  `IW4x-32:` to find every one. That keeps it easy to follow and to rebase on new IW4x releases.
- The engine's player limits are lifted in memory at start-up. There is no patched `iw4mp.exe`: the DLL is made for one
  pinned Steam x64 build and starts nothing of itself after a Steam update until the matching IW4x-32 update is out.
- **Branches:** `iw4x32-x64` is upstream IW4x (64-bit) plus IW4x-32. `main` is the updater channel (`latest.json` only).
  The old 32-bit line (`iw4x-32`) is frozen.
- **Releases** are published by GitHub Actions from version tags (x64 only): `IW4x-32-<version>.zip` (client and server
  kit), the launcher scripts on their own, `latest.json`, `latest.json.sig` and `iw4x.dll`.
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

### Cross-compiling with MinGW-w64

On Linux, we can cross-compile IW4x using MinGW-w64. This requires GNU Make 4.3 or later and a 64-bit MinGW-w64 GCC toolchain with POSIX threads and C++20 `<format>` support. The latter should provide `x86_64-w64-mingw32-g++` and `x86_64-w64-mingw32-windres`.

We can then build IW4x as follows:

```sh
git submodule update --init
tools/linux/premake5 --mingw gmake
make -C build/mingw -j"$(nproc)" config=release_x64
```

For a Debug build, use `config=debug_x64`. The resulting DLL and Sentry helpers can be found under `build/mingw/bin/x64/Release/` (or `Debug/`).

Premake 5.0.0, `protoc` 3.20.3, and UASM 2.60 are bundled in `tools/linux/`. They require an x86_64 host with glibc 2.34 or later, and Premake also requires `libuuid`. On other hosts, install Premake 5.0.0 or later, `protoc` 3.20.3, and UASM. Note that the `protoc` version has to match the bundled Protobuf runtime. To use a different `protoc` or UASM, pass its path to make with `PROTOC=` or `UASM=`.

UASM is distributed under the [Sybase Open Watcom Public License](LEGAL), and using it constitutes acceptance of this license. If you do not accept all of its terms, do not use the bundled UASM. Its source code is available under the same license from the [UASM repository](https://github.com/Terraspace/UASM/tree/v2.60).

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
| `--copy-to=PATH`            | Copy the binaries into `PATH` after each build. |
| `--copy-pdb`                | Copy the debug information along with the binaries (requires `--copy-to`). |
| `--disable-binary-check`    | Don't verify that the game executable is the supported one. |
| `--sentry-dsn=URL`          | Submit crash reports to this Sentry DSN. Crash reporting is compiled out when it is not given. |
| `--profile`                 | Build with Tracy (see [Profiling](#profiling)). |
| `--no-buildinfo`            | Don't regenerate the build information (`version.hpp`) before each build. `generate-linux.sh` passes it since the build can't run git under Wine. |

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
| `-unprotect-dvars`      | Allow the server to modify saved/archive dvars. |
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

## Profiling

Profiling builds embed [Tracy](https://github.com/wolfpld/tracy), which streams
timing data to its viewer over the network.

### Enabling it in a development build

Profiling is compiled out unless `--profile` is passed to premake.
`generate-linux.sh` takes the same option:

```sh
sh generate-linux.sh --profile release
```

With the MinGW-w64 build from above, the option goes to premake:

```sh
tools/linux/premake5 --mingw --profile gmake
make -C build/mingw -j"$(nproc)" config=release_x64
```

Note that make doesn't notice changed compiler flags, so remove
`build/mingw` before adding `--profile` to an existing build directory
and again before dropping it.

On Windows, pass the option to `generate.bat`, for example from the
`user.bat` described in [Crash reporting](#crash-reporting):

```bat
@echo off
call generate.bat --profile
```

### Capturing a profile

Start the game, then connect the viewer (`tracy-profiler`) to `127.0.0.1`.

To record a profile without the viewer, use `tracy-capture`. For example,
to save 30 seconds into `iw4x.tracy`:

```sh
tracy-capture -o iw4x.tracy -a 127.0.0.1 -s 30
```

## Disclaimer

This software has been created purely for the purposes of
academic research. It is not intended to be used to attack
other systems. Project maintainers are not responsible or
liable for misuse of the software. Use responsibly.
