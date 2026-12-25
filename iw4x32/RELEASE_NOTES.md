**IW4x-32 is Modern Warfare 2 (2009) multiplayer with up to 32 players instead of 18.** This is the 64-bit version, made for
the 64-bit Steam game and IW4x @IW4X@. You can still join normal IW4x servers with it.

### Install
You need Call of Duty: Modern Warfare 2 (2009) from Steam.

- **Windows:** download `IW4x-32.bat` below and double-click it. If Windows says it protected your PC, click "More info" and
  then "Run anyway".
- **Linux and Steam Deck:** download `IW4x-32.sh` below and run `sh IW4x-32.sh` in a terminal. It runs through Proton or Wine.

That file downloads everything else and makes a shortcut. If you'd rather have a zip, take `IW4x-32-@VERSION@.zip`.

### Updating from v2.56 or older
Just start IW4x-32 like you normally do. The first start gets the new launcher and still plays the old version. The second
start moves you to 64-bit. Your old 32-bit files are kept in `IW4x-32\files\backup-x86`.

The 64-bit version is limited to 32 players for now. If you host a bigger server, stay on v2.56, which goes up to 128. Start
it with `--no-update` so it doesn't update itself.

### What's in the 64-bit version
- Our own Vulkan renderer. It's optional: go to Options > IW4X-32 GRAPHICS > Renderer, pick Vulkan and restart the game.
- Ray traced shadows, ambient light and reflections, if you use Vulkan and your graphics card supports it. Off by default,
  and it does cost frame rate.
- FSR 1 upscaling for more frames, or a higher render scale for a sharper picture.
- New blood, wounds and dismemberment, with a switch to turn them off.

Vulkan and ray tracing are new. If something looks wrong, switch the renderer back to Direct3D 9 and open an issue.

### Hosting
Pick 3 in the menu, or run `sh IW4x-32.sh --server` on Linux. The first start creates `userraw\server_iw4x32.cfg` in your
game folder. Set the server name, rcon password and maps there and restart. Forward UDP port 28960. To add bots, type
`spawnBot 10` in the server console.

### Good to know
- After a Steam update of the game, IW4x-32 waits until we've released a matching version. Normal IW4x keeps working.
- Most of our testing is on Linux. If you have trouble on Windows, please open an issue.
- Checksums are in `files/SHA256SUMS.txt`. Every change is listed in `files/CHANGES.txt`. The source is this repo, GPL-3.0
  like IW4x, and third-party licenses are in `LEGAL` and `iw4x32/licenses/`.

<details>
<summary>IW4x changes included in this version</summary>

<!-- whats-new -->
### What's new in v2.60-r5562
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

</details>
