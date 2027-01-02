**IW4x-32 is Modern Warfare 2 (2009) multiplayer with up to 128 players instead of 18.** This is the 64-bit version, made for
IW4x @IW4X@. You can still join normal IW4x servers with it.

### Install
You need Call of Duty: Modern Warfare 2 (2009) from Steam.

- **Windows:** download `IW4x-32.bat` below and double-click it. If Windows says it protected your PC, click "More info" and
  then "Run anyway".
- **Linux and Steam Deck:** download `IW4x-32.sh` below and run `sh IW4x-32.sh` in a terminal. It runs through Proton or Wine.

That file downloads everything else and makes a shortcut. If you'd rather have a zip, take `IW4x-32-@VERSION@.zip`.

### New in v3.25
- A maintenance update with no notes of its own. See [what changed since v3.24](https://github.com/shaunypnz/iw4x-32/compare/v3.24-r5562...v3.25-r5562).

### New in v3.24
- A maintenance update with no notes of its own. See [what changed since v3.23](https://github.com/shaunypnz/iw4x-32/compare/v3.23-r5562...v3.24-r5562).

### New in v3.23
- A maintenance update with no notes of its own. See [what changed since v3.22](https://github.com/shaunypnz/iw4x-32/compare/v3.22-r5562...v3.23-r5562).

### New in v3.22
- A maintenance update with no notes of its own. See [what changed since v3.21](https://github.com/shaunypnz/iw4x-32/compare/v3.21-r5562...v3.22-r5562).

### New in v3.21
- A maintenance update with no notes of its own. See [what changed since v3.20](https://github.com/shaunypnz/iw4x-32/compare/v3.20-r5562...v3.21-r5562).

### New in v3.20
- A maintenance update with no notes of its own. See [what changed since v3.19](https://github.com/shaunypnz/iw4x-32/compare/v3.19-r5562...v3.20-r5562).

### New in v3.19
- Fixed a memory bug on servers. It cleared a little too much memory many times a second, and it let normal IW4x join servers with more than 18 slots
- Normal IW4x players who try to join a server with more than 18 slots now see where to download IW4x-32
- The loading screen shows the server's own message when it has one, instead of a random tip
- For server owners: sv_listForEveryone 1 shows a server with more than 18 slots in normal IW4x too, listed with 18 slots. Off by default

### New in v3.18
- If you installed IW4x with xi, its own new installer, IW4x-32 now finds that folder and works in it
- The Textures setting has a new Ultra choice. Its pictures are a separate download that is not out yet, so for now it looks the same as HD

### New in v3.16
- **The scoreboard works on full servers again.** With more than about 40 players on, holding Tab showed an empty scoreboard.
  It now lists everyone. This one is fixed on the server, so it works as soon as the server has v3.16.
- **The heartbeat sensor no longer crashes your game.** On a server with about 70 players or more, using one could close your
  game within a few minutes. You need v3.16 yourself for this fix.

### New in v3.14
- **Safer mod and map downloads from servers.** If a download stops moving for a minute, the server now ends it. Before, it could hang forever.
- **For server owners:** sending a mod or map to many players at once takes far less memory, and the server no longer re-reads the same files
  for every player who joins. Type `dlstat` in the server console to see what is being downloaded.

### New in v3.10 to v3.12
- **New bullet wounds with Vulkan.** Blood soaks into the clothes and gear where the bullet hit, moves with the body and stays on it. The
  flat red stickers on dead players are gone with both renderers. Direct3D 9 keeps the game's own blood sprays.
- **The start menu checks for updates first.** It looks for a new IW4x and a new IW4x-32 before you pick anything, shows both versions, and
  shows what it downloads and how far along it is. A new IW4x-32 is in before the menu opens.
- **A shorter start menu.** Hosting is no longer in it. To host, run `IW4x-32.bat --server`, or `./IW4x-32.sh --server` on Linux.
- **The graphics page is readable again.** The help text was drawn over the last settings. It now sits below them.
- **Commander is greyed out** in the main menu until it is finished.

### New in v3.7
- **You can join big servers over the internet again.** From v2.57 to v3.6, a server with more than 18 slots turned away every player who
  wasn't on the same PC. That was our mistake: the game never told the server it was IW4x-32, and our tests all ran on one machine. Sorry.
- **Servers for up to 128 players.** The 64-bit version stopped at 32. When you host, it now asks for 32, 64, 96 or 128 players. 32 is still
  what you get if you don't choose.
- **Players need v3.7** for servers with more than 18 slots. IW4x-32 updates itself when you start it, and an older version gets a
  message that says so.
- **Full servers no longer run out of script memory.** The game has a fixed amount for its scripts, and a server this big went past it. There
  is now about twice as much, and each player uses less of it.
- **Three crashes on big servers are fixed.** Your game could close if someone landed a knife hit before you had spawned, or when a player in one of the
  high slots changed class on a server with more than 64 players. And a killcam on a very full server could end the match for everyone.

We tested 128 with 127 bots and one real player. We haven't had 128 real people on a server yet, so please tell us how it goes.

### New in v3.6
- **Sharper ground on Rust and Estate.** The packed earth on Rust and the forest soil on Estate are new, at four times the width and height of
  the originals. Vulkan only.
- **A better first start.** If your screen has a size the game does not list, it now starts at the largest one that fits.

### New in v3.5
- **Full ray tracing is much faster.** On a Radeon RX 9070 at 1080p, five views on Rust and Estate ran 34 to 73% faster. The heaviest one, a forest view on Estate, went from 78 to 135 fps.
- **No more ghosting on your gun.** Ray-traced shadows left a crawling pattern on the weapon as you moved. They are now worked out fresh every frame.
- **Sharper ground and bushes on Rust.** The sand is new, with real pebbles and grain, and the desert bushes have an HD version. Vulkan only.
- **Calmer HD textures.** Boulders, cliffs, dirt, sand and some walls were much harsher than the originals and looked blotchy in the sun.
- **Detail now starts on High with Vulkan.** The ground no longer smears when you look along it. You can turn it back under Options > IW4X-32 GRAPHICS.
- **Your graphics choices are kept.** The renderer, shadow quality and ray tracing you picked could be forgotten after a restart.
- **Alt-tabbing is safe.** Leaving the game minimised for a few seconds could make Vulkan slow until you restarted. If your graphics driver crashes, the game now tells you and closes, where it used to freeze.
- **Closing the game leaves your server alone.** On Linux, closing it also closed an IW4x-32 server running on the same PC.
- **Smarter bots.** After respawning, they no longer act on what they saw in their last life.
- **For server owners:** long map rotations started from the host menu are no longer dropped, and an update that breaks off half way is finished at the next start.

### New in v3.4
- **Rust has 14 more HD textures.** Shipping containers inside and out, cliffs, boulders, cracked mud, broken ground and boarded walls are
  now four times as wide and high. Other maps that use them get them too. Vulkan only, on by default.
- **Ray tracing is faster.** With full ray tracing at 3072x1728 on a Radeon RX 9070, Rust went from 124 to 153 fps and Estate from 49 to 63.

### New in v3.3
- **45 new HD textures** for ground, grass, walls, wood, metal and concrete, on all 16 stock maps. We made them ourselves, at four times the
  width and height of the originals. They're on when you use Vulkan, and you can switch them off.
- **Vulkan is about 20% faster.** On a Radeon RX 570 with 17 bots on Rust, the same view went from 3,049 to 3,678 frames in 30 seconds. The old 85 fps limit is now 333 with Vulkan.
- **A sharper Vulkan picture.** Vulkan drew everything half a pixel off, which blurred the whole scene. That's fixed.
- **Better blood.** New blood pictures with Vulkan. With either renderer, headshots and heavy hits pump blood for a few seconds, and
  sniper rifles and shotguns hit harder. Your gore setting still applies.
- **Detail setting.** Floors and walls stay clean when you look along them, and grass and props keep their shape further away.
- **The Sharpening setting was labelled backwards.** "Off" sharpened the most and "Max" the least. It now says what it does,
  and that it goes with FSR 1.
- **Graphics upgrades are now Vulkan only.** Direct3D 9 looks the way the game always has. FSR, render scale, sharpening,
  better shadows and moving shadows used to work there too. If you used them, switch to Vulkan.
- **Smoother ray tracing.** Traced shadows on sand and dirt were grainy; they are now smooth. Chain-link fences cast a shadow too.
- **Vulkan asks the graphics driver for far less.** Textures share big blocks of video memory instead of taking one each.

You still start with Direct3D 9. To get the new look, pick Vulkan in the start menu or under Options > IW4X-32 GRAPHICS.

### If v2.57, v2.58, v2.59 or v2.60 didn't start for you
That was our mistake. Those versions checked the wrong game file and stopped with "unknown hash" on a normal Steam copy. This
is fixed. If IW4x-32 was already set up, just start it again and it updates itself. That first start may open plain Modern
Warfare 2, so close it and start IW4x-32 once more. If the setup itself had failed, download the file below again.

### Updating from v2.56 or older
Just start IW4x-32 like you normally do. The first start gets the new launcher and still plays the old version. The second
start moves you to 64-bit. Your old 32-bit files are kept in `IW4x-32\files\backup-x86`.

If you host more than 32 players on v2.56, you can move to 64-bit now.

### What's in the 64-bit version
- Our own Vulkan renderer. It's optional: go to Options > IW4X-32 GRAPHICS > Renderer, pick Vulkan and restart the game.
- Ray traced shadows, ambient light and reflections, if you use Vulkan and your graphics card supports it. Off by default,
  and it does cost frame rate.
- SMAA smooths jagged edges and leaves the HUD sharp. HDR for HDR screens. Both need Vulkan and are off by default.
- FSR 1 upscaling for more frames, or a higher render scale for a sharper picture.
- New blood, wounds and dismemberment, with a switch to turn them off.

Vulkan and ray tracing are new. If something looks wrong, switch the renderer back to Direct3D 9 and open an issue.

### Hosting
Pick 3 in the menu, or run `sh IW4x-32.sh --server` on Linux. The first start creates `userraw\server_iw4x32.cfg` in your
game folder. Set the server name, rcon password and maps there and restart. Forward UDP port 28960. To add bots, type
`spawnBot 10` in the server console.

### Good to know
- Start IW4x-32 with its own shortcut. Steam's Play button starts plain Modern Warfare 2.
- When IW4x changes its game file, IW4x-32 waits until we've released a matching version. Normal IW4x keeps working.
- Most of our testing is on Linux. If you have trouble on Windows, please open an issue.
- Checksums are in `files/SHA256SUMS.txt`. Every change is listed in `files/CHANGES.txt`. The source is this repo, GPL-3.0
  like IW4x, and third-party licenses are in `LEGAL` and `iw4x32/licenses/`.

<details>
<summary>IW4x changes included in this version</summary>

<!-- whats-new -->
### What's new in v3.25-r5562
A kit / launcher update on the same official **IW4x r5562**, live-tested on a 128-slot server (127 bots + a real client), and 32 slots with 31 bots, 96 slots with 48 bots.
<!-- /whats-new -->

</details>
