#include <Utils/InfoString.hpp>

#include "Loader.hpp"

#include "Modules/Auth.hpp"
#include "Modules/Exception.hpp"
#include "Modules/IPCPipe.hpp"
#include "Modules/Network.hpp"
#include "Modules/Compatibility.hpp"
#include "Modules/Logger.hpp"
#include "Modules/Sentry.hpp"
#include "Modules/UIScript.hpp"
#include "Modules/ConfigStrings.hpp"
#include "Modules/Arena.hpp"
#include "Modules/AssetHandler.hpp"
#include "Modules/Bans.hpp"
#include "Modules/Bindings.hpp"
#include "Modules/Buttons.hpp"
#include "Modules/Bots.hpp"
#include "Modules/IW4x32NativeBots.hpp"
#include "Modules/IW4x32AcCulling.hpp"
#include "Modules/IW4x32AntiCheat.hpp"
#include "Modules/Branding.hpp"
#include "Modules/BuildStat.hpp"
#include "Modules/Bullet.hpp"
#include "Modules/CardTitles.hpp"
#include "Modules/Ceg.hpp"
#include "Modules/Changelog.hpp"
#include "Modules/Chat.hpp"
#include "Modules/ClanTags.hpp"
#include "Modules/ClientCommand.hpp"
#include "Modules/ConnectProtocol.hpp"
#include "Modules/Console.hpp"
#include "Modules/Controller.hpp"
// IW4x-32: the crashstat command - the crash reporter's own state, read back on demand
#include "Modules/CrashStat.hpp"
#include "Modules/D3D9Ex.hpp"
#include "Modules/Debug.hpp"
#include "Modules/Dedicated.hpp"
#include "Modules/Discord.hpp"
#include "Modules/Discovery.hpp"
#include "Modules/Download.hpp"
// IW4x-32: the dvarflags command - the archive-flag audit PR-464 is one instance of
#include "Modules/DvarFlags.hpp"
// IW4x-32: the clipbrushstat command - the clip brush census PR-468's r_drawClipBrushes draws
#include "Modules/ClipBrushStat.hpp"
#include "Modules/Elevators.hpp"
#include "Modules/Events.hpp"
#include "Modules/FastFiles.hpp"
#include "Modules/Feed.hpp"
// IW4x-32: the minimap dots at 32 players - a draw filter on Wide's seam, no address of its own.
#include "Modules/Minimap.hpp"
#include "Modules/IW4x32ScriptPool.hpp"
#include "Modules/IW4x32Endon.hpp"
#include "Modules/IW4x32Scoreboard.hpp"
#include "Modules/IW4x32Squads.hpp"
#include "Modules/ScoreboardCompact.hpp"
#include "Modules/ScoreboardSort.hpp"
#include "Modules/IW4x32X64.hpp"
#include "Modules/ForceUAV.hpp"
// IW4x-32: the aimresponse command - PR-453's fourteen stick curves, measured.
#include "Modules/AimResponse.hpp"
#include "Modules/HookMap.hpp"
#include "Modules/HudElemStrings.hpp"
#include "Modules/Huffman.hpp"
// IW4x-32: the HD texture cache, part 1: it owns no patch site and does nothing at
// texture-upload time - one dvar (r_texturePack, on; Vulkan only), registered at dvar-init.
#include "Modules/HdTextures.hpp"
// IW4x-32: the r_backend switch. It lives with the renderer it switches (iw4x32/vkrender)
// rather than with the modules, and this is all the modules list carries of it.
#include "IW4x32Vk.hpp"
#include "Modules/Lean.hpp"
#include "Modules/Localization.hpp"
// IW4x-32: r_maxFramesInFlight, r_fpsLimit and the input-to-present numbers. It works only at the
// swap boundary and on the input the frame is about to send, so it adds no patch site - and at its
// default dvar it asks the renderer for nothing.
#include "Modules/Gore.hpp"
#include "Modules/LowLatency.hpp"
#include "Modules/MapDump.hpp"
#include "Modules/MapRotation.hpp"
#include "Modules/Maps.hpp"
// IW4x-32: per-match JSON records on the server, written at intermission - the data
// iw4x32/tools/matchstats_html.py turns into a stats page.
#include "Modules/MatchStats.hpp"
#include "Modules/Materials.hpp"
#include "Modules/Missile.hpp"
#include "Modules/ModList.hpp"
#include "Modules/ModelCache.hpp"
#include "Modules/ModelStat.hpp"
// IW4x-32: cl_netStats - the connection numbers of the local client, read on the client frame
// and drawn in the upper left corner. Nothing is sent; the read stays local.
#include "Modules/NetModelFields.hpp"
#include "Modules/NetStats.hpp"
#include "Modules/NetworkDebug.hpp"
#include "Modules/News.hpp"
#include "Modules/Node.hpp"
#include "Modules/Operator.hpp"
// IW4x-32: the out-of-band query limiter (Oob.cpp) - the dvars exist before the first packet
#include "Modules/Oob.hpp"
// IW4x-32: the edge relay route - the typed name, the route probe, the peer introductions. Its
// dvars land on OnDvarInit and its hooks sit on the connect path Party.cpp marks.
#include "Modules/GatewayRoute.hpp"
#include "Modules/Party.hpp"
#include "Modules/PerfGovernor.hpp"
#include "Modules/PlayerCommands.hpp"
#include "Modules/PlayerDataStat.hpp"
#include "Modules/PlayerMovement.hpp"
#include "Modules/PlayerName.hpp"
#include "Modules/Playlist.hpp"
#include "Modules/Profiler.hpp"
#include "Modules/QuickPatch.hpp"
#include "Modules/RawFiles.hpp"
#include "Modules/RawMouse.hpp"
#include "Modules/RCon.hpp"
#include "Modules/RemoteControl.hpp"
#include "Modules/Rumble.hpp"
#include "Modules/Security.hpp"
#include "Modules/ServerCommands.hpp"
#include "Modules/ServerDemo.hpp"
#include "Modules/ServerInfo.hpp"
#include "Modules/ServerList.hpp"
#include "Modules/Session.hpp"
#include "Modules/StatusApi.hpp"
#include "Modules/SlowMotion.hpp"
#include "Modules/StartupMessages.hpp"
#include "Modules/Stats.hpp"
#include "Modules/Streaming.hpp"
#include "Modules/StringTable.hpp"
#include "Modules/StructuredData.hpp"
#include "Modules/TextRenderer.hpp"
#include "Modules/Theatre.hpp"
#include "Modules/Threading.hpp"
#include "Modules/Toast.hpp"
#include "Modules/UIFeeder.hpp"
#include "Modules/Updater.hpp"
// IW4x-32: r_renderScale, r_upscaler and r_sharpness. Registered with the renderer it would feed -
// the dvars exist whatever the renderer is, so a player's config keeps them.
#include "Modules/Upscale.hpp"
#include "Modules/UpscalePass.hpp"
#include "Modules/Wide.hpp"
#include "Modules/VisionFile.hpp"
#include "Modules/Voice.hpp"
#include "Modules/Vote.hpp"
#include "Modules/Weapon.hpp"
#include "Modules/Window.hpp"
#include "Modules/IW4x32SunShadow.hpp"
#include "Modules/IW4x32BloodProbe.hpp"
// IW4x-32: the ragdoll probe - deaths / ragdolls started / bodies simulating, per 30 s (owner:
// "wheres ragdoll" on x64). Reads the engine's own paths; it adds no behaviour.
#include "Modules/IW4x32RagdollProbe.hpp"
#include "Modules/IW4x32GraphicsMenu.hpp"
#include "Modules/MatchSummary.hpp"
#include "Modules/Iw4x32Ident.hpp"
// IW4x-32: the Commander page (phase 1 shell: Host, Manage, Join) on the main menu.
#include "Modules/IW4x32CommanderMenu.hpp"
// IW4x-32: photo mode (part 1: the photo_selftest pipeline - record, play, one picture).
#include "Modules/IW4x32PhotoMode.hpp"
// IW4x-32: the Commander Host path (commander_host / commander_host_test): starts an x64 dedicated server.
#include "Modules/CommanderHost.hpp"
#include "Modules/Renderer.hpp"
#include "Modules/Sound.hpp"

namespace Components
{
  bool Loader::Pregame = true;
  std::vector<Component*> Loader::Components;

  bool Loader::IsPregame()
  {
    return Pregame;
  }

  void Loader::Initialize()
  {
    Pregame = true;
    Utils::Memory::GetAllocator()->clear();

    // Before anything else.
    //
    Register(new ZoneConvert());

    // IW4x-32: the grown player arrays and the slot-count sites, while every site is still stock - before any
    // other component hooks the image.
    Register(new IW4x32X64());
    Register(new IW4x32ScriptPool()); // IW4x-32: before anything runs a script
    Register(new IW4x32Endon());
    Register(new IW4x32Scoreboard());
    Register(new IW4x32Squads()); // IW4x-32: sv_squads - squads of four above 18 slots, off by default
    Register(new ScoreboardCompact()); // IW4x-32: cg_scoreboardCompact - the compact row geometry, default off
    Register(new ScoreboardSort()); // IW4x-32: cg_scoreboardCompact=1 - rows sorted team-then-score before the draw, default off

    // High priority
    //
    Register(new Singleton());

    // Note that Dvar has to come before any component that registers a dvar
    // (Auth does), so that the dvar keeps its description (see
    // Dvar::Dvar()).
    //
    Register(new Dvar());
    // IW4x-32: the dvarflags audit. It reads the pool the component above made and changes no
    // flag, so it can sit right next to it; its dvar lands on OnDvarInit like every other.
    Register(new DvarFlags());
    Register(new ClipBrushStat()); // IW4x-32: clipbrushstat - the clip brush census, PR-468's data in text
    Register(new Auth());
    Register(new Command());
    Register(new Exception());
    Register(new IPCPipe());
    Register(new Network());
    Register(new Compatibility());
    Register(new Logger());
    Register(new Sentry());
    // IW4x-32: reads the reporter the line above just made, so it comes after it. Nothing here
    // runs until someone types crashstat, and its dvar lands on OnDvarInit like every other.
    Register(new CrashStat());
    // IW4x-32: reads this binary's own build stamp and the third-party libraries it was
    // compiled against, so it needs nothing that any other component makes. Its dvar lands
    // on OnDvarInit like every other.
    Register(new BuildStat());
    // IW4x-32: the hookmap command. It only reads what the hooking layer recorded, so
    // where it sits in the list says nothing about the sites; its dvar lands on
    // OnDvarInit like every other.
    Register(new HookMap());
    // IW4x-32: reads our own player data back (the buffer the setPlayerData menu script and our
    // own command write, per PR-441). It reads the stats block and the filesystem and registers
    // nothing the game does not already have, so its place here only has to be before the first
    // console line someone could type.
    //
    Register(new PlayerDataStat());
    // IW4x-32: the aimresponse command. It reads the controller subsystem's own dvars
    // when it is typed, not when it is registered, so its place here only has to be
    // before the first console line someone could type; its dvar lands on OnDvarInit
    // like every other.
    //
    Register(new AimResponse());
    Register(new UIScript());
    Register(new ConfigStrings());
    Register(new arena());
    Register(new AssetHandler());
    Register(new Bans());
    Register(new Bindings());
    Register(new Buttons());
    Register(new Bots());
    Register(new IW4x32NativeBots()); // IW4x-32 task 1014: bot_native
    Register(new IW4x32AntiCheat()); // IW4x-32 anti-cheat: sv_antiCheat / sv_acSelfTest
    Register(new GSC::NewEngine()); // IW4x-32 script engine rewrite: script_engine (after Dvar, like bot_native)
    Register(new IW4x32AcCulling()); // IW4x-32 anti-cheat part 2: sv_acCulling (server culling)
    Register(new Branding());
    Register(new Bullet());
    Register(new CardTitles());
    Register(new Ceg());
    Register(new Changelog());
    Register(new Chat());
    Register(new ClanTags());
    Register(new ClientCommand());
    Register(new ConnectProtocol());
    Register(new Console());
    Register(new Controller());
    Register(new D3D9Ex());
    Register(new Debug());
    Register(new Dedicated());
    Register(new Discord());
    Register(new Discovery());
    Register(new Download());
    Register(new Elevators());
    Register(new Events());
    Register(new FastFiles());
    // IW4x-32: the kill feed door. It hooks a client notice path and reads nothing but the image's
    // own bytes at load, so it sits with the client-side HUD pieces rather than near the renderer.
    //
    Register(new Feed());
    // IW4x-32: the map half of the same problem. It registers no hook of its own - Wide hands out the
    // 2D draw filter - so it sits next to the feed rather than with the renderer pieces, and it must
    // be in before the first frame because the filter list is not written while the game runs.
    //
    Register(new Minimap());
    Register(new FileSystem());
    Register(new ForceUAV());
    Register(new Rumble());
    Register(new hud_elem_strings());
    Register(new Huffman());
    // IW4x-32: the stub registers its one dvar at dvar-init and touches no
    // texture; off by default, so the client stays the stock game.
    Register(new HdTextures());
    // IW4x-32: the dvar has to exist before the game reads its own command line, and the
    // Direct3DCreate9 handover before it creates a renderer.
    Register(new IW4x32Vk());
    Register(new Lean());
    Register(new Localization());
    // IW4x-32: after the renderer component, whose swap-boundary signal this is the frame limit,
    // the pacer and the measuring stick of.
    Register(new LowLatency());
    // IW4x-32: wounds that stay on the body (client-only, x64; feat/x64-gore-p1).
    //
    Register(new Gore());
    Register(new MapDump());
    Register(new MapRotation());
    Register(new Maps());
    Register(new Materials());
    Register(new Menus());
    Register(new Missile());
    Register(new ModList());
    Register(new ModelCache());
    // IW4x-32: the read-only view of the pool ModelCache just grew - the command someone types when a
    // model index allocation fails. Registered here, next to the grow, because it reads exactly what
    // ModelCache() sets up (and its modelsHaveBeenReallocated answer). Nothing runs until the command
    // does, and its dvar lands on OnDvarInit like every other dvar in this tree.
    Register(new ModelStat());
    // IW4x-32: the model-index netfields outside the clientState table, which ModelCache's own list
    // never reached, plus the command that prints what every one of them sends. Off by default - the
    // widths it can change are the wire format, so a server and a client both need the switch.
    Register(new NetModelFields());
    // IW4x-32: the net graph's numbers. Its dvar lands on OnDvarInit (a dvar made at load
    // time hangs the x64 game on the uninitialised CopyString allocator), so all this registers
    // the client-frame read and the netStats command - the draw lives on Debug's CG_Draw2D() hook.
    // With cl_netStats 0 the loop returns after one dvar read and the draw returns after the same.
    Register(new NetStats());
    Register(new NetworkDebug());
    Register(new News());
    Register(new Node());
    Register(new Operator());
    // IW4x-32: the out-of-band query limiter for getStatus/getInfo/getPlaylist. Nothing to hook:
    // the handlers these three components register ask Oob::Allow before they answer (see
    // Oob.cpp); the component itself is only the dvars and the decision core's state.
    Register(new Oob());
    // IW4x-32: server identity - answers "iw4x32Ident <nonce>" when a certificate is loaded
    // (Iw4x32Ident.cpp). It asks Oob::AllowIdent first, so it comes after the limiter.
    Register(new Iw4x32Ident());
    // IW4x-32: before Party - the component only registers dvars, verbs and the retry clock, and
    // Party's marked lines (connect / reconnect / infoResponse) call into it from the first
    // connect on.
    Register(new GatewayRoute());
    // IW4x-32: the server performance governor. Nothing to hook - it reads the
    // frame clock on the scheduler's server pipeline and drives two stock
    // server dvars (see PerfGovernor.cpp).
    Register(new PerfGovernor());
    Register(new Party());
    Register(new player_commands());
    Register(new PlayerMovement());
    Register(new PlayerName());
    Register(new Playlist());
    Register(new Profiler());
    Register(new QuickPatch());
    Register(new RawFiles());
    Register(new RawMouse());
    Register(new RCon());
    Register(new RemoteControl());
    Register(new Renderer());
    // IW4x-32: after Renderer() because the settings mean something to the frame path, and the frame
    // path is what Renderer() sets up. Nothing here patches or reads a render target yet (see
    // Upscale::ResolvePlan()); it is the three dvars and the plan line.
    Register(new Upscale());
    // IW4x-32: the frame half of the three settings above (UpscalePass.hpp): the scene drawn at
    // r_renderScale through the engine's r_scaleViewport, and the bilinear / FSR 1 pass back to full size.
    Register(new UpscalePass());
    Register(new Scheduler());
    // IW4x-32: after Scheduler() because the safe area is applied once a frame on its main
    // pipeline, and it reads the plane the renderer laid out for that frame.
    Register(new Wide());
    Register(new Security());
    Register(new ServerCommands());
    Register(new ServerDemo());
    Register(new MatchStats());
    Register(new ServerInfo());
    Register(new ServerList());
    Register(new Session());
    // IW4x-32: sv_statusApi - the read-only JSON status for sites and bots. After Scheduler()
    // because everything it does hangs on the SERVER pipeline, and nothing about a client run is
    // touched (its constructor returns before the first dvar on a non-dedicated start).
    Register(new StatusApi());
    Register(new SlowMotion());
    Register(new Sound());
    Register(new StartupMessages());
    Register(new Stats());
    Register(new streaming());
    Register(new StringTable());
    Register(new StructuredData());
    Register(new TextRenderer());
    Register(new Theatre());
    Register(new Threading());
    Register(new Toast());
    Register(new UIFeeder());
    Register(new Updater());
    Register(new VisionFile());
    Register(new Voice());
    Register(new Vote());
    Register(new Weapon());
    Register(new Window());
    Register(new IW4x32SunShadow());
    Register(new IW4x32BloodProbe());
    Register(new IW4x32RagdollProbe());
    Register(new IW4x32GraphicsMenu());
    // IW4x-32: the client's own match summary - the numbers the local player earned, kept on the
    // player's own computer. After IW4x32GraphicsMenu() because it rides the same options page and
    // its periodic save hangs on the Scheduler's pipeline.
    Register(new MatchSummary());
    // IW4x-32: the Commander page. After Menus, like the graphics page it follows: its filter
    // and its file land in Menus' lists before the first UI init reads them.
    Register(new IW4x32CommanderMenu());
    // IW4x-32: the Host path the Commander page drives (and the live test, +commander_host_test).
    Register(new CommanderHost());
    // IW4x-32: photo mode. After the menus it belongs to; the selftest only needs the
    // scheduler, the dvars and the D3D9 device, all up by here.
    Register(new IW4x32PhotoMode());

    Register(new GSC::GSC());
    Register(new ViewModelFxSetup::Setup());

    // IW4x-32: no component may have hooked over one of the engine-table sites.
    IW4x32X64::VerifyAfterLoad();
    IW4x32ScriptPool::VerifyAfterLoad();

    Pregame = false;
  }

  void Loader::Register(Component* component)
  {
    if (component)
    {
#if defined(DEBUG)
      Logger::Print("Component registered: {}\n", component->getName());
#endif
      Components.push_back(component);
    }
  }
}
