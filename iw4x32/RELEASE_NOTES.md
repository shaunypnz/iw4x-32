**IW4x-32 is Modern Warfare 2 (2009) multiplayer with up to 32 players instead of 18.** This is the 64-bit version, made for
IW4x @IW4X@. You can still join normal IW4x servers with it.

### Install
You need Call of Duty: Modern Warfare 2 (2009) from Steam.

- **Windows:** download `IW4x-32.bat` below and double-click it. If Windows says it protected your PC, click "More info" and
  then "Run anyway".
- **Linux and Steam Deck:** download `IW4x-32.sh` below and run `sh IW4x-32.sh` in a terminal. It runs through Proton or Wine.

That file downloads everything else and makes a shortcut. If you'd rather have a zip, take `IW4x-32-@VERSION@.zip`.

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
- **Better blood.** New blood pictures with Vulkan. With either renderer, torn limbs and headshots pump blood for a few
  seconds, body parts splash where they land, and sniper rifles and shotguns hit harder. Your gore setting still applies.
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

The 64-bit version is limited to 32 players for now. If you host a bigger server, stay on v2.56, which goes up to 128. Start
it with `--no-update` so it doesn't update itself.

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
### What's new in v3.5-r5562
A kit / launcher update on the same official **IW4x r5562**, live-tested on a 32-slot server (31 bots + a real client).
- Full ray tracing is much faster: 34 to 73% more frames per second at 1080p on an RX 9070, in five views on Rust and Estate
- No more ghosting on your gun: ray-traced shadows on it no longer trail behind when it moves
- New sand and the first HD desert bushes for Rust (Vulkan)
- Boulders, cliffs, dirt and some walls in HD are calmer: they were much harsher than the originals
- The Detail setting starts on High with Vulkan, so the ground no longer smears when you look along it
- The renderer, shadow quality and ray tracing you pick are kept after a restart
- Minimising the game no longer makes Vulkan slow, and a graphics driver crash now closes the game with a message
- Linux: closing the game no longer closes an IW4x-32 server running on the same PC
- Bots no longer act on what they saw in their last life
- Servers: long map rotations from the host menu are no longer dropped; an update that breaks off is finished at the next start
<!-- /whats-new -->

</details>
