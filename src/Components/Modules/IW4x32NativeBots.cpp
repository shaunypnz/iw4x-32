#include "IW4x32NativeBots.hpp"

#include "../../../iw4x32/rust/bots/include/iw4x32_bots.h"

// From Quake-III (as in Bots.cpp)
#define IW4X32_ANGLE2SHORT(x) ((int)((x) * (USHRT_MAX + 1) / 360.0f) & USHRT_MAX)

namespace Components
{
  const Game::dvar_t* IW4x32NativeBots::bot_native;

  namespace
  {
    constexpr auto CONTENTS_SOLID = 1;

    int lastFrameTime = -1;
    unsigned frameNumber = 0;
    std::string loadedMap;
    int loadedWaypoints = 0;

    // the sight trace the brain asks for: nothing solid between the two points (players do not block it)
    int SightTrace(const float* start, const float* end, int passClient)
    {
      Game::trace_t trace{};
      Game::G_TraceCapsule(&trace, start, end, Game::bounds_origin, passClient, CONTENTS_SOLID);
      return trace.fraction >= 1.0f && !trace.allsolid ? 1 : 0;
    }

    // Checks if a given client structure represents an active, playing, and healthy entity.
    bool IsPlayingClient(const Game::client_s* cl)
    {
      return cl->header.state == Game::CS_ACTIVE && cl->gentity && cl->gentity->client
          && cl->gentity->client->sess.sessionState == Game::SESS_STATE_PLAYING && cl->gentity->health > 0;
    }

    // Calculates and sets the eye position by using the view height and the origin coordinates.
    void Eye(const Game::gclient_s* gc, float out[3])
    {
      const auto h = gc->ps.viewHeightCurrent > 1.0f ? gc->ps.viewHeightCurrent : 60.0f;
      out[0] = gc->ps.origin[0];
      out[1] = gc->ps.origin[1];
      out[2] = gc->ps.origin[2] + h;
    }

    // Determines and sets the current weapon's ammunition count in the clip and the reserve stock.
    void Ammo(const Game::gclient_s* gc, std::int32_t& clip, std::int32_t& stock)
    {
      clip = 1;   // no weapon or no def: never ask for a reload
      stock = 0;
      const auto& common = gc->ps.weapCommon;
      if (!common.weapon) return;
      const auto* def = Game::BG_GetWeaponDef(common.weapon);
      if (!def) return;
      for (const auto& c : common.ammoInClip)
        if (c.clipIndex == def->iClipIndex) { clip = c.ammoCount[0]; break; }
      for (const auto& a : common.ammoNotInClip)
        if (a.ammoType == def->iAmmoIndex) { stock = a.ammoCount; break; }
    }
  }

  // Attempts to load map waypoints from the game's file system, falling back to embedded CSV data if the file
  // system path fails.
  void IW4x32NativeBots::LoadMap(const std::string& map)
  {
    // the same file Bot Warfare's GSC reads (readWpsFromFile -> GSC IO: <fs_game or userraw>/scriptdata/...);
    // a bare server stages no scriptdata (t1797679518: 0 waypoints, bots stood still), so fall back to the
    // CSVs the crate packs into the DLL
    const std::filesystem::path fsGame = (*Game::fs_gameDirVar)->current.string;
    const auto rel = std::filesystem::path(Game::SCRIPTDATA_DIR) / "waypoints" / (map + "_wp.csv");
    const auto path = (fsGame.empty() ? std::filesystem::path("userraw") : fsGame) / rel;
    auto n = iw4x32_bots_load_map(path.string().data());
    const char* via = "file";
    if (n <= 0)
    {
      n = iw4x32_bots_load_map_embedded(map.data());
      via = "embedded";
    }
    loadedMap = map;
    loadedWaypoints = n;
    Logger::Print("IW4x-32: bot_native: {} waypoints for {} ({})\n", n, map, via);
  }

  // Updates bot logic by checking for time changes, loading the map if necessary, counting active test clients, and
  // logging bot statistics periodically.
  void IW4x32NativeBots::NewFrame()
  {
    if (*Game::svs_time == lastFrameTime) return;
    lastFrameTime = *Game::svs_time;

    const std::string map = (*Game::sv_mapname)->current.string;
    if (map != loadedMap) LoadMap(map);

    unsigned bots = 0;
    const auto maxClients = (*Game::sv_maxclients)->current.integer;
    for (auto i = 0; i < maxClients; ++i)
      if (Game::svs_clients[i].bIsTestClient && Game::svs_clients[i].header.state == Game::CS_ACTIVE) ++bots;
    iw4x32_bots_frame(frameNumber++, bots);

    // one line every ~10 s while bots play: the live log is the evidence that the brain actually thinks
    if (bots > 0 && frameNumber % 500 == 0)
    {
      unsigned long long s[7]{};   // IW4x-32: + the scheduler's K and the measured us per heavy think
      if (iw4x32_bots_stats(s, 7) == 7)
        Logger::Print("IW4x-32: bot_native: frame {} {} bots: thinks {} heavy {} routes {} failed {} traces {} "
                      "K {} us/think {}\n",
                      frameNumber, bots, s[0], s[1], s[2], s[3], s[4], s[5], s[6]);
    }
  }

  // Processes bot logic by gathering client state, identifying nearby enemies, and issuing movement commands.
  bool IW4x32NativeBots::Think(Game::client_s* cl)
  {
    if (!bot_native || !bot_native->current.enabled) return false;
    if (!cl->bIsTestClient || !IsPlayingClient(cl)) return false;   // dead/spectating: stock + GSC respawn

    NewFrame();

    auto* ent = cl->gentity;
    auto* gc = ent->client;
    const auto clientNum = static_cast<int>(cl - Game::svs_clients);

    iw4x32_bots::BotView view{};
    view.client = clientNum;
    view.team = gc->sess.cs.team;
    view.health = ent->health;
    view.server_time = *Game::svs_time;
    std::memcpy(view.origin, gc->ps.origin, sizeof(view.origin));
    Eye(gc, view.eye);
    std::memcpy(view.view_angles, gc->ps.viewangles, sizeof(view.view_angles));
    Ammo(gc, view.clip, view.stock);

    // enemies: playing, alive, other team (anyone in a free-for-all); the nearest MAX_ENEMIES
    struct Cand { float d; int i; };
    static std::vector<Cand> cands;   // game thread only; sized for the live slot count (32..128+), reused
    const auto maxClients = (*Game::sv_maxclients)->current.integer;
    cands.resize(static_cast<std::size_t>(std::max(maxClients, 1)));
    std::size_t n = 0;
    for (auto i = 0; i < maxClients && n < cands.size(); ++i)
    {
      if (i == clientNum) continue;
      const auto* other = &Game::svs_clients[i];
      if (!IsPlayingClient(other)) continue;
      const auto team = other->gentity->client->sess.cs.team;
      if (team == Game::TEAM_SPECTATOR) continue;
      if (view.team != Game::TEAM_FREE && team == view.team) continue;
      const auto* o = other->gentity->client->ps.origin;
      const float dx = o[0] - view.origin[0], dy = o[1] - view.origin[1], dz = o[2] - view.origin[2];
      cands[n++] = {dx * dx + dy * dy + dz * dz, i};
    }
    const auto keep = std::min<std::size_t>(n, iw4x32_bots::MAX_ENEMIES);
    std::partial_sort(cands.begin(), cands.begin() + keep, cands.begin() + n,
                      [](const Cand& a, const Cand& b) { return a.d < b.d; });
    for (std::size_t k = 0; k < keep; ++k)
    {
      auto& e = view.enemies[k];
      e.client = cands[k].i;
      Eye(Game::svs_clients[cands[k].i].gentity->client, e.head);
    }
    view.enemy_count = static_cast<std::int32_t>(keep);

    iw4x32_bots::BotCmd cmd{};
    if (!iw4x32_bots_think(&view, &cmd)) return false;   // a Rust panic: stock behaviour this frame

    Game::usercmd_s userCmd;
    ZeroMemory(&userCmd, sizeof(Game::usercmd_s));
    userCmd.serverTime = *Game::svs_time;
    userCmd.buttons = static_cast<int>(cmd.buttons);
    userCmd.forwardmove = cmd.forward;
    userCmd.rightmove = cmd.right;
    userCmd.weapon = static_cast<decltype(userCmd.weapon)>(gc->ps.weapCommon.weapon);
    for (auto i = 0; i < 3; ++i)
      userCmd.angles[i] = IW4X32_ANGLE2SHORT(cmd.angles[i] - gc->ps.delta_angles[i]);

    Game::SV_ClientThink(cl, &userCmd);
    return true;
  }

  // Registers a console variable and sets a trace function for native bot functionality.
  IW4x32NativeBots::IW4x32NativeBots()
  {
    bot_native = Game::Dvar_RegisterBool("bot_native", false, Game::DVAR_NONE,
                                         "IW4x-32: test clients use the native (Rust) bot brain instead of the GSC one");
    iw4x32_bots_set_trace(&SightTrace);

    Command::Add("bot_native_stats", []()
    {
      unsigned long long s[7]{};   // IW4x-32: + the scheduler's K and the measured us per heavy think
      if (iw4x32_bots_stats(s, 7) == 7)
        Logger::Print("IW4x-32: bot_native: thinks {} heavy {} routes {} failed {} traces {} K {} us/think {} "
                      "(map {})\n",
                      s[0], s[1], s[2], s[3], s[4], s[5], s[6], loadedMap);
    });
  }
}
