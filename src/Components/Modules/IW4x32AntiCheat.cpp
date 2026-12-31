#include "IW4x32AntiCheat.hpp"

// IW4x-32: the scoring crate and its limits are not in the public source (a cheat would read them), and what we ship
// must build from what we publish. So a build without the crate has no anti-cheat and no sv_antiCheat.
#if __has_include("../../../iw4x32/rust/acffi/include/iw4x32_anticheat.h")

#include "Events.hpp"
#include "Logger.hpp"

#include "../../../iw4x32/rust/acffi/include/iw4x32_anticheat.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string_view>
#include <vector>

// IW4x-32: usercmd angles are shorts (0..65535 == 0..360 deg); the same conversion Bots.cpp uses.
#define IW4X32_ANGLE2SHORT(x) ((int)((x) * (USHRT_MAX + 1) / 360.0f) & USHRT_MAX)

// IW4x-32: the attack button bit (same bit the crate's self test names).
namespace
{
  constexpr int BUTTON_ATTACK = 1 << 0;
}

namespace Components
{
  namespace
  {
    constexpr auto CONTENTS_SOLID = 1;
    // the sight-trace budget per server frame: a capsule trace is a few microseconds, so a hundred
    // of them stay well inside the 0.3 ms a frame may spend; past that the spread keeps going.
    constexpr int TRACE_BUDGET = 96;

    // IW4x-32: the limits, weights, window lengths and seed are the server's, read at map start
    // from this file (docs-audit rule 5). No file: one console line, raw signals recorded, nobody
    // flagged. The crate holds no shipped number, so this file is the only source of a limit.
    const char* const AcConfigFile = "userraw/iw4x32/anticheat.json";
    bool ConfigLoaded = false;

    void LoadAcConfig()
    {
      const auto text = Utils::IO::ReadFile(AcConfigFile);
      if (text.empty())
      {
        Logger::Print("IW4X32_AC;noconfig;watch-only;no-flags\n");
        iw4x32_ac_set_config(nullptr);
        return;
      }
      // the crate re-checks every key (a missing one is an error, never a crate default); the
      // file's own text is what crosses the ABI, copied inside the shim
      if (iw4x32_ac_set_config(text.c_str()) == 0)
      {
        Logger::Print("IW4X32_AC;badconfig;watch-only;no-flags\n");
      }
    }

    // The shared sight test the watcher asks for: nothing solid between the two points (players do
    // not block it), the same trace the native bot brain uses.
    int SightTrace(const float* start, const float* end, int passClient)
    {
      Game::trace_t trace{};
      Game::G_TraceCapsule(&trace, start, end, Game::bounds_origin, passClient, CONTENTS_SOLID);
      return trace.fraction >= 1.0f && !trace.allsolid ? 1 : 0;
    }

    bool IsPlayingClient(const Game::client_s* cl)
    {
      return cl->header.state == Game::CS_ACTIVE && cl->gentity && cl->gentity->client
          && cl->gentity->client->sess.sessionState == Game::SESS_STATE_PLAYING && cl->gentity->health > 0;
    }

    void Eye(const Game::gclient_s* gc, float out[3])
    {
      const auto h = gc->ps.viewHeightCurrent > 1.0f ? gc->ps.viewHeightCurrent : 60.0f;
      out[0] = gc->ps.origin[0];
      out[1] = gc->ps.origin[1];
      out[2] = gc->ps.origin[2] + h;
    }

    // The current weapon's clip ammo, -1 when there is no weapon or no definition.
    int ClipAmmo(const Game::gclient_s* gc)
    {
      const auto& common = gc->ps.weapCommon;
      if (!common.weapon)
      {
        return -1;
      }
      const auto* def = Game::BG_GetWeaponDef(common.weapon);
      if (!def)
      {
        return -1;
      }
      for (const auto& c : common.ammoInClip)
      {
        if (c.clipIndex == def->iClipIndex)
        {
          return c.ammoCount[0];
        }
      }
      return -1;
    }

    // A game-log hitLoc string to the crate's BodyPart (0 other, 1 head, 2 chest, 3 stomach, 4 arm,
    // 5 leg, 6 gun). Prefix matches on the log's own words.
    int PartFromHitLoc(const char* s)
    {
      if (!s)
      {
        return 0;
      }
      if (!strncmp(s, "head", 4) || !strncmp(s, "helmet", 6))
      {
        return 1;
      }
      if (!strncmp(s, "neck", 4) || !strncmp(s, "torso", 5) || !strncmp(s, "chest", 5))
      {
        return 2;
      }
      if (!strncmp(s, "stomach", 7) || !strncmp(s, "abdomen", 7) || !strncmp(s, "gut", 3))
      {
        return 3;
      }
      if (!strncmp(s, "arm", 3) || !strncmp(s, "hand", 4))
      {
        return 4;
      }
      if (!strncmp(s, "leg", 3) || !strncmp(s, "foot", 4))
      {
        return 5;
      }
      if (!strncmp(s, "gun", 3) || !strncmp(s, "weapon", 6))
      {
        return 6;
      }
      return 0;
    }

    // The enemies of one player, nearest first (the order the watcher's cheat question wants).
    // Distances only - the sight test is the caller's, spread over the frame budget.
    std::size_t NearestEnemies(const Game::client_s* self, int* out, std::size_t want)
    {
      const auto* gc = self->gentity->client;
      const auto team = gc->sess.cs.team;
      struct Cand { float d; int i; };
      Cand cands[16];
      std::size_t n = 0;
      const auto maxClients = static_cast<int>(std::min<std::size_t>(
          *Game::sv_maxclients ? static_cast<std::size_t>((*Game::sv_maxclients)->current.integer)
                               : Game::MAX_CLIENTS,
          Game::MAX_CLIENTS));
      for (auto j = 0; j < maxClients && n < 16; ++j)
      {
        if (j == self - Game::svs_clients)
        {
          continue;
        }
        const auto* other = &Game::svs_clients[j];
        if (!IsPlayingClient(other))
        {
          continue;
        }
        const auto oteam = other->gentity->client->sess.cs.team;
        if (oteam == Game::TEAM_SPECTATOR)
        {
          continue;
        }
        if (team != Game::TEAM_FREE && oteam == team)
        {
          continue;
        }
        const auto* o = other->gentity->client->ps.origin;
        const float dx = o[0] - gc->ps.origin[0], dy = o[1] - gc->ps.origin[1],
                    dz = o[2] - gc->ps.origin[2];
        cands[n++] = {dx * dx + dy * dy + dz * dz, j};
      }
      std::partial_sort(cands, cands + std::min<std::size_t>(n, want), cands + n,
                        [](const Cand& a, const Cand& b) { return a.d < b.d; });
      const auto keep = std::min<std::size_t>(n, want);
      for (std::size_t k = 0; k < keep; ++k)
      {
        out[k] = cands[k].i;
      }
      return keep;
    }
  }

  void(*IW4x32AntiCheat::SV_ClientThink_Original)(Game::client_s*, Game::usercmd_s*);
  const Game::dvar_t* IW4x32AntiCheat::sv_antiCheat;
  const Game::dvar_t* IW4x32AntiCheat::sv_acSelfTest;
  long long IW4x32AntiCheat::LastAcTime = -1;
  bool IW4x32AntiCheat::MatchRunning = false;
  int IW4x32AntiCheat::ReportCounter = 0;
  int IW4x32AntiCheat::TraceCursor = 0;
  bool IW4x32AntiCheat::WasAlive[Game::MAX_CLIENTS] = {};
  bool IW4x32AntiCheat::ForcedAim[Game::MAX_CLIENTS] = {};
  IW4x32AntiCheat::EnemySnap IW4x32AntiCheat::Snap[Game::MAX_CLIENTS] = {};

  IW4x32AntiCheat::IW4x32AntiCheat()
  {
    // Server-side only: a player's client gets no detour and no watcher, exactly like the other
    // IW4x-32 server components.
    if (!Dedicated::IsEnabled())
    {
      return;
    }

    sv_antiCheat = Game::Dvar_RegisterBool("sv_antiCheat", false, Game::DVAR_NONE,
                                           "IW4x-32: watch aim, shots and commands and score cheat signals over minutes (never one alone)");
    sv_acSelfTest = Game::Dvar_RegisterBool("sv_acSelfTest", false, Game::DVAR_NONE,
                                            "IW4x-32: self test - make the first four test clients cheat (two wall-aim, two snap)");

    // A map change ends the match: the report prints, then the watcher forgets every player.
    Events::OnVMShutdown(OnVMSwitch);
    Events::OnClientConnect(OnClientConnect);
    Events::OnClientDisconnect(OnClientDisconnect);

    // Hits come off the game log's own damage and kill lines (the same 'D;'/'K;' lines MatchStats
    // reads), so no second hook into the engine's damage path is needed.
    Logger::AddGameLogListener(&OnGameLogLine);

    // The frame edge: SV_ClientThink is where every player's command enters the server. The first
    // command of a server frame opens the frame; each command feeds its player; the self test
    // overrides a planted cheater's aim here, before the original runs.
    SV_ClientThink_Original = Utils::Hook::Detour(0x140235790, 6, &IW4x32AntiCheat::SV_ClientThink_Hk);
  }

  bool IW4x32AntiCheat::Enabled()
  {
    return sv_antiCheat && sv_antiCheat->current.enabled;
  }

  bool IW4x32AntiCheat::SelfTestOn()
  {
    return Enabled() && sv_acSelfTest && sv_acSelfTest->current.enabled;
  }

  void IW4x32AntiCheat::OnVMSwitch()
  {
    if (!Enabled())
    {
      return;
    }
    MaybeReport(true);
    iw4x32_ac_reset();
    // a new map reads the server's file again; until it does the watcher is record-only
    ConfigLoaded = false;
    iw4x32_ac_set_config(nullptr);
    MatchRunning = false;
    LastAcTime = -1;
    TraceCursor = 0;
    for (auto& w : WasAlive)
    {
      w = false;
    }
  }

  void IW4x32AntiCheat::OnClientConnect(Game::client_s* cl)
  {
    if (!Enabled() || !cl)
    {
      return;
    }
    // the first player of a match starts the clock; the watcher forgets the last one
    if (!MatchRunning)
    {
      MatchRunning = true;
      iw4x32_ac_match_start(static_cast<long long>(Game::Sys_Milliseconds()));
    }
  }

  void IW4x32AntiCheat::OnClientDisconnect(int clientNum)
  {
    if (clientNum < 0 || clientNum >= static_cast<int>(Game::MAX_CLIENTS))
    {
      return;
    }
    WasAlive[clientNum] = false;
  }

  void IW4x32AntiCheat::SV_ClientThink_Hk(Game::client_s* cl, Game::usercmd_s* cmd)
  {
    if (Enabled() && cl && cmd)
    {
      const long long now = static_cast<long long>(Game::Sys_Milliseconds());

      // the first command of a server frame: open the frame, read the server's config file for
      // this match (once), plant or unplant the self test's cheaters, and now and then print
      // the report
      if (now != LastAcTime)
      {
        LastAcTime = now;
        TraceCursor = 0;
        if (!ConfigLoaded)
        {
          ConfigLoaded = true;
          LoadAcConfig();
        }
        iw4x32_ac_set_selftest(SelfTestOn() ? 1 : 0);
        MaybeReport(false);
      }

      // feed this player's frame: the server's view now, the command's buttons and clip, the
      // command's own time, and the nearest enemies with the shared sight test
      if (IsPlayingClient(cl))
      {
        FeedClient(cl, cmd, now);
      }

      // the self test: override a planted cheater's aim before the original command runs
      if (SelfTestOn())
      {
        CheatAim(cl, cmd, now);
      }
    }

    SV_ClientThink_Original(cl, cmd);
  }

  void IW4x32AntiCheat::FeedClient(Game::client_s* cl, Game::usercmd_s* cmd, long long now)
  {
    const auto clientNum = static_cast<int>(cl - Game::svs_clients);
    if (clientNum < 0 || clientNum >= static_cast<int>(Game::MAX_CLIENTS))
    {
      return;
    }
    auto* gc = cl->gentity->client;

    float eye[3];
    Eye(gc, eye);

    // a new life this frame: the watcher grants a spawn grace
    const bool spawned = !WasAlive[clientNum];
    WasAlive[clientNum] = true;

    iw4x32_ac_begin_frame(clientNum, now);
    iw4x32_ac_player_eye(eye[0], eye[1], eye[2]);
    iw4x32_ac_player_origin(gc->ps.origin[0], gc->ps.origin[1], gc->ps.origin[2]);
    iw4x32_ac_player_view(gc->ps.viewangles[0], gc->ps.viewangles[1], gc->ps.viewangles[2]);
    iw4x32_ac_player_state(static_cast<unsigned int>(cmd->buttons), ClipAmmo(gc),
                           static_cast<long long>(cmd->serverTime), cl->gentity->health,
                           (1) | (spawned ? 2 : 0)
                               | (ForcedAim[clientNum] ? 8 : 0)); // IW4x-32: the PREVIOUS frame's override - this frame's view is that command's, one server frame old

    // the nearest few enemies, each traced within the frame's sight budget. IW4x-32: an enemy
    // that did not get a trace this frame carries its LAST answer with its LAST time (up to
    // REUSE_STALE_MS old); an enemy never traced gets no answer at all. Passing "hidden, measured
    // now" for an untraced enemy would invent evidence out of a spent budget.
    int enemies[8];
    const auto n = NearestEnemies(cl, enemies, 6);
    EnemySnap next{};
    for (std::size_t k = 0; k < n; ++k)
    {
      auto* ogc = Game::svs_clients[enemies[k]].gentity->client;
      float head[3];
      Eye(ogc, head);
      int visible = -1;
      long long traced = 0;
      if (TraceCursor < TRACE_BUDGET)
      {
        ++TraceCursor;
        visible = SightTrace(eye, head, clientNum);
        traced = now;
      }
      else
      {
        for (int s = 0; s < Snap[clientNum].n; ++s)
        {
          const auto& prev = Snap[clientNum].e[s];
          if (prev.client == enemies[k] && prev.tracedMs + REUSE_STALE_MS >= now)
          {
            visible = prev.visible;
            traced = prev.tracedMs;
            break;
          }
        }
      }
      if (visible < 0)
      {
        continue;
      }
      iw4x32_ac_enemy(enemies[k], head[0], head[1], head[2], visible, traced);
      if (next.n < MaxSnap)
      {
        next.e[next.n++] = {enemies[k], {head[0], head[1], head[2]}, visible, traced};
      }
    }
    Snap[clientNum] = next; // the cheat question reads the same answers, this frame

    iw4x32_ac_end_frame();
  }

  bool IW4x32AntiCheat::CheatAim(Game::client_s* cl, Game::usercmd_s* cmd, long long now)
  {
    const auto clientNum = static_cast<int>(cl - Game::svs_clients);
    if (clientNum < 0 || clientNum >= 4 || !cl->bIsTestClient || !IsPlayingClient(cl))
    {
      return false;
    }
    auto* gc = cl->gentity->client;

    // IW4x-32: the machine is offered the frame's snapshot - the same enemies, heads and sight
    // answers the watcher was fed (a wallhack knows who is hidden; so does the watcher).
    const auto& snap = Snap[clientNum];
    float eye[3];
    Eye(gc, eye);
    iw4x32_ac_cheat_begin(clientNum, now, eye[0], eye[1], eye[2]);
    // IW4x-32 (rescue round): hand the machine the bot's real current view - the snap pick
    // "flick where he is NOT looking" is meaningless against a zero view, and small flicks
    // starve the watcher's snap detector.
    iw4x32_ac_cheat_view(gc->ps.viewangles[0], gc->ps.viewangles[1], gc->ps.viewangles[2]);
    for (int k = 0; k < snap.n; ++k)
    {
      iw4x32_ac_cheat_enemy(snap.e[k].client, snap.e[k].head[0], snap.e[k].head[1],
                            snap.e[k].head[2], snap.e[k].visible, snap.e[k].tracedMs);
    }
    const int cheat = iw4x32_ac_cheat_end();
    if (cheat == 0)
    {
      ForcedAim[clientNum] = false;
      return false;
    }
    const auto target = iw4x32_ac_cheat_target();
    if (target < 0 || target >= static_cast<int>(Game::MAX_CLIENTS))
    {
      ForcedAim[clientNum] = false;
      return false;
    }
    auto* tgc = Game::svs_clients[target].gentity->client;
    if (!tgc)
    {
      ForcedAim[clientNum] = false;
      return false;
    }
    float head[3];
    Eye(tgc, head);

    // aim where the machine says: the wall-aim cheater keeps the crosshair on its chosen victim
    // whether or not the sight test says visible; the snap cheater jumps onto its target on its
    // clock and holds it there. The same short-angle conversion the native bots use, minus the
    // player module's delta so the server rebuilds this view.
    const float dx = head[0] - eye[0], dy = head[1] - eye[1], dz = head[2] - eye[2];
    const auto deg = 180.0f / 3.14159265358979323846f;
    const float yaw = std::atan2(dy, dx) * deg;
    const float horiz = std::sqrt(dx * dx + dy * dy);
    const float pitch = std::atan2(-dz, horiz) * deg;

    // IW4x-32 (merge round): the view is overridden through the whole cheat episode, no
    // "skip when it already matches" guard. That guard starved the planted snap bots: the
    // native brain only presses attack where it sees its target, which needs the override to
    // have moved the command - so clip-drop edges and snap episodes barely overlapped and
    // SnapHit/FireOnTarget never lined up inside one life. The snap machine's own >=1 s gap
    // between episodes keeps the aim from wobbling; holding the crosshair on the target while
    // firing is exactly what an aimbot looks like.
    cmd->angles[0] = IW4X32_ANGLE2SHORT(pitch - gc->ps.delta_angles[0]);
    cmd->angles[1] = IW4X32_ANGLE2SHORT(yaw - gc->ps.delta_angles[1]);
    cmd->angles[2] = IW4X32_ANGLE2SHORT(0.0f - gc->ps.delta_angles[2]);
    ForcedAim[clientNum] = true; // IW4x-32: the feed marks the NEXT frame with this bit
    // IW4x-32: the planted cheater is held to attack while its cheat episode holds - the
    // machine's own damage. IW4x-32 (rescue round): the duty cycle must be enforced on BOTH
    // sides - press when the machine says fire, release when it says off. Forcing only the
    // press left attack welded down through the "off" half of the cycle (the native brain's
    // own press never lifted), the bots never produced shot edges, and the planted wall
    // cheaters starved the watcher's fire-on-target signal. Never reaches a real client
    // (sv_acSelfTest only).
    if (iw4x32_ac_cheat_fire())
    {
      cmd->buttons |= BUTTON_ATTACK;
    }
    else
    {
      cmd->buttons &= ~BUTTON_ATTACK;
    }
    return true;
  }

  void IW4x32AntiCheat::OnGameLogLine(const char* line)
  {
    if (!Enabled() || !line)
    {
      return;
    }
    // 'D;' damage and 'K;' kill lines: prefix ; victimGuid ; victimNum ; victimTeam ; victimName ;
    // attackerGuid ; attackerNum ; attackerTeam ; attackerName ; weapon ; damage ; mod ; hitLoc
    if ((line[0] != 'D' && line[0] != 'K') || line[1] != ';')
    {
      return;
    }
    std::vector<std::string_view> fields;
    std::string_view text(line + 2);
    std::size_t start = 0;
    while (true)
    {
      const auto at = text.find(';', start);
      if (at == std::string_view::npos)
      {
        fields.emplace_back(text.substr(start));
        break;
      }
      fields.emplace_back(text.substr(start, at - start));
      start = at + 1;
    }
    if (fields.size() < 12)
    {
      return;
    }
    const auto victim = std::atoi(fields[1].data());
    const auto shooter = std::atoi(fields[5].data());
    if (victim < 0 || victim >= static_cast<int>(Game::MAX_CLIENTS)
        || shooter < 0 || shooter >= static_cast<int>(Game::MAX_CLIENTS) || shooter == victim)
    {
      return;
    }
    const auto part = PartFromHitLoc(fields[11].data());
    iw4x32_ac_hit(shooter, victim, part, static_cast<long long>(Game::Sys_Milliseconds()));
  }

  void IW4x32AntiCheat::MaybeReport(bool force)
  {
    if (!Enabled() || !MatchRunning)
    {
      return;
    }
    // print the line at the match's end and now and then while it runs, so a console (or a log
    // gate) always has one to read; the numbers are what was measured, nothing more.
    if (!force)
    {
      if (++ReportCounter < 600) // every ~30 s at 20 fps
      {
        return;
      }
      ReportCounter = 0;
    }
    if (iw4x32_ac_report() == 0)
    {
      return;
    }
    Logger::Print("IW4X32_AC;selftest;cheaters={};found={};honest={};flagged={}\n",
                  iw4x32_ac_report_cheaters(), iw4x32_ac_report_found(),
                  iw4x32_ac_report_honest(), iw4x32_ac_report_flagged());
    if (SelfTestOn())
    {
      // IW4x-32: self-test diagnostics - what the watcher measured about the planted bots AND
      // every other player carrying evidence: verdict, whether the cheat machine really used
      // it, and the eight signal counters in tenths (snap, wall_track, fast, fire_on, recoil,
      // turn, cmd, wall_fire). Measured numbers only; they never name a player. The non-planted
      // lines are what the last run lacked (20 players flagged with no record of WHICH
      // signal); the analysis tool tools-re/ac_watch_signals.py reads them.
      for (auto c = 0; c < 4; ++c)
      {
        Logger::Print("IW4X32_AC;selftest_detail;c={};v={};x=1;e={},{},{},{},{},{},{},{}\n",
                      c, iw4x32_ac_verdict(c),
                      iw4x32_ac_evidence_tenths(c, 0), iw4x32_ac_evidence_tenths(c, 1),
                      iw4x32_ac_evidence_tenths(c, 2), iw4x32_ac_evidence_tenths(c, 3),
                      iw4x32_ac_evidence_tenths(c, 4), iw4x32_ac_evidence_tenths(c, 5),
                      iw4x32_ac_evidence_tenths(c, 6), iw4x32_ac_evidence_tenths(c, 7));
      }
      const auto maxClients = static_cast<int>(std::min<std::size_t>(
          *Game::sv_maxclients ? static_cast<std::size_t>((*Game::sv_maxclients)->current.integer)
                               : Game::MAX_CLIENTS,
          Game::MAX_CLIENTS));
      auto printed = 0;
      for (auto c = 4; c < maxClients && printed < 24; ++c)
      {
        auto worst = 0;
        for (auto s = 0; s < 8; ++s)
        {
          worst = std::max(worst, iw4x32_ac_evidence_tenths(c, s));
        }
        if (worst <= 0 && iw4x32_ac_verdict(c) == 0)
        {
          continue; // carries nothing: no line
        }
        ++printed;
        Logger::Print("IW4X32_AC;selftest_detail;c={};v={};x=0;e={},{},{},{},{},{},{},{}\n",
                      c, iw4x32_ac_verdict(c),
                      iw4x32_ac_evidence_tenths(c, 0), iw4x32_ac_evidence_tenths(c, 1),
                      iw4x32_ac_evidence_tenths(c, 2), iw4x32_ac_evidence_tenths(c, 3),
                      iw4x32_ac_evidence_tenths(c, 4), iw4x32_ac_evidence_tenths(c, 5),
                      iw4x32_ac_evidence_tenths(c, 6), iw4x32_ac_evidence_tenths(c, 7));
      }
    }
  }
}
#else
namespace Components
{
  IW4x32AntiCheat::IW4x32AntiCheat() = default;
}
#endif
