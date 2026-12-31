#include <Utils/InfoString.hpp>

#include "Dedicated.hpp"
#include "CardTitles.hpp"
#include "ClanTags.hpp"
#include "Events.hpp"
#include "Party.hpp"
#include "ServerCommands.hpp"

namespace Components
{
  SteamID Dedicated::PlayerGuids[Game::MAX_CLIENTS][2]; // IW4x-32: one per player slot

  Dvar::Var Dedicated::SVLanOnly;
  Dvar::Var Dedicated::SVMOTD;
  Dvar::Var Dedicated::COMLogFilter;
  Dvar::Var Dedicated::SnapFloor; // IW4x-32

  // IW4x-32: the per-client snapshot interval, pinned to the engine's own field.
  //
  // SV_UserinfoChanged() works the interval out from that client's 'snaps' - 1000 / min(snaps, 30),
  // 1000 when snaps is not a positive number - and stores it here (0x140237EF7 in the pinned x64
  // image), then overwrites it: 50 ms with 'onlinegame' off, 100 ms with it on (the cmove at
  // 0x140237F0D and the store at 0x140237F10). Upstream's PR-458 nops that store, so the field keeps
  // the derived value; iw4x32_snap_floor is what the server gets to hold it to. The offset is pinned
  // because the numbers written into Structs.hpp' client_s are the old x86 ones, and because a floor
  // written to the wrong field is a server that quietly does nothing.
  //
  static_assert(offsetof(Game::client_s, snapshotMsec) == 0x212EC);

  const Game::dvar_t* Dedicated::com_dedicated;

  bool Dedicated::RunningStartupCommands;
  std::vector<std::string> Dedicated::DeferredMapCommands;

  bool Dedicated::IsEnabled()
  {
    static std::optional<bool> flag;

    if (!flag.has_value())
    {
      flag.emplace(Flags::HasFlag("dedicated"));
    }

    return flag.value();
  }

  bool Dedicated::DeferMapCommand(const Command::Params* params)
  {
    if (!RunningStartupCommands)
      return false;

    DeferredMapCommands.emplace_back(params->join(0));
    return true;
  }

  bool Dedicated::IsRunning()
  {
    assert(*Game::sv_running);
    return *Game::sv_running && (*Game::sv_running)->current.enabled;
  }

  void Dedicated::InitDedicatedServer()
  {
    static const char* fastfiles[7] =
    {
      "code_post_gfx_mp",
      "localized_code_post_gfx_mp",
      "ui_mp",
      "localized_ui_mp",
      "common_mp",
      "localized_common_mp",
      "patch_mp"
    };

    std::memcpy(reinterpret_cast<void*>(0x148CCA7E0), &fastfiles, sizeof(fastfiles));
    Game::R_LoadGraphicsAssets();

    Utils::Hook::Call<void()>(0x1400FBD40)(); // CL_InitRenderer
  }

  void Dedicated::PostInitialization()
  {
    Command::Execute("exec autoexec.cfg"); // Can be used by mods / server owners at will : Currently shows an error message on a default setup
    Command::Execute("onlinegame 1");
    Command::Execute("exec default_xboxlive.cfg");
    Command::Execute("xblive_rankedmatch 1");
    Command::Execute("xblive_privatematch 1");
    Command::Execute("xblive_privateserver 0");
    Command::Execute("cl_maxpackets 125");
    Command::Execute("snaps 30");
    Command::Execute("com_maxfps 125");

    // Run the startup commands after the ones above, the same way, but before
    // we set up the session. The session is set up according to what they set
    // (party_enable, the playlist), typically in a config they exec. With
    // party_enable still at its default, for example, the session starts a
    // party on a playlist the server doesn't have and the server fails to
    // start.
    //
    // A map command, on the other hand, has to wait until the session is set
    // up, since otherwise the server never loads the map. So we hold those
    // back (see DeferMapCommand()) and run them afterwards, in order.
    //
    RunningStartupCommands = true;

    for (int i = 0; i < *Game::com_numConsoleLines; ++i)
    {
      if (*Game::com_consoleLines[i] != '\0')
      {
        Command::Execute(Game::com_consoleLines[i]);
      }
    }

    RunningStartupCommands = false;

    // IW4x-32: starting the private match puts the game rules (scr_war_timelimit, scr_war_scorelimit and so on) back to
    // their defaults. The startup commands ran before it, so what the server owner set there would be lost.
    std::vector<std::pair<std::string, std::string>> rules;
    Game::Dvar_ForEach([](const Game::dvar_t* dvar, void* list)
    {
      if (dvar->name != nullptr && std::string_view(dvar->name).starts_with("scr_"))
      {
        static_cast<decltype(rules)*>(list)->emplace_back(dvar->name, Game::Dvar_DisplayableValue(dvar));
      }
    }, &rules);

    Command::Execute("xstartprivatematch");
    //Command::Execute("xstartlobby");

    int restored = 0;
    for (const auto& [name, value] : rules)
    {
      const auto* dvar = Game::Dvar_FindVar(name.data());
      if (dvar != nullptr && value != Game::Dvar_DisplayableValue(dvar))
      {
        Game::Dvar_SetFromStringByName(name.data(), value.data());
        ++restored;
      }
    }
    if (restored != 0) Logger::Print("Kept {} game rules from the server's own settings\n", restored);

    for (const auto& command : std::exchange(DeferredMapCommands, {}))
    {
      Command::Execute(command);
    }
  }

  void Dedicated::PostInitialization_Hk()
  {
    PostInitialization();

    Utils::Hook::Call<void()>(0x1401F3BE0)(); // Com_EventLoop
  }

  void Dedicated::Com_ClampMsec(const int msec)
  {
    if (msec > 500 && msec < 500000)
    {
      Game::Com_PrintWarning(Game::CON_CHANNEL_SYSTEM, "Hitch warning: %i msec frame time\n", msec);
    }
  }

  void Dedicated::TransmitGuids()
  {
    // IW4x-32: a server command holds 1023 characters and two ids take 34. Up to 32 slots go out as they always did,
    // in one command every build reads. Above that no older build can join, and the ids go out in parts of 24 slots,
    // each starting with "@" and its first slot.
    constexpr std::size_t PART = 24;
    const auto slots = std::min<std::size_t>(std::max((*Game::sv_maxclients)->current.integer, 0), Game::MAX_CLIENTS);
    const bool parts = slots > 32;
    const auto count = parts ? slots : std::size_t{32};
    std::string list = Utils::String::VA("%c", 20);

    for (std::size_t i = 0; i < count; ++i)
    {
      if (parts && i % PART == 0)
      {
        if (i != 0)
        {
          Game::SV_GameSendServerCommand(-1, Game::SV_CMD_CAN_IGNORE, list.data());
        }
        list = std::format("{} @{}", static_cast<char>(20), i);
      }

      if (Game::svs_clients[i].header.state >= 3)
      {
        list.append(Utils::String::VA(" %llX", Game::svs_clients[i].steamID));

        Utils::InfoString info(Game::svs_clients[i].userinfo);
        list.append(Utils::String::VA(" %llX", std::strtoull(info.get("realsteamId").data(), nullptr, 16)));
      }
      else
      {
        list.append(" 0 0");
      }
    }

    Game::SV_GameSendServerCommand(-1, Game::SV_CMD_CAN_IGNORE, list.data());
  }

  void Dedicated::TimeWrapStub(Game::errorParm_t code, const char* message)
  {
    Scheduler::Once([]
    {
      std::string mapname = (*Game::sv_mapname)->current.string;

      if (!Party::IsEnabled()) // Time wrapping should not occur in party servers, but yeah...
      {
        if (mapname.empty()) mapname = "mp_rust";
        Command::Execute(std::format("map {}", mapname), true);
      }
    }, Scheduler::Pipeline::SERVER);

    Game::Com_Error(code, message);
  }

  void Dedicated::Heartbeat()
  {
    // Do not send a heartbeat if sv_lanOnly is set to true
    if (SVLanOnly.get<bool>())
    {
      return;
    }

    const auto masterPort = (*Game::com_masterPort)->current.unsignedInt;
    const auto* masterServerName = (*Game::com_masterServerName)->current.string;

    Network::Address master(Utils::String::VA("%s:%u", masterServerName, masterPort));

    Logger::Print("Sending heartbeat to master: {}:{}\n", masterServerName, masterPort);
    Network::SendCommand(master, "heartbeat", "IW4");
  }

  // IW4x-32: the floor on the snapshot stream, in ms. With the port of upstream's PR-458 the
  // interval belongs to the client: a snaps 30 client is sent one snapshot every 33 ms. That is what
  // the engine already does with onlinegame off, so it is a stock stream - but this server holds
  // Game::MAX_CLIENTS of those streams, where the image was cut for 18, so the same lever that makes
  // a small lobby smoother multiplies into the uplink (and into the frame time the performance
  // governor guards). The floor takes the faster of the two numbers: a client asking for less than
  // the floor is followed exactly, a client asking for more is sent one every floor ms.
  //
  // It writes the same field the nopped store used to write, which is what SV_SendClientMessages()
  // paces itself by. Nothing on the wire differs: no protocol, no connect string, no userinfo key,
  // no checked file (docs-audit rule, 2026-11-29) - a client cannot tell a floored server from one
  // running the stock 50 ms or 100 ms interval, and neither can a native server.
  //
  void Dedicated::ApplySnapshotFloor()
  {
    // Off is off, and off is one read of a dvar that may not exist yet: an unregistered Var reads as
    // 0, and 0 means 'leave every client as it is', so a frame before dvar init behaves exactly like a
    // build without this in it.
    //
    const int floorMsec = SnapFloor.get<int>();

    if (floorMsec == 0)
    {
      return; // every client keeps the interval the game worked out for it, at most snaps 30
    }

    for (int i = 0; i < static_cast<int>(Game::MAX_CLIENTS); ++i)
    {
      auto& client = Game::svs_clients[i];

      // Left alone on purpose: a slot that is not active, one whose interval the game has not worked
      // out yet (0 - the connect handshake paces itself, and 0 is not a fast interval to lower), and
      // one already at or past the floor.
      //
      if (client.header.state < Game::CS_ACTIVE || client.snapshotMsec == 0
          || client.snapshotMsec >= floorMsec)
      {
        continue;
      }

      client.snapshotMsec = floorMsec;
    }
  }

  // IW4x-32: snapstat - what this server's snapshot stream is actually set to, per slot. The port
  // moves a number nobody can see from the game: 'did my server start sending faster' had no answer
  // short of a debugger, and the floor is worth nothing if you cannot read which slots it decided.
  // No names, only slot numbers.
  //
  void Dedicated::PrintSnapshotIntervals()
  {
    const int floorMsec = SnapFloor.get<int>();

    if (!IsRunning())
    {
      Logger::Print("snapstat: no server running - iw4x32_snap_floor {} ms (0 = every client keeps the "
                    "interval the game works out from its own snaps)\n", floorMsec);
      return;
    }

    int active = 0, held = 0, quickest = 0;

    for (int i = 0; i < static_cast<int>(Game::MAX_CLIENTS); ++i)
    {
      const auto& client = Game::svs_clients[i];

      if (client.header.state < Game::CS_ACTIVE)
      {
        continue;
      }

      ++active;

      const Utils::InfoString info(client.userinfo);
      const int snaps = std::atoi(info.get("snaps").c_str());
      const int msec = client.snapshotMsec;

      if (msec == 0)
      {
        Logger::Print("snapstat: slot {} snaps {} - no interval worked out yet\n", i, snaps);
        continue;
      }

      // What the client's own snaps is worth with nothing in the way: the same clamp the engine
      // applies (at least 1, at most 30), so the line says which of the two numbers rules it.
      //
      int asked = snaps < 1 ? 1 : (snaps > 30 ? 30 : snaps);
      const bool floorRules = floorMsec != 0 && msec >= floorMsec && floorMsec > 1000 / asked;

      if (floorRules)
      {
        ++held;
      }

      if (quickest == 0 || msec < quickest)
      {
        quickest = msec;
      }

      Logger::Print("snapstat: slot {} snaps {} - one snapshot every {} ms, {:.1f} a second; {}\n",
        i, snaps, msec, 1000.0 / static_cast<double>(msec),
        floorMsec == 0 ? "the client's own snaps rules" :
        (floorRules ? Utils::String::VA("the %i ms floor rules", floorMsec)
                    : "the client's own snaps is slower, the floor does not apply"));
    }

    Logger::Print("snapstat: {} active of {}, iw4x32_snap_floor {} ms, {} held at the floor, quickest "
                  "stream one every {} ms\n", active, static_cast<int>(Game::MAX_CLIENTS), floorMsec, held,
      quickest);
    Logger::Print("snapstat: a stock server sent every client one every 100 ms (onlinegame is always "
                  "1 here); the port of upstream PR-458 leaves each client's own snaps in place, and "
                  "the floor is the server's answer to it\n");
  }

  Dedicated::Dedicated()
  {
    COMLogFilter = Dvar::Register<bool>("com_logFilter", true,
      Game::DVAR_LATCH, "Removes ~95% of unneeded lines from the log");

    if (IsEnabled())
    {
      // Make sure all callbacks are handled
      Scheduler::Loop(Steam::SteamAPI_RunCallbacks, Scheduler::Pipeline::SERVER);

      // Note that on x86 we also nop the 'dvar set' and 'sending splash open'
      // lines here. x64 compiles them out, so there is nothing left to silence.
      //
      Utils::Hook(0x1401F5633, InitDedicatedServer, HOOK_CALL).install()->quick(); // Com_Init_Try_Block_Function

      // steam sometimes doesn't like the server
      //
      // On x86 we return from Steam_CheckConsistency() right away. x64 inlines
      // it into Steam_Frame(), so instead we turn the jnz in front of it into a
      // jmp ('nop; jmp') and always skip it.
      //
      Utils::Hook::Set<WORD>(0x14024BC13, 0xE990);

      Utils::Hook::Set<BYTE>(0x14010E2F0, 0xC3); // self-registration on party

      // other party stuff?
      //
      // Note that x64 also inlines this into PartyHost_StartParty() twice: once
      // for the start itself and once more in what looks like the host key
      // handler, which it seems to have inlined there as well. So we jump over
      // both copies, the second one with a short jmp that we write over its
      // first instruction.
      //
      Utils::Hook::Set<BYTE>(0x14010EE40, 0xC3);
      Utils::Hook::Set<BYTE>(0x1401123E4, 0xEB);
      Utils::Hook::Set<BYTE>(0x140112610, 0xEB);
      Utils::Hook::Set<BYTE>(0x140112611, 0x5C);

      Utils::Hook::Set<BYTE>(0x1401B4DC0, 0xC3); // upnp stuff

      Utils::Hook::Set<BYTE>(0x1400FAD9F, 0x04); // make CL_Frame do client packets, even for game state 9
      Utils::Hook::Set<BYTE>(0x1402C0140, 0xC3); // init sound system (1)
      Utils::Hook::Set<BYTE>(0x140032930, 0xC3); // start render thread
      Utils::Hook::Set<BYTE>(0x1400FBD40, 0xC3); // R_Init caller
      Utils::Hook::Set<BYTE>(0x1402445A0, 0xC3); // init sound system (2)
      Utils::Hook::Set<BYTE>(0x1400F1750, 0xC3); // Com_Frame audio processor?
      Utils::Hook::Set<BYTE>(0x140101C10, 0xC3); // called from Com_Frame, seems to do renderer stuff
      Utils::Hook::Set<BYTE>(0x1400F8190, 0xC3); // CL_CheckForResend, which tries to connect to the local server constantly

      // Note that the x64 R_Shutdown() doesn't have the bsp checks that we nop
      // on x86, and it compiles out the warnings about removed subsystems that
      // we nop there as well.
      //
      Utils::Hook::Set<BYTE>(0x1402A8D20, 0xC3); // some mixer-related function called on shutdown
      Utils::Hook::Set<BYTE>(0x1401F4960, 0);    // masterServerName flags

      Utils::Hook::Nop(0x1400FD65E, 2);          // some check preventing proper game functioning
      Utils::Hook::Nop(0x1402366FB, 6);          // cl->messageAcknowledge > cl->gamestateMessageNum check in SV_ExecuteClientMessage
      Utils::Hook::Nop(0x1400FD682, 5);          // some deinit renderer function
      Utils::Hook::Nop(0x1402A42FE, 5);          // function detecting video card, causes Direct3DCreate9 to be called

      // recommended settings check
      //
      // On x86 this is one run of code that we just nop. x64 interleaves the
      // check with restoring registers, so we can't nop all of it. Instead we
      // nop the call and jump over the rest of the check.
      //
      Utils::Hook::Nop(0x1401F53A5, 5);
      Utils::Hook::Set<BYTE>(0x1401F53BC, 0xEB);

      Utils::Hook::Nop(0x1402A4355, 5);          // Disable splash screen

      // do not trigger host migration, even if the server is a 'bad host'
      // Note that x64 inlines the bad host test into its caller, so this is
      // where we jump over it.
      //
      Utils::Hook::Set<BYTE>(0x14023A4EF, 0xEB);

      // IW4x-32: upstream's PR-458 - send each client snapshots at the rate IT asked for.
      //
      // SV_UserinfoChanged() works the interval out from that client's 'snaps' and stores it, and
      // then overwrites it: 100 ms with 'onlinegame' set, 50 ms without it. PostInitialization()
      // always sets onlinegame, so a dedicated server here sent every client 10 snapshots a second
      // and the 'snaps 30' it sets below never reached the wire. Nopping the overwrite (six bytes,
      // the store at 0x140237F10; verified against the pinned image by check_snap.py) leaves the
      // derived value in place - the stream the engine itself runs with onlinegame off, per client.
      //
      Utils::Hook::Nop(0x140237F10, 6);

      // isHost script call return 0
      Utils::Hook::Nop(0x14019863B, 4);

      // r_loadForRenderer default to 0
      Utils::Hook::Set<BYTE>(0x14002E80B, 0);

      // disable cheat protection on onlinegame
      Utils::Hook::Set<BYTE>(0x1400FAF69, 0x80);

      // some d3d9 call on error
      Utils::Hook::Set<BYTE>(0x140033AD0, 0xC3);

      // stop saving a config_mp.cfg
      // Note that x64 inlines Com_WriteConfiguration() into Com_Frame(), so we
      // always take the jump over it.
      //
      Utils::Hook::Set<WORD>(0x1401F3EF8, 0xE990);

      // don't load the config
      Utils::Hook::Nop(0x1401F51BF, 5);

      // Intercept time wrapping
      Utils::Hook(0x14023A714, TimeWrapStub, HOOK_CALL).install()->quick();

      Events::OnDvarInit([]
      {
        SVMOTD = Dvar::Register<const char*>("sv_motd", "", Game::DVAR_NONE, "A custom message of the day for servers");
        SVLanOnly = Dvar::Register<bool>("sv_lanOnly", false, Game::DVAR_NONE, "Don't act as node");

        // IW4x-32: the server's own say on the snapshot stream this component just handed to the
        // clients (see ApplySnapshotFloor). 0 - the default - is what upstream's PR-458 does: every
        // client gets exactly the rate it asked for.
        //
        SnapFloor = Dvar::Register<int>("iw4x32_snap_floor", 0, 0, 1000, Game::DVAR_NONE,
          "Never send a client snapshots faster than one every this many ms; 0 (the default) is each "
          "client's own snaps");

        static const char* g_dedicatedEnumNames[] =
        {
          "listen server",
          "dedicated LAN server",
          "dedicated internet server",
          nullptr,
        };

        // IW5MP Dedicated Server adds another flag. That flag should not exist on this version of IW4
        com_dedicated = Game::Dvar_RegisterEnum("dedicated", g_dedicatedEnumNames, 2, Game::DVAR_ROM, "True if this is a dedicated server");
        // Dedicated only behaviour from IW5MP Dedicated Server.
        if (com_dedicated->current.integer != 1 && com_dedicated->current.integer != 2)
        {
          Game::DvarValue value;
          value.integer = 0;
          Game::Dvar_SetVariant(const_cast<Game::dvar_t*>(com_dedicated), value, Game::DVAR_SOURCE_INTERNAL);
        }
      });

      // Post initialization point
      Utils::Hook(0x1401F6776, PostInitialization_Hk, HOOK_CALL).install()->quick();

      // Leave the startup commands to PostInitialization(). Com_Init() runs
      // them right away, and a map command that runs this early sets
      // sv_running before IW4 has loaded the database. Com_Init() then skips
      // its remaining initialization once it sees sv_running, our post
      // initialization point included. So we never set up the session and
      // the server never gets going. Note that the error path of Com_Init()
      // also runs them, which we leave alone.
      //
      Utils::Hook::Nop(0x1401F487C, 5); // Com_AddStartupCommands

      Utils::Hook(0x1401F407C, Dedicated_Com_ClampMsec_Stub, HOOK_JUMP).install()->quick(); // Com_Frame_Try_Block_Function
      Utils::Hook::Nop(0x1401F407C + 5, 1);

      // Transmit custom data
      Scheduler::Loop([]
      {
        CardTitles::SendCustomTitlesToClients();
        ClanTags::SendClanTagsToClients();
      }, Scheduler::Pipeline::SERVER, 10s);

      // Heartbeats
      Scheduler::Once(Heartbeat, Scheduler::Pipeline::SERVER);
      Scheduler::Loop(Heartbeat, Scheduler::Pipeline::SERVER, 2min);

      // IW4x-32: snapstat, and the floor it reads. The loop is the whole cost of the option when it
      // is off: one dvar read per server frame, no walk of the client array.
      //
      Command::Add("snapstat", PrintSnapshotIntervals);
      Scheduler::Loop(ApplySnapshotFloor, Scheduler::Pipeline::SERVER);
    }
    else
    {
      ZeroMemory(PlayerGuids, sizeof(PlayerGuids));

      // Intercept server commands
      // Note that on x86 we also tell Steam that we played with each player.
      // That goes through the Steam proxy, which the x64 build doesn't have (see
      // premake5.lua for why).
      //
      ServerCommands::OnCommand(20, [](const Command::Params* params)
      {
        // IW4x-32: TransmitGuids() sends two ids for every slot of MAX_CLIENTS, so the reader follows the
        // same constant - a fixed 18 here would drop the guid of every player above slot 17.
        const char* head = params->get(1);
        const bool part = head[0] == '@';
        const int first = part ? std::atoi(head + 1) : 0;
        const int arg = part ? 2 : 1;
        const int count = part ? (params->size() - arg) / 2 : static_cast<int>(Game::MAX_CLIENTS);
        for (int i = 0; i < count; ++i)
        {
          const int client = first + i;
          if (client < 0 || client >= static_cast<int>(Game::MAX_CLIENTS)) break;
          PlayerGuids[client][0].bits = std::strtoull(params->get(2 * i + arg), nullptr, 16);
          PlayerGuids[client][1].bits = std::strtoull(params->get(2 * i + arg + 1), nullptr, 16);
        }

        return true;
      });
    }

    Scheduler::Loop([]
    {
      if (IsRunning())
      {
        TransmitGuids();
      }
    }, Scheduler::Pipeline::SERVER, 15s);
  }
}

void Dedicated_Com_ClampMsec(int msec)
{
  Components::Dedicated::Com_ClampMsec(msec);
}
