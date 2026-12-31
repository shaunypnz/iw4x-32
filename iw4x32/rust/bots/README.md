# iw4x32-bots - the native bot brain

`bot_native 1` (server dvar, default 0) makes every test client's per-frame usercmd come from this crate
instead of Bot Warfare's GSC. Default 0: nothing here runs; one dvar read per bot per frame.

## Seam
- `Bots::BotAiAction` (the x64 hook on the inlined SV_BotUserMove, `Bots.asm`) asks
  `IW4x32NativeBots::Think(cl)` first. For a playing test client it fills a `BotView` (origin, eye, view
  angles, health, team, current weapon's clip/stock, the nearest 32 enemies), calls `iw4x32_bots_think`, and
  turns the `BotCmd` into a `usercmd_s` exactly as the GSC path does (angles minus `ps.delta_angles`), then
  `SV_ClientThink`. Dead or spectating bots keep the stock path (GSC spawns them).
- Sight: the brain calls back into the engine (`iw4x32_bots_set_trace`): `G_TraceCapsule` with
  `CONTENTS_SOLID` from eye to eye, at most 3 traces per bot per heavy think.
- Waypoints: the same CSV Bot Warfare reads, `<fs_game or userraw>/scriptdata/waypoints/<map>_wp.csv`, loaded
  on the first frame of a map. A bare server stages no scriptdata (a live run found 0 waypoints
  and the bots stood still for 4 minutes), so the CSVs also ship inside the DLL: build.rs packs `embedded/`
  into a deflate blob and `iw4x32_bots_load_map_embedded(map)` reads it back - file first, embedded second.
  Nothing usable anywhere: bots stand and fight, they never wander blind.
- Spreading: `iw4x32_bots_frame(frame, bots)` once per server frame; at most 8 heavy thinks (traces, target
  pick, A*) per frame, every bot exactly once per round of `ceil(bots/8)` frames. Light frames re-aim at the
  held target and follow the current route.
- No state in engine memory, no GSC threads, no allocation in light frames. Every export catches panics; a
  panic answers 0 and the DLL keeps stock behaviour for that frame.

## Tests
`cargo test` (host, no game): ABI sizes vs `include/iw4x32_bots.h`, three shipped waypoint files load whole,
garbled files never panic, routes cross each map along links, a simulated bot walks > 4,000 units in 60 s,
first shot only after the 150-500 ms reaction time with aim error shrinking, no shots through walls, reload on
an empty clip, heavy-think spreading for 1..128 bots, dead bots and bad input do nothing; the embedded blob:
every member inflates and parses to its own line-1 count with bad links only where the source CSV has them
(a truncated CSV fails - proven by planting one), mp_rust matches the shipped file link for link, a bad index
pair reads as nothing.

`bot_native_stats` (console): thinks, heavy thinks, routes, failed routes, traces.
