#include "IW4x32AcCulling.hpp"

#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"

namespace Components
{
  namespace
  {
    // the watcher's and the native bots' sight mask: glass, foliage, fences and smoke are not solid to it, so they are open
    constexpr auto CONTENTS_SOLID = 1;

    // the engine's mark for a frame that came from the archive (killcam)
    constexpr auto ARCHIVED_FRAME = -10000000;

    constexpr auto STAY_MS = 500;              // once visible he stays sent this long
    constexpr auto PROOF_MS = 380;             // a "nothing open" result is not used for longer than this
    constexpr auto MOVED_FAR = 200.0f;         // this far from where the proof stood: the proof says nothing
    constexpr auto LOOK_AHEAD_MS = 150;        // plus the viewer's ping
    constexpr auto LATE_MS = 100;              // whoever is in plain sight must have been sent at least this long
    constexpr auto SHOT_MS = 2000;             // a shot shows on the compass; silenced ones are sent too
    constexpr auto REPORT_MS = 30000;
    constexpr auto NEAR_DISTANCE = 300.0f;     // this close he is always sent
    constexpr auto STEP_DISTANCE = 1200.0f;    // whoever makes a sound inside this is sent: the client plays it itself
    constexpr auto SENSOR_DISTANCE = 2000.0f;  // the heartbeat sensor's screen
    constexpr auto START_SPEED = 280.0f;       // whoever stands still can be this fast a moment later
    constexpr auto STEP_SPEED = 110.0f;        // slower than this makes no steps
    constexpr auto SIDE_ROOM = 48.0f;          // both boxes are at least this much wider than the player
    constexpr auto JUMP_ROOM = 40.0f;          // and a jump higher
    constexpr auto GAP = 52.0f;                // no two places the sight test looks from or to are further apart
    constexpr auto WALL_GAP = 2.0f;            // a place in front of a wall is this far from it
    constexpr auto PATH_STEP_MS = 30;          // both are followed along their way in steps of this
    constexpr auto PATH_MS = 360;              // for so long: a proof holds until he has run half his box, and LATE_MS on top
    constexpr std::size_t MAX_PLACES = 32;
    constexpr auto BUDGET_MS = 0.38;           // per server frame for everything here; what is not tested in time is sent
    constexpr auto MOST_DEBT_MS = 4.0;         // one test can cost several frames' worth: it is paid back before the next
    constexpr auto LATE_LINES = 20;            // late cases written out per map

    constexpr auto LOOKS_PER_FRAME = 512;      // pairs looked at per server frame, whether they need a test or not

    enum Why { WHY_NO, WHY_TEAM, WHY_CAMERA, WHY_RADAR, WHY_SHOT, WHY_NEAR, WHY_STEP, WHY_SENSOR, WHY_CARRIES, WHY_COUNT };

    // one report window
    struct Window
    {
      long long since;
      long long hidden;    // enemies left out of a snapshot, and all living enemies there were to send
      long long enemies;
      long long audited;   // sight tests that found an enemy in plain sight, and how many of those were sent too late
      long long late;
      long long tested;    // pairs put through the sight test
      long long frames;    // server frames
      long long looked;    // pairs looked at in them, tested or not, and the viewers there were
      long long viewers;
      long long why[WHY_COUNT]; // enemies a snapshot had to carry whatever the walls say, by the rule that said so
      long long noProof;   // and those sent because no sight test was recent enough
      double ms;
    } Stats;

    double LeftMs;      // of the budget: a frame that took more leaves less to the next one
    int LateLines;

    using Clock = std::chrono::steady_clock;

    double MsSince(const Clock::time_point start)
    {
      return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    }

    float DistanceSq(const float* a, const float* b)
    {
      const auto x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
      return x * x + y * y + z * z;
    }

    float Speed(const Game::playerState_s& ps)
    {
      constexpr float zero[3]{};
      return std::sqrt(DistanceSq(ps.velocity, zero));
    }

    Game::gclient_s* Player(const int num)
    {
      const auto& cl = Game::svs_clients[num];
      return cl.header.state == Game::CS_ACTIVE && cl.gentity ? cl.gentity->client : nullptr;
    }

    bool Living(const int num)
    {
      const auto* player = Player(num);
      return player && player->sess.sessionState == Game::SESS_STATE_PLAYING && Game::svs_clients[num].gentity->health > 0;
    }

    using Point = std::array<float, 3>;

    bool Open(const Point& from, const Point& to, const int viewer, const int enemy)
    {
      return Game::SV_SightTrace(from.data(), to.data(), Game::bounds_origin, viewer, enemy, CONTENTS_SOLID, 0, nullptr, 0) != 0;
    }

    // how far along that way he can get before a wall stops him
    float Reach(const Point& from, const float* way, const float length, const int passEntity)
    {
      const Point to{from[0] + way[0] * length, from[1] + way[1] * length, from[2] + way[2] * length};
      Game::trace_t trace{};
      Game::G_TraceCapsule(&trace, from.data(), to.data(), Game::bounds_origin, passEntity, CONTENTS_SOLID);
      return trace.allsolid ? 0.0f : std::max(0.0f, trace.fraction * length - WALL_GAP);
    }

    // the places on that way, at most GAP apart, the last one where the way ends
    void AddPlaces(Point* places, std::size_t& count, const Point& from, const float* way, const float length)
    {
      const auto steps = static_cast<int>(std::ceil(length / GAP));
      for (auto i = 1; i <= steps && count < MAX_PLACES; ++i)
      {
        const auto at = length * static_cast<float>(i) / static_cast<float>(steps);
        places[count++] = {from[0] + way[0] * at, from[1] + way[1] * at, from[2] + way[2] * at};
      }
    }
  }

  void (*IW4x32AcCulling::SendClientMessages_Original)() = nullptr;
  IW4x32AcCulling::EmitPacketEntities_t IW4x32AcCulling::EmitPacketEntities_Original = nullptr;
  IW4x32AcCulling::IsVisible_t IW4x32AcCulling::IsVisible_Original = nullptr;

  const Game::dvar_t* IW4x32AcCulling::sv_acCulling = nullptr;
  const Game::dvar_t* IW4x32AcCulling::sv_acCullingLoad = nullptr;
  const Game::dvar_t* IW4x32AcCulling::sv_antiCheat = nullptr;

  IW4x32AcCulling::Pair IW4x32AcCulling::Pairs[MAX_PLAYERS][MAX_PLAYERS];
  IW4x32AcCulling::Decision IW4x32AcCulling::Decisions[MAX_PLAYERS][KEPT_FRAMES];
  int IW4x32AcCulling::DecisionAt[MAX_PLAYERS];
  long long IW4x32AcCulling::FiredMs[MAX_PLAYERS];
  unsigned int IW4x32AcCulling::ServerFrame = 0;
  long long IW4x32AcCulling::NowMs = 0;
  std::size_t IW4x32AcCulling::Cursor = 0;
  int IW4x32AcCulling::EmittingTo = -1;

  IW4x32AcCulling::IW4x32AcCulling()
  {
    if (!Dedicated::IsEnabled())
    {
      return;
    }

    sv_acCulling = Game::Dvar_RegisterBool("sv_acCulling", false, Game::DVAR_NONE,
                                           "IW4x-32: do not send a player the enemies he cannot see (needs sv_antiCheat)");

    sv_acCullingLoad = Game::Dvar_RegisterBool("sv_acCullingLoad", false, Game::DVAR_NONE,
                                               "IW4x-32 test only: count the bots as viewers too, as on a full server");

    Events::OnVMShutdown(OnVMSwitch);
    Events::OnClientConnect([](Game::client_s* cl) { ForgetPlayer(static_cast<int>(cl - Game::svs_clients)); });
    Events::OnClientDisconnect(ForgetPlayer);

    // Whole instructions, none of them position dependent: push rbx/rsi/rdi/r12; mov rax,rsp + mov [rax+20h],r9d;
    // mov [rsp+8],rbx.
    SendClientMessages_Original = Utils::Hook::Detour(0x140240040, 6, &SendClientMessages_Hk);
    EmitPacketEntities_Original = Utils::Hook::Detour(0x14023FB00, 7, &EmitPacketEntities_Hk);
    IsVisible_Original = Utils::Hook::Detour(0x140240D70, 5, &IsVisible_Hk);
  }

  bool IW4x32AcCulling::CullingOn()
  {
    if (!sv_antiCheat)
    {
      sv_antiCheat = Game::Dvar_FindVar("sv_antiCheat");
    }

    return sv_acCulling->current.enabled && sv_antiCheat && sv_antiCheat->current.enabled;
  }

  // A bot is written a snapshot about once a second that nobody looks at: it costs sight tests, and its figures say
  // nothing about a player's. Only the load test counts bots.
  bool IW4x32AcCulling::IsViewer(const int num)
  {
    const auto& cl = Game::svs_clients[num];
    return cl.header.state == Game::CS_ACTIVE && (!cl.bIsTestClient || sv_acCullingLoad->current.enabled);
  }

  // The kept decisions stay through both of these: a client may still get a difference against a frame from before.
  void IW4x32AcCulling::OnVMSwitch()
  {
    if (CullingOn())
    {
      Report(true);
    }

    std::memset(Pairs, 0, sizeof(Pairs));
    std::memset(FiredMs, 0, sizeof(FiredMs));
    Cursor = 0;
    LeftMs = 0.0;
    LateLines = 0;
  }

  void IW4x32AcCulling::ForgetPlayer(const int num)
  {
    if (num < 0 || num >= MAX_PLAYERS)
    {
      return;
    }

    FiredMs[num] = 0;
    for (auto i = 0; i < MAX_PLAYERS; ++i)
    {
      Pairs[num][i] = {};
      Pairs[i][num] = {};
    }
  }

  // Who has to be sent whatever the walls say. Cheap checks only; when in doubt, yes.
  int IW4x32AcCulling::AlwaysSent(const int viewer, const int enemy)
  {
    const auto* v = Player(viewer);
    const auto* e = Player(enemy);
    const auto& vps = v->ps;
    const auto& eps = e->ps;

    const auto team = v->sess.cs.team;
    if (team == Game::TEAM_SPECTATOR || e->sess.cs.team == Game::TEAM_SPECTATOR
        || (team != Game::TEAM_FREE && team == e->sess.cs.team))
    {
      return WHY_TEAM;
    }

    // his eyes are not where he stands (killstreak cameras, turrets, anything he is linked to), or he watches someone else
    if (vps.clientNum != viewer || vps.linkFlags != 0 || vps.viewlocked != 0)
    {
      return WHY_CAMERA;
    }

    // the compass: his radar, and shots
    if (vps.radarEnabled || v->sess.hasRadar)
    {
      return WHY_RADAR;
    }

    if (FiredMs[enemy] && NowMs - FiredMs[enemy] <= SHOT_MS)
    {
      return WHY_SHOT;
    }

    const auto distance = DistanceSq(vps.origin, eps.origin);
    if (distance <= NEAR_DISTANCE * NEAR_DISTANCE)
    {
      return WHY_NEAR;
    }

    if (distance <= STEP_DISTANCE * STEP_DISTANCE
        && (Speed(eps) > STEP_SPEED || eps.groundEntityNum == Game::ENTITYNUM_NONE || eps.weapState[0].weaponState != 0
            || eps.weapState[1].weaponState != 0))
    {
      return WHY_STEP;
    }

    if (distance <= SENSOR_DISTANCE * SENSOR_DISTANCE && vps.weapCommon.weapon)
    {
      const auto* weapon = Game::BG_GetWeaponCompleteDef(vps.weapCommon.weapon);
      if (weapon && weapon->motionTracker)
      {
        return WHY_SENSOR;
      }
    }

    // he carries something: an entity tied to him, a head icon, or an objective that follows him
    const auto* ent = Game::svs_clients[enemy].gentity;
    if (ent->tagChildren || ent->s.iHeadIcon)
    {
      return WHY_CARRIES;
    }

    for (const auto& objective : Game::level->objectives)
    {
      if (objective.state != Game::OBJST_EMPTY && objective.entNum == enemy)
      {
        return WHY_CARRIES;
      }
    }

    return WHY_NO;
  }

  bool IW4x32AcCulling::ProofHolds(const Pair& pair, const Game::playerState_s& viewer, const Game::playerState_s& enemy)
  {
    return pair.blockedMs && NowMs - pair.blockedMs <= PROOF_MS
      && DistanceSq(viewer.origin, pair.viewerAt) <= pair.viewerRoom * pair.viewerRoom
      && DistanceSq(enemy.origin, pair.enemyAt) <= pair.enemyRoom * pair.enemyRoom;
  }

  // Hidden, or sent for so short a time that he would be late if he were in plain sight now.
  bool IW4x32AcCulling::AuditOpen(const Pair& pair)
  {
    return pair.hidden || (pair.sentSince && NowMs - pair.sentSince < LATE_MS);
  }

  // The sight test: from the eye, both sides of it and a jump up, to head, chest, feet, both sides and the weapon's tip.
  // Both boxes are as wide as the player can get in the look-ahead, and the result is only used until one of them has
  // moved half of that, so the other half is always still ahead of him.
  void IW4x32AcCulling::TestPair(const int viewer, const int enemy)
  {
    const auto& vps = Player(viewer)->ps;
    const auto& eps = Player(enemy)->ps;
    auto& pair = Pairs[viewer][enemy];

    // the engine has no ping for a bot
    const auto ping = Game::svs_clients[viewer].bIsTestClient ? 50 : std::clamp(Game::svs_clients[viewer].ping, 0, 500);
    const auto ahead = static_cast<float>(ping + LOOK_AHEAD_MS) / 1000.0f;
    // a proof made while he stands has to hold for the sprint he starts right after it
    const auto viewerSide = SIDE_ROOM + std::max(Speed(vps), START_SPEED) * ahead;
    const auto enemySide = SIDE_ROOM + std::max(Speed(eps), START_SPEED) * ahead;

    // seen a moment ago: he stays sent, so the answer is settled. Not while the audit below still has to look at him.
    if (pair.visibleMs && NowMs - pair.visibleMs < STAY_MS / 2 && !AuditOpen(pair))
    {
      return;
    }

    ++Stats.tested;

    const auto height = std::max(eps.viewHeightCurrent, 16.0f);
    const auto yaw = eps.viewangles[1] * (3.14159265f / 180.0f);
    const Point eye{vps.origin[0], vps.origin[1], vps.origin[2] + std::max(vps.viewHeightCurrent, 8.0f)};
    const Point head{eps.origin[0], eps.origin[1], eps.origin[2] + height + 4.0f};
    const Point chest{eps.origin[0], eps.origin[1], eps.origin[2] + height * 0.7f};
    const Point feet{eps.origin[0], eps.origin[1], eps.origin[2] + 6.0f};

    const auto plain = Open(eye, head, viewer, enemy) || Open(eye, chest, viewer, enemy) || Open(eye, feet, viewer, enemy);
    if (plain)
    {
      // the audit: he is in plain sight now, so he must have been on the way to this viewer for a while
      ++Stats.audited;
      const auto moved = DistanceSq(vps.origin, pair.viewerAt) > MOVED_FAR * MOVED_FAR
        || DistanceSq(eps.origin, pair.enemyAt) > MOVED_FAR * MOVED_FAR;
      if ((pair.hidden && !moved) || (pair.sentSince && !pair.jumped && NowMs - pair.sentSince < LATE_MS))
      {
        ++Stats.late;
        if (LateLines < LATE_LINES)
        {
          ++LateLines;
          Logger::Print("IW4X32_AC;culllate;viewer={};enemy={};hidden={};sentfor={};proofage={};viewermoved={:.0f}/{:.0f};"
                        "enemymoved={:.0f}/{:.0f};viewerspeed={:.0f};enemyspeed={:.0f};distance={:.0f};rule={};"
                        "proof={:.0f},{:.0f},{:.0f}>{:.0f},{:.0f},{:.0f};now={:.0f},{:.0f},{:.0f}>{:.0f},{:.0f},{:.0f}\n",
                        viewer, enemy, pair.hidden, pair.sentSince ? NowMs - pair.sentSince : -1,
                        pair.blockedMs ? NowMs - pair.blockedMs : -1,
                        std::sqrt(DistanceSq(vps.origin, pair.viewerAt)), pair.viewerRoom,
                        std::sqrt(DistanceSq(eps.origin, pair.enemyAt)), pair.enemyRoom, Speed(vps), Speed(eps),
                        std::sqrt(DistanceSq(vps.origin, eps.origin)), AlwaysSent(viewer, enemy),
                        pair.viewerAt[0], pair.viewerAt[1], pair.viewerAt[2], pair.enemyAt[0], pair.enemyAt[1], pair.enemyAt[2],
                        vps.origin[0], vps.origin[1], vps.origin[2], eps.origin[0], eps.origin[1], eps.origin[2]);
        }
      }
    }

    auto open = plain;
    if (!open)
    {
      const Point tip{eps.origin[0] + std::cos(yaw) * 40.0f, eps.origin[1] + std::sin(yaw) * 40.0f, eps.origin[2] + height * 0.85f};
      open = Open(eye, tip, viewer, enemy);
    }

    // where both are at the same moment when they go on as they do now. The places further down are too far apart to
    // find a narrow opening that two running players pass at once.
    const auto viewerSpeed = Speed(vps), enemySpeed = Speed(eps);
    if (!open && std::max(viewerSpeed, enemySpeed) > STEP_SPEED / 2.0f)
    {
      const auto wayOf = [](const Game::playerState_s& ps, const float speed)
      {
        const auto by = speed > 1.0f ? 1.0f / speed : 0.0f;
        return Point{ps.velocity[0] * by, ps.velocity[1] * by, ps.velocity[2] * by};
      };
      const auto viewerWay = wayOf(vps, viewerSpeed), enemyWay = wayOf(eps, enemySpeed);
      constexpr auto pathTime = static_cast<float>(PATH_MS) / 1000.0f;
      const auto viewerEnd = Reach(eye, viewerWay.data(), viewerSpeed * pathTime, viewer);
      const auto enemyEnd = Reach(chest, enemyWay.data(), enemySpeed * pathTime, enemy);
      const auto along = [](const Point& from, const Point& way, const float length)
      {
        return Point{from[0] + way[0] * length, from[1] + way[1] * length, from[2] + way[2] * length};
      };

      for (auto ms = PATH_STEP_MS; ms <= PATH_MS && !open; ms += PATH_STEP_MS)
      {
        const auto time = static_cast<float>(ms) / 1000.0f;
        const auto from = along(eye, viewerWay, std::min(viewerSpeed * time, viewerEnd));
        const auto enemyAt = std::min(enemySpeed * time, enemyEnd);
        for (const auto* point : {&head, &chest, &feet})
        {
          open = open || Open(from, along(*point, enemyWay, enemyAt), viewer, enemy);
        }
      }
    }

    if (!open)
    {
      auto dx = eps.origin[0] - vps.origin[0];
      auto dy = eps.origin[1] - vps.origin[1];
      const auto length = std::max(1.0f, std::sqrt(dx * dx + dy * dy));
      dx /= length;
      dy /= length;

      // both may step to either side, jump, and go on the way they are running
      const float left[3]{-dy, dx, 0.0f}, right[3]{dy, -dx, 0.0f}, up[3]{0.0f, 0.0f, 1.0f};
      const auto places = [&](Point* out, const Point& from, const Game::playerState_s& ps, const float side, const int self)
      {
        std::size_t count = 0;
        out[count++] = from;
        AddPlaces(out, count, from, up, Reach(from, up, JUMP_ROOM, self));
        AddPlaces(out, count, from, left, Reach(from, left, side, self));
        AddPlaces(out, count, from, right, Reach(from, right, side, self));
        const auto speed = Speed(ps);
        if (speed > STEP_SPEED / 2.0f)
        {
          const float way[3]{ps.velocity[0] / speed, ps.velocity[1] / speed, ps.velocity[2] / speed};
          AddPlaces(out, count, from, way, Reach(from, way, side, self));
        }
        return count;
      };

      Point from[MAX_PLACES], to[MAX_PLACES + 1];
      const auto fromCount = places(from, eye, vps, viewerSide, viewer);
      auto toCount = places(to, head, eps, enemySide, enemy);
      to[toCount++] = feet;
      for (std::size_t f = 0; f < fromCount && !open; ++f)
      {
        for (std::size_t t = 0; t < toCount && !open; ++t)
        {
          open = Open(from[f], to[t], viewer, enemy);
        }
      }
    }

    if (open)
    {
      pair.visibleMs = NowMs;
      pair.blockedMs = 0;
      return;
    }

    pair.blockedMs = NowMs;
    std::memcpy(pair.viewerAt, vps.origin, sizeof(pair.viewerAt));
    std::memcpy(pair.enemyAt, eps.origin, sizeof(pair.enemyAt));
    pair.viewerRoom = viewerSide * 0.5f;
    pair.enemyRoom = enemySide * 0.5f;
  }

  // Once per server frame, before any snapshot: a slice of the pairs, as much as the time budget allows.
  // Enemies are every living player, bots included.
  void IW4x32AcCulling::Sweep()
  {
    int enemies[MAX_PLAYERS], viewers[MAX_PLAYERS];
    std::size_t enemyCount = 0, viewerCount = 0;
    for (auto i = 0; i < MAX_PLAYERS; ++i)
    {
      const auto viewer = IsViewer(i);
      if (!Living(i))
      {
        // Hide() is not asked for a dead viewer, and when he respawns this sweep runs before his first snapshot: an
        // old "hidden" would count as late there
        for (auto j = 0; viewer && j < MAX_PLAYERS; ++j)
        {
          Pairs[i][j].hidden = false;
        }
        continue;
      }

      enemies[enemyCount++] = i;
      const auto& ps = Player(i)->ps;
      if (ps.weapState[0].weaponState == Game::WEAPON_FIRING || ps.weapState[1].weaponState == Game::WEAPON_FIRING)
      {
        FiredMs[i] = NowMs;
      }

      if (viewer)
      {
        viewers[viewerCount++] = i;
      }
    }

    Stats.viewers += static_cast<long long>(viewerCount);
    const auto start = Clock::now();
    const auto total = viewerCount * enemyCount;
    // both limits hold for every pair: most can be settled without a test, and looking at them costs time as well
    const auto looks = std::min<std::size_t>(total, LOOKS_PER_FRAME);
    LeftMs = std::min(std::max(LeftMs, -MOST_DEBT_MS) + BUDGET_MS, BUDGET_MS);
    for (std::size_t n = 0; n < looks && MsSince(start) < LeftMs; ++n)
    {
      Cursor = (Cursor + 1) % total;
      const auto viewer = viewers[Cursor / enemyCount];
      const auto enemy = enemies[Cursor % enemyCount];
      ++Stats.looked;
      // whoever is sent by a rule needs no test, but when that only just began he can still have come too late
      if (viewer != enemy && (!AlwaysSent(viewer, enemy) || AuditOpen(Pairs[viewer][enemy])))
      {
        TestPair(viewer, enemy);
      }
    }

    // the load test: decide for the bots as often as for a real client, so the figures are those of a full server
    for (std::size_t v = 0; sv_acCullingLoad->current.enabled && v < viewerCount; ++v)
    {
      for (auto enemy = 0; enemy < MAX_PLAYERS; ++enemy)
      {
        if (Game::svs_clients[viewers[v]].bIsTestClient && viewers[v] != enemy && Player(enemy))
        {
          Hide(viewers[v], enemy);
        }
      }
    }
    LeftMs -= MsSince(start);
  }

  bool IW4x32AcCulling::Hide(const int viewer, const int enemy)
  {
    auto& pair = Pairs[viewer][enemy];
    if (!Living(enemy))
    {
      pair = {};
      return false;
    }

    const auto& vps = Player(viewer)->ps;
    const auto& eps = Player(enemy)->ps;
    const auto inView = pair.visibleMs && NowMs - pair.visibleMs <= STAY_MS;
    const auto why = AlwaysSent(viewer, enemy);
    const auto proof = ProofHolds(pair, vps, eps);
    const auto hide = !inView && !why && proof;

    if (pair.hidden && !hide)
    {
      pair.sentSince = NowMs;
      pair.jumped = DistanceSq(vps.origin, pair.viewerAt) > MOVED_FAR * MOVED_FAR
        || DistanceSq(eps.origin, pair.enemyAt) > MOVED_FAR * MOVED_FAR;
    }

    pair.hidden = hide;
    const auto team = Player(viewer)->sess.cs.team;
    if (team == Game::TEAM_FREE || team != Player(enemy)->sess.cs.team)
    {
      ++Stats.enemies;
      Stats.hidden += hide;
      ++Stats.why[why];
      Stats.noProof += !why && !inView && !proof;
    }

    return hide;
  }

  void IW4x32AcCulling::SendClientMessages_Hk()
  {
    ++ServerFrame;
    if (CullingOn())
    {
      NowMs = Game::Sys_Milliseconds();
      const auto start = Clock::now();
      Sweep();
      Stats.ms += MsSince(start);
      ++Stats.frames;
      Report(false);
    }

    SendClientMessages_Original();
  }

  void IW4x32AcCulling::EmitPacketEntities_Hk(int* context, const int client, const int oldClient, const int oldCount,
                                              const int oldFirst, const int oldTime, const int count, const int first,
                                              const int time, void* msg)
  {
    // client is whose eyes the frame is seen through: a spectator's or a killcam's is another player's number
    const auto viewer = context[0];
    if (viewer >= 0 && viewer < MAX_PLAYERS && first != ARCHIVED_FRAME)
    {
      auto& at = DecisionAt[viewer];
      // a frame gets one decision, also when it is written twice: the engine reuses its list while the time stands still
      if (!Decisions[viewer][at].serverFrame || Decisions[viewer][at].first != first)
      {
        at = (at + 1) % KEPT_FRAMES;
        auto& decision = Decisions[viewer][at];
        decision.first = first;
        decision.serverFrame = ServerFrame;
        decision.hidden.reset();

        if (client == viewer && CullingOn() && Living(viewer) && !Game::svs_clients[viewer].bIsTestClient)
        {
          const auto start = Clock::now();
          for (auto enemy = 0; enemy < MAX_PLAYERS; ++enemy)
          {
            if (enemy != viewer && Player(enemy))
            {
              decision.hidden[enemy] = Hide(viewer, enemy);
            }
          }
          const auto spent = MsSince(start);
          LeftMs -= spent;
          Stats.ms += spent;
        }
      }

      EmittingTo = viewer;
    }

    EmitPacketEntities_Original(context, client, oldClient, oldCount, oldFirst, oldTime, count, first, time, msg);
    EmittingTo = -1;
  }

  std::uint64_t IW4x32AcCulling::IsVisible_Hk(int* entity, const int client, const int count, const int first)
  {
    const auto visible = IsVisible_Original(entity, client, count, first);
    const auto number = entity[0];
    if (!(visible & 0xFF) || EmittingTo < 0 || first == ARCHIVED_FRAME || number < 0 || number >= MAX_PLAYERS)
    {
      return visible;
    }

    // the newest decision about that frame; a frame no decision is kept for was sent whole
    for (auto i = 0; i < KEPT_FRAMES; ++i)
    {
      const auto& decision = Decisions[EmittingTo][(DecisionAt[EmittingTo] + KEPT_FRAMES - i) % KEPT_FRAMES];
      if (decision.serverFrame && decision.first == first)
      {
        return decision.hidden[number] ? 0 : visible;
      }
    }

    return visible;
  }

  void IW4x32AcCulling::Report(const bool force)
  {
    if (!Stats.since)
    {
      Stats.since = NowMs;
    }

    if (!Stats.frames || (!force && NowMs - Stats.since < REPORT_MS))
    {
      return;
    }

    const auto* map = Game::sv_mapname && *Game::sv_mapname ? (*Game::sv_mapname)->current.string : "unknown";
    Logger::Print("IW4X32_AC;culling;hidden={}%;late={};ms={:.3f};tested={};plain={};enemies={};map={};viewers={:.1f};looked={:.1f};"
                  "noproof={};team={};camera={};radar={};shot={};near={};step={};sensor={};carries={}\n",
                  Stats.enemies ? Stats.hidden * 100 / Stats.enemies : 0, Stats.late,
                  Stats.ms / static_cast<double>(Stats.frames), Stats.tested, Stats.audited, Stats.enemies, map,
                  static_cast<double>(Stats.viewers) / static_cast<double>(Stats.frames),
                  static_cast<double>(Stats.looked) / static_cast<double>(Stats.frames), Stats.noProof,
                  Stats.why[WHY_TEAM], Stats.why[WHY_CAMERA], Stats.why[WHY_RADAR], Stats.why[WHY_SHOT],
                  Stats.why[WHY_NEAR], Stats.why[WHY_STEP], Stats.why[WHY_SENSOR], Stats.why[WHY_CARRIES]);
    Stats = {};
    Stats.since = NowMs;
  }
}
