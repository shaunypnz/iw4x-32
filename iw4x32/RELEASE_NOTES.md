**IW4x-32: Modern Warfare 2 multiplayer with up to 32 players instead of 18 (bots included).** One file, `iw4x.dll`, on
top of a normal IW4x install; your `iw4x.exe` stays the official one. Normal 18-player IW4x servers keep working.

<!-- whats-new -->
### What's new in v2.55-r5510
**Now up to 128 players** (was 96). Built for official **IW4x r5510** (previous release: r5318) and live-tested on a 128-slot server (64 bots + a real client), and 32 slots with 31 bots, 96 slots with 48 bots. It carries every IW4x fix from r5318 to r5510:
- Fix Attach() to use System32 rundll32.exe
- Fix LoadServerCache() to not modify OnlineList
- Change oat submodule to latest commit
- Fix LoadWeaponFile() to keep empty last value
- Change oat submodule to latest commit
- Fix LoadMenuByName_Recursive() to accept empty files
- Fix FsRestartSync() to clear stream cache
- Change function comments to precede return types
- Fix IsUnsupported() to reject ID3 versions other than 2.3
- Change oat submodule to latest commit
- Change Menus_FindByName() to prefer exact name
- Fix DB_IsXAssetDefault() leaving database locked
- Change oat submodule to latest commit
- Add script memory usage to MT_AllocIndex() error
- Remove UserMapContainer destructor
- Remove printing from Pipe destructor
- Add unread entries check to FS_IsShippedIWD()
- Change oat to accept feeder on any menu item type
- Add LEGAL file
- Add bundled premake, protoc, and uasm for Linux
- Change premake version to 5.0.0
- Fix ZoneConvert to only convert .ff files
- Change build information to single version.hpp header
- Remove private key conversion scripts
- Change deps directory to upstream
- Change security vulnerability reporting and handling procedure
- Remove issue and remove pull request template
- Remove contributor covenant
- Change LICENSE format to markdown
- Remove CHANGELOG and CODESTYLE
- Add openscriptmenu command back on x64
- Fix server packets being processed on listen server's main thread
- Fix client command overflow from repeated notifies
- Fix out-of-bounds write in compass plane reuse
- Fix out-of-bounds write in compass missile reuse
- Fix server browser cells clipped to safe area
- Fix XP bar going off screen with adjusted safe area
- Update oat submodule
- Fix map not stopping party on dedicated server without party_enable
- Fix devmap stopping parties in wrong order
<!-- /whats-new -->

### Install
You need **Call of Duty: Modern Warfare 2 (2009) from Steam**. Nothing else - IW4x is installed for you.

| Windows | Linux / Steam Deck |
|---|---|
| Download **IW4x-32-@VERSION@.zip**, extract it, double-click **`IW4x-32.bat`** | same zip, run **`./IW4x-32.sh`** |

The first start finds your game, lets the official IW4x launcher install IW4x (made for **IW4x @IW4X@**), installs
IW4x-32 and puts an **IW4x-32** shortcut on your desktop (Linux: applications menu). From then on the shortcut opens a
menu: **play IW4x-32, play vanilla IW4x, host a 32-player server, host a normal server, uninstall** - press a number or
wait 5 s. Updates install themselves.

Only want one file? **`IW4x-32.bat`** / **`IW4x-32.sh`** below work on their own: they download the rest of this
release (every file SHA-256 checked against `latest.json`).

### Host a 32-player server
Pick **3** in the menu (or `IW4x-32.bat --server 28961` for another port). The first start makes
**`userraw\server_iw4x32.cfg`** in your game folder: set the server name, an rcon password and the map rotation there,
then restart. Forward the port (**UDP**, default 28960). Bots: `spawnBot 10` in the server console.

Upgrading from v2.0: your next start updates as usual, and the start after that tidies the old scripts away
(`Play IW4x-32.bat` etc.) and makes the new shortcut.

Every file's SHA-256 is in `files/SHA256SUMS.txt` and `latest.json`. What changed and why: `files/CHANGES.txt`.
Source: this repository (the IW4x client with the IW4x-32 changes as ordinary commits - search the code for
`IW4x-32:`), GPL-3.0 like IW4x.
