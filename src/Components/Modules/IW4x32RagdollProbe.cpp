#include <STDInclude.hpp>

#include "IW4x32RagdollProbe.hpp"
#include "Dvar.hpp"
#include "Events.hpp" // IW4x-32: the self-test half registers dvars and re-arms per level

namespace Components
{
  namespace
  {
    // The death door: CG's obituary handler (0x1400AEF70) has exactly one call site in the pinned
    // image, 0x1400AE896 (E8 D5 06 00 00). The hook goes on the CALL, not the entry: the entry's
    // seven bytes are Gore's door already, and two detours on one entry cannot both replay it.
    // Calls on: the stub counts and hands the call to the handler, which is Gore's door first and
    // the stock body after - every obituary still runs, once.
    constexpr std::uintptr_t OBIT_CALL = 0x1400AE896;
    constexpr std::uintptr_t OBITUARY = 0x1400AEF70;

    // The ragdoll start: the engine's acquire call, whose one caller in the image is the client's
    // corpse-placement function (0x1400D3280) at 0x1400D3678 (E8 D3 69 13 00). It answers 0 - and
    // the corpse stays a static model - when the physics module is not up, when the simulating
    // count has reached ragdoll_max_simulating, or when no slot is free; else the slot index.
    constexpr std::uintptr_t ACQUIRE_CALL = 0x1400D3678;
    constexpr std::uintptr_t ACQUIRE = 0x14020A050;

    // The engine's ragdoll body pool, static in the image: 32 slots (ragdoll_max_simulating's own
    // maximum), stride 0xBA0, in-use word at +0, state word at +0x30; states 3 and 4 are the
    // simulating ones - what the engine's count function (0x140209E90) sums against the dvar.
    constexpr std::uintptr_t BODY_POOL = 0x141DF3060;
    constexpr int BODY_STRIDE_DWORDS = 0xBA0 / 4;
    constexpr int BODIES = 32;

    volatile long g_Deaths = 0, g_Started = 0;
    long g_EmitDeaths = 0, g_EmitStarted = 0; // the pair the last IW4X32_RAGDOLL line carried
    bool g_Watching = false;
    bool g_SelfTestNoBotSaid = false; // the "no eligible bot" line prints once per level

    // IW4x-32: the ragdoll self-test (server side). A bare spawnBot bot never starts a fight
    // (docs-audit/bots-no-fight.md), so a short run at few bots can end with zero deaths -
    // t1798330003 and t1798333891: no obituary anywhere in four minutes on mp_rust - and the
    // counting above has nothing to count. The self-test kills ONE bot, once per level,
    // iw4x32_ragdoll_selftest seconds after a human client joins the match (default 0 = off: nobody's
    // server kills a bot by itself; a test sets it), and only when the match has produced no death yet. The kill is the fork's own "kill" command verbatim
    // (ClientCommand.cpp): clear the god-mode flags, zero health and stats[0], player_die with
    // MOD_SUICIDE - 0xC, and the pinned image's ragdoll-start gate FUN_1400d6df0 opens for
    // deathType 10..12. Everything after it is stock replication: the obit and the corpse reach
    // every client, and the probe above counts deaths=1 and the ragdoll that starts.
    Dvar::Var g_SelfTestDvar;
    int g_SelfTestStartMs = 0;
    bool g_SelfTestFired = false;
    bool g_SelfTestSites = false; // the kill is pointless if the counting sites are not there
    bool g_SelfTestNoHumanSaid = false; // the "no human client" line prints once per level

    // IW4x-32: every gate in this chain used to be silent, and t1798530087 (a queue FAIL run) read as
    // "the probe is broken": the server console carried no IW4X32_RAGDOLL line at all - no kill, no
    // skip - while the level's own first death (games_mp.log, MOD_FALLING at 5:53) landed right on
    // the 4-min window's edge, too late for the harness's last console read. Each exit below says
    // its reason once, so the next run reads the story off the server console.
    void KillOneBot(const int elapsedMs)
    {
      const auto maxClients = (*Game::sv_maxclients)->current.integer;
      auto looked = 0;
      for (auto i = 0; i < maxClients; ++i)
      {
        const auto& cl = Game::svs_clients[i];
        if (!cl.bIsTestClient || cl.header.state != Game::CS_ACTIVE)
          continue;

        auto* ent = cl.gentity;
        if (!ent || !ent->client || ent->client->sess.sessionState != Game::SESS_STATE_PLAYING
            || ent->health <= 0)
          continue;

        looked++;

        // The same TLS dance as the "kill" command: player_die reads level data through it.
        const auto bgsSlot = Game::Sys::GetTls<Game::bgs_t*>(Game::Sys::TLS_OFFSET::LEVEL_BGS);
        const auto savedBgs = *bgsSlot;
        *bgsSlot = Game::level_bgs;

        ent->flags &= ~(Game::FL_GODMODE | Game::FL_DEMI_GODMODE);
        ent->health = 0;
        ent->client->ps.stats[0] = 0;
        Game::player_die(ent, ent, ent, 100000, Game::MOD_SUICIDE, 0, nullptr, Game::HITLOC_NONE, 0);

        *bgsSlot = savedBgs;

        g_SelfTestFired = true;
        // IW4x-32: verify the kill landed before claiming it (the gate rule: a probe that always
        // reads "perfect" is broken). player_die leaves an entity that is still PLAYING and alive
        // only if it refused the death; say so instead of reporting a kill that made no obit.
        const auto died = ent->health <= 0
                          || ent->client->sess.sessionState != Game::SESS_STATE_PLAYING;
        Logger::Print("IW4X32_RAGDOLL;selftest - the server killed bot client {} {} s after a "
                      "human joined: no death yet, and bare bots never make one. 0 in "
                      "iw4x32_ragdoll_selftest turns this off. {}\n", i, elapsedMs / 1000,
                      died ? "health now 0 or below"
                           : "NOT VERIFIED - the entity is still PLAYING and alive");
        return;
      }

      // No eligible bot: keep the clock armed (the next 5 s frame looks again) but say so once.
      if (!g_SelfTestNoBotSaid)
      {
        g_SelfTestNoBotSaid = true;
        Logger::Print("IW4X32_RAGDOLL;selftest waiting - no alive PLAYING bot to kill "
                      "({} client slot(s) looked); trying again every 5 s.\n", looked);
      }
    }

    // IW4x-32: is a human sitting in the match? The self-test exists for a watching client:
    // the obit goes to the clients present at the death, and t1798393092 killed its bot at
    // server t=60 s - some 90 s before the harness client reached CA_ACTIVE - so nobody
    // counted it. The clock starts when a human is CS_ACTIVE on the server, not at level
    // start: CS_ACTIVE is what an obit needs to reach a client (PLAYING is not - a watching
    // or just-spawned human counts too), and the FAIL runs' silence named no gate, so the
    // old extra sessionState==PLAYING requirement is off the clock (measured: the two PASS
    // runs would have armed the clock at the same frame without it; no FAIL run ever read
    // its reason, and a human whose server-side sessionState lagged PLAYING stayed invisible).
    bool HumanActive()
    {
      const auto maxClients = (*Game::sv_maxclients)->current.integer;
      for (auto i = 0; i < maxClients; ++i)
      {
        const auto& cl = Game::svs_clients[i];
        if (cl.bIsTestClient || cl.header.state != Game::CS_ACTIVE || !cl.gentity)
          continue;
        return true;
      }
      return false;
    }

    void SelfTestFrame()
    {
      if (g_SelfTestFired || !g_SelfTestSites || g_SelfTestDvar.get<int>() <= 0)
        return;

      if (!HumanActive())
      {
        // Nobody to see the obit yet: wait, and start the clock when a human joins. Say so
        // once - every FAIL run of this chain was silent here, and the harness's own status
        // polls saw the human in slot 17, so the run could not tell who disagreed with whom.
        if (!g_SelfTestNoHumanSaid)
        {
          g_SelfTestNoHumanSaid = true;
          Logger::Print("IW4X32_RAGDOLL;selftest waiting - no human CS_ACTIVE client on this "
                        "server yet ({} slot(s) looked); the clock starts when one joins.\n",
                        (*Game::sv_maxclients)->current.integer);
        }
        return;
      }

      const auto now = Game::Sys_Milliseconds();
      if (g_SelfTestStartMs == 0)
      {
        g_SelfTestStartMs = now; // first frame with a human in the match
        // IW4x-32: the clock-start breadcrumb - after it the run is at most the dvar's seconds
        // from the kill, and a level rotation resets it (OnVMShutdown).
        Logger::Print("IW4X32_RAGDOLL;selftest armed - a human is in the match; one bare bot dies "
                      "in {} s unless the level made a death first.\n", g_SelfTestDvar.get<int>());
        return;
      }

      const auto elapsed = now - g_SelfTestStartMs;
      if (elapsed < g_SelfTestDvar.get<int>() * 1000)
        return;

      // A level that already produced a death is left alone - the chain runs on its own.
      auto deaths = 0;
      const auto maxClients = (*Game::sv_maxclients)->current.integer;
      for (auto i = 0; i < maxClients; ++i)
      {
        const auto& cl = Game::svs_clients[i];
        if (cl.header.state == Game::CS_ACTIVE && cl.gentity && cl.gentity->client)
          deaths += cl.gentity->client->sess.deaths;
      }

      if (deaths > 0)
      {
        // IW4x-32: say so. A death that happened BEFORE the watching client joined is invisible
        // downstream (the obit only reaches the clients present at the death), and a silent skip
        // then reads as a probe failure - t1798534257 (a queue FAIL run): the client console had
        // watching;deaths=0 and no kill, and nothing here said why.
        g_SelfTestFired = true;
        Logger::Print("IW4X32_RAGDOLL;selftest skip - the level had {} death(s) {} s in, so no bot "
                      "was killed. A client that joined after that death never saw its obit.\n",
                      deaths, elapsed / 1000);
        return;
      }

      KillOneBot(elapsed);
    }

    using Obituary_t = void (*)(int localClientNum, const int* death, unsigned int weaponKey);
    using Acquire_t = int (*)(int a1, int a2, int ownerNum, char a4, char a5, int a6, const int* a7);

    bool SiteLooksStock(std::uintptr_t site, std::uintptr_t target)
    {
      const auto* p = reinterpret_cast<const std::uint8_t*>(site);
      if (p[0] != 0xE8)
        return false;
      const auto rel = *reinterpret_cast<const std::int32_t*>(p + 1);
      return site + 5 + rel == target;
    }

    void EmitIfChanged(); // defined below, after Simulating()

    void ObitStub(const int localClientNum, const int* const death, const unsigned int weaponKey)
    {
      InterlockedIncrement(&g_Deaths);
      EmitIfChanged();
      reinterpret_cast<Obituary_t>(OBITUARY)(localClientNum, death, weaponKey);
    }

    int AcquireStub(const int a1, const int a2, const int ownerNum, const char a4, const char a5,
                    const int a6, const int* const a7)
    {
      const int body = reinterpret_cast<Acquire_t>(ACQUIRE)(a1, a2, ownerNum, a4, a5, a6, a7);
      if (body != 0)
      {
        InterlockedIncrement(&g_Started);
        EmitIfChanged();
      }
      return body;
    }

    // The engine's own count form, over the pool directly (one pass per report line).
    int Simulating()
    {
      const auto* pool = reinterpret_cast<const int*>(BODY_POOL);
      int count = 0;
      for (int i = 0; i < BODIES; ++i)
      {
        const auto* body = pool + static_cast<std::size_t>(i) * BODY_STRIDE_DWORDS;
        if (body[0] > 0)
        {
          const unsigned state = static_cast<unsigned>(body[0x30 / 4]);
          if (state - 3u < 2u)
            ++count;
        }
      }
      return count;
    }

    // IW4x-32: a line the moment a count moves, not on the next report tick. The obit, the corpse
    // and its ragdoll reach a client in one event pump, so both edges land within a frame of the
    // death; the 30 s tick nearly ran a 4-min harness out of console twice (the wanted line only
    // landed at game-time ~299 s in the two PASS runs - t1798436109, t1798502504) and missed
    // outright in a queue FAIL run. A line with started=0 is honest and never passes the
    // deaths+started gate; the acquire edge adds the matching line when the ragdoll starts.
    void EmitIfChanged()
    {
      const long deaths = g_Deaths;
      const long started = g_Started;
      if (deaths == g_EmitDeaths && started == g_EmitStarted)
        return;
      g_EmitDeaths = deaths;
      g_EmitStarted = started;
      const auto* enable = Game::Dvar_FindVar("ragdoll_enable");
      Logger::Print("IW4X32_RAGDOLL;deaths={};started={};simulating={};enabled={}\n", deaths,
                    started, Simulating(), enable ? static_cast<long>(enable->current.enabled) : -1);
    }

    void Report()
    {
      // Once we sit in a live match, say so with the counters at zero. Without this a
      // run whose bots never score (the Wine harness at few bots: no frag in minutes) is
      // indistinguishable, from the console alone, from a probe whose hooks never armed.
      // "watching" never matches a deaths=[1-9] gate: an honest zero is not a pass.
      if (!g_Watching && Game::CL_GetLocalClientConnectionState(0) == Game::CA_ACTIVE)
      {
        g_Watching = true;
        const auto* enable = Game::Dvar_FindVar("ragdoll_enable");
        Logger::Print("IW4X32_RAGDOLL;watching;deaths=0;started=0;simulating={};enabled={}\n",
                      Simulating(), enable ? static_cast<long>(enable->current.enabled) : -1);
      }
      // Safety net: the edges above print on the spot, so this only repeats the pair if a count
      // moved without an emit (it should not) - never with a line the counters do not support.
      EmitIfChanged();
    }
  }

  IW4x32RagdollProbe::IW4x32RagdollProbe()
  {
    const auto sites = SiteLooksStock(OBIT_CALL, OBITUARY) && SiteLooksStock(ACQUIRE_CALL, ACQUIRE);

    if (Dedicated::IsEnabled())
    {
      // IW4x-32: the self-test half (see above). Dedicated servers only - a listen host never
      // gets a stranger's bot killed under it; and never when the image moved the sites this
      // was written for, because then nothing would count the kill.
      g_SelfTestSites = sites;
      // IW4x-32: the module-init breadcrumb on the server (rescue step 1): a server console with no
      // IW4X32_RAGDOLL line at all can now never happen - this prints at load whether the sites
      // answered or not, and the two hooks on the client side already print their own "probe on".
      Logger::Print("IW4X32_RAGDOLL;selftest {} - obit/acquire sites {} at 0x1400AE896/"
                    "0x1400D3678.\n",
                    sites ? "armed" : "off", sites ? "stock" : "moved");
      Events::OnDvarInit([]
      {
        g_SelfTestDvar = Dvar::Register<int>("iw4x32_ragdoll_selftest", 0, 0, 600, Game::DVAR_NONE,
          "Seconds after a human client joins the match before the ragdoll self-test kills one "
          "bare bot, when the match has produced no death yet (0 = off)");
      });
      Events::OnVMShutdown([]
      {
        g_SelfTestFired = false; // a level restart is a fresh level to watch
        g_SelfTestStartMs = 0;
        g_SelfTestNoBotSaid = false;
        g_SelfTestNoHumanSaid = false;
      });
      Scheduler::Loop(SelfTestFrame, Scheduler::Pipeline::SERVER, 5s);
      return;
    }

    if (!sites)
    {
      Logger::Print("IW4X32_RAGDOLL;disabled - the obituary/acquire calls are not where this was "
                    "written for\n");
      return;
    }

    Utils::Hook(OBIT_CALL, ObitStub, HOOK_CALL).install()->quick();
    Utils::Hook(ACQUIRE_CALL, AcquireStub, HOOK_CALL).install()->quick();
    Scheduler::Loop(Report, Scheduler::Pipeline::CLIENT, 30s);
    Logger::Print("IW4X32_RAGDOLL;probe on\n");
  }
}
