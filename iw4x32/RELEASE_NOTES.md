**IW4x-32 is Modern Warfare 2 (2009) multiplayer with up to 32 players instead of 18.** This is the 64-bit version, made for
IW4x @IW4X@. You can still join normal IW4x servers with it.

### Install
You need Call of Duty: Modern Warfare 2 (2009) from Steam.

- **Windows:** download `IW4x-32.bat` below and double-click it. If Windows says it protected your PC, click "More info" and
  then "Run anyway".
- **Linux and Steam Deck:** download `IW4x-32.sh` below and run `sh IW4x-32.sh` in a terminal. It runs through Proton or Wine.

That file downloads everything else and makes a shortcut. If you'd rather have a zip, take `IW4x-32-@VERSION@.zip`.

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
### What's new in v2.61-r5562
A kit / launcher update on the same official **IW4x r5562**, live-tested on a 32-slot server (31 bots + a real client).
- IW4x-32 starts on normal Steam copies again. v2.57 to v2.60 checked the wrong game file and stopped with "unknown hash"
- If IW4x isn't installed yet, or is too old, the launcher now gets it for you before the first start
- The launcher updates itself first, so a launcher problem can't block its own fix
- Vulkan: the sun's glare is drawn
<!-- /whats-new -->

</details>
