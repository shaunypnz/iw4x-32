**IW4x-32: Modern Warfare 2 multiplayer with up to 32 players instead of 18 (bots included).** One file, a 64-bit
`iw4x.dll`, for the 64-bit Steam game: its own `iw4mp.exe` loads it and is never changed. Normal 18-player IW4x
servers keep working.

<!-- whats-new -->
### What's new in v2.57-r5562
Built for official **IW4x r5562** (previous release: r5510) and live-tested on a 32-slot server (31 bots + a real client). It carries every IW4x fix from r5510 to r5562:
- Fix rcon lockout through failed attempts budget
- Fix IsShippedIwd() declaration to take std::string_view
- Reuse the dvars when refreshing the menu copies
- Fix Alt+Enter not changing the display mode
- Apply suggestion from @wroyca
- Share the shipped-iwd list with Sentry
- Keep IW4x's own and the DLC iwds in the shipped-iwd table
- Fix 'IWD modified.' when a mod's iwd is updated in game
- Change dedicated server snapshots to follow client snaps
- Send dedicated server snapshots every 50 ms
- Correct download progress
- Show download status before the first bytes arrive
- Fix Sentry upload by pinning sentry-cli to 3.8.2
- Add GSC logprint and print channels missing methods
- Add GSC line and print3d missing methods
- Change controller menus to category pages
- Fix dvar enum menu items showing first value for named values
- Fix controller aim settings not persisting across restarts
- Fix online servers ending up in favourites after a source switch
- Fix glass piece double free in shatter by id
- Add channel histories to CDN workflows
- Add CDN promote workflow
- Add CDN publish job to release workflow
- Add CDN publish job to build workflow
- Add CDN publish workflow
- Tighten comment
- Fix empty fastfiles hiding the ones in later groups
- Fix zone conversion failing on fastfiles the game never reads
- Fix ZoneConvert converting leftover fastfiles over the launcher's
- Add DS4Windows deadzone mode
- Add opt-in controller ADS sprint lock
- Add aim_curve dvar for choosing stick response curve
- Fix device discovery scanning after stop request
- Fix haptic audio callback racing endpoint assignment
- Fix driver outliving its device when a controller is removed
- Fix rumble_fields offsets and reversed broadcast check
- Remove unused controller frame ring
- Remove -disable-notifies from README
- Remove stb
- Remove BotLib precompiler
<!-- /whats-new -->

### Install
You need **Call of Duty: Modern Warfare 2 (2009) from Steam**, the 64-bit build. Nothing else - IW4x is installed for you.

| Windows | Linux / Steam Deck |
|---|---|
| Download **IW4x-32-@VERSION@.zip**, extract it, double-click **`IW4x-32.bat`** | same zip, run **`./IW4x-32.sh`** |

The first start finds your game, lets the official IW4x launcher install IW4x (made for **IW4x @IW4X@**), installs
IW4x-32 and puts an **IW4x-32** shortcut on your desktop (Linux: applications menu). From then on the shortcut opens a
menu: **play IW4x-32, play vanilla IW4x, host a 32-player server, host a normal server, uninstall** - press a number or
wait 5 s. Updates install themselves.

Only want one file? **`IW4x-32.bat`** / **`IW4x-32.sh`** below work on their own: they download the rest of this
release (every file SHA-256 checked against `latest.json`, and `latest.json` checked against its signature).

Coming from the old 32-bit IW4x-32? Start it once: your official IW4x files go back to the game folder, the 64-bit
IW4x-32 goes in, and the 32-bit copies are kept in `IW4x-32\files\backup-x86\`.

**Hosting more than 32 slots?** The 64-bit version supports up to **32** players for now. v2.56-r5510 (32-bit) was the
last release with up to 128.

### Vulkan renderer and ray tracing (optional)
The game starts with Direct3D 9 as always. To try IW4x-32's own Vulkan renderer: **Options > IW4X-32 GRAPHICS >
Renderer > Vulkan**, then start the game again. With a ray-tracing graphics card, **Ray tracing** on the same page adds
traced sun shadows, ambient light and reflections; it costs frame rate and is off by default. Both are new: if something
looks wrong, set Renderer back to Direct3D 9.

### Host a 32-player server
Pick **3** in the menu (Linux: `./IW4x-32.sh --server`). The first start makes **`userraw\server_iw4x32.cfg`** in your
game folder: set the server name, an rcon password and the map rotation there, then restart. Forward the port
(**UDP 28960**). Bots: `spawnBot 10` in the server console.

The dll is made for one Steam build of `iw4mp.exe` (its SHA-256 is pinned). After a Steam update IW4x-32 starts
nothing of itself until the matching IW4x-32 update is out; vanilla IW4x keeps working all the while.

Every file's SHA-256 is in `files/SHA256SUMS.txt` and `latest.json`. What changed and why: `files/CHANGES.txt`.
Source: this repository (the IW4x client with the IW4x-32 changes as ordinary commits - search the code for
`IW4x-32:`), GPL-3.0 like IW4x. Third-party licenses: `LEGAL` and `iw4x32/licenses/`.
