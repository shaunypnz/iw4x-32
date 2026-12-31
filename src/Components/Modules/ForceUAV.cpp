#include "ForceUAV.hpp"

#include "Command.hpp"
#include "Dedicated.hpp"
#include "Events.hpp"
#include "Logger.hpp"

#include "Game/IW4x32X64Engine.hpp"

// IW4x-32: the grown compass array this file walks is the one the engine tables move. Tie the row
// count to the tables: if the region they grow is not exactly our player rows plus the stock corpse
// rows, this build must not compile, because PingAllVisibleEnemies would walk the wrong rows.
//
static_assert(IW4x32X64::REGIONS[IW4x32X64::REGION_COMPASS_ACTORS].size == Components::ForceUAV::ACTOR_ROWS * sizeof(Game::CompassActor),
              "the compass actor region the x64 tables grow is not ForceUAV's row count");

namespace Components
{
  Dvar::Var ForceUAV::GCompassShowEnemies;
  Dvar::Var ForceUAV::IW4x32CompassRows;

  bool ForceUAV::IsRecentlySeen(const int lastUpdate, const int now)
  {
    return lastUpdate > 0 && lastUpdate <= now && lastUpdate >= now - RECENTLY_SEEN_MS;
  }

  void ForceUAV::PingAllVisibleEnemies(const int localClientNum)
  {
    const auto* cgameGlob = Game::CL_GetLocalClientGlobals(localClientNum);
    const auto now = cgameGlob->time;
    const auto self = cgameGlob->predictedPlayerState.clientNum;

    auto* actors = &Game::s_compassActors[localClientNum * ACTOR_ROWS];

    // IW4x-32: the player rows of the moved array, not the stock 18 - the tables grew it to one row
    // per slot. A row nobody ever written keeps lastUpdate 0 and fails IsRecentlySeen.
    //
    for (std::size_t i = 0; i < PLAYER_ROWS; ++i)
    {
      if (static_cast<int>(i) == self)
      {
        continue;
      }

      auto& actor = actors[i];
      if ((actor.flags & Game::COMPASS_ACTOR_ENEMY) == 0 || !IsRecentlySeen(actor.lastUpdate, now))
      {
        continue;
      }

      Utils::Maths::VectorCopy(actor.lastPos, actor.lastEnemyPos);
      actor.beginRadarFadeTime = now;
    }
  }

  void ForceUAV::PingAllVisibleVehicles(const int localClientNum)
  {
    const auto now = Game::CL_GetLocalClientGlobals(localClientNum)->time;

    auto* vehicles = &Game::s_compassVehicles[localClientNum * Game::MAX_COMPASS_VEHICLES];

    for (std::size_t i = 0; i < Game::MAX_COMPASS_VEHICLES; ++i)
    {
      auto& vehicle = vehicles[i];
      if (vehicle.isFriendly || !IsRecentlySeen(vehicle.lastUpdate, now))
      {
        continue;
      }

      Utils::Maths::VectorCopy(vehicle.lastPos, vehicle.lastEnemyPos);
      vehicle.lastEnemyYaw = vehicle.lastYaw;
      vehicle.beginRadarFadeTime = now;
    }
  }

  void ForceUAV::CG_CompassDrawEnemies_Stub(const int localClientNum, const Game::CompassType compassType, const Game::rectDef_s* parentRect, const Game::rectDef_s* rect, float* color)
  {
    if (localClientNum == 0 && GCompassShowEnemies.get<bool>())
    {
      PingAllVisibleEnemies(localClientNum);
    }

    Game::CG_CompassDrawEnemies(localClientNum, compassType, parentRect, rect, color);
  }

  void ForceUAV::CG_CompassDrawVehicles_Stub(const int localClientNum, const Game::CompassType compassType, const Game::rectDef_s* parentRect, const Game::rectDef_s* rect, float* color)
  {
    if (localClientNum == 0 && GCompassShowEnemies.get<bool>())
    {
      PingAllVisibleVehicles(localClientNum);
    }

    Game::CG_CompassDrawVehicles(localClientNum, compassType, parentRect, rect, color);
  }

  // IW4x-32: the "compassstat" command. The compass is the part of the HUD whose state is on no
  // wire and in no menu, and the UAV-always-on path decides a row by one flag bit and one age, so
  // "why does my friend in slot 25 not show" had no answer short of a debugger - the stock array had
  // 18 player rows and ours has one per slot. This reads both arrays back the way the draw does and
  // prints the shape of the array, the age of every row, and which rows pass the test the stub
  // applies. It prints no position and no name: a fresh enemy row is one word, which is what the
  // game's own UAV sweep already tells the player, and it draws nothing and sends nothing.
  //
  void ForceUAV::PrintActors()
  {
    const auto* cgameGlob = Game::CL_GetLocalClientGlobals(0);
    const auto now = cgameGlob->time;
    const auto* actors = Game::s_compassActors;

    Logger::Print("compassstat: {} actor rows at {:#x} - {} player + {} corpse (the stock image: {} + {})\n",
                  ACTOR_ROWS,
                  reinterpret_cast<std::uintptr_t>(actors),
                  PLAYER_ROWS,
                  CORPSE_ROWS,
                  Game::STOCK_CLIENTS,
                  CORPSE_ROWS);

    const auto listRows(IW4x32CompassRows.get<bool>());
    std::size_t written = 0, enemies = 0, pinged = 0;

    for (std::size_t i = 0; i < ACTOR_ROWS; ++i)
    {
      const auto& actor = actors[i];

      if (actor.lastUpdate <= 0)
      {
        continue;
      }

      ++written;

      const auto enemy = (actor.flags & Game::COMPASS_ACTOR_ENEMY) != 0;
      const auto fresh = IsRecentlySeen(actor.lastUpdate, now);

      if (enemy)
      {
        ++enemies;
      }

      if (enemy && fresh && i < PLAYER_ROWS)
      {
        ++pinged;
      }

      if (listRows)
      {
        Logger::Print("compassstat: row {} {} flags {:#x} age {} {}\n",
                      i,
                      i < PLAYER_ROWS ? (enemy ? "player enemy" : "player friendly") : (enemy ? "corpse enemy" : "corpse friendly"),
                      actor.flags,
                      actor.lastUpdate > now ? 0 : now - actor.lastUpdate,
                      fresh ? "seen now" : "stale");
      }
    }

    Logger::Print("compassstat: {} of those rows hold anything, {} flagged enemy, {} would carry a live ping\n",
                  written, enemies, pinged);
  }

  void ForceUAV::PrintVehicles()
  {
    const auto* cgameGlob = Game::CL_GetLocalClientGlobals(0);
    const auto now = cgameGlob->time;
    const auto* vehicles = Game::s_compassVehicles;

    const auto listRows(IW4x32CompassRows.get<bool>());
    std::size_t written = 0, hostiles = 0, pinged = 0;

    // Not a per-client array and not one of the moved regions: 32 rows, whatever the slot count.
    //
    for (std::size_t i = 0; i < Game::MAX_COMPASS_VEHICLES; ++i)
    {
      const auto& vehicle = vehicles[i];

      if (vehicle.lastUpdate <= 0)
      {
        continue;
      }

      ++written;

      const auto fresh = IsRecentlySeen(vehicle.lastUpdate, now);

      if (!vehicle.isFriendly)
      {
        ++hostiles;
      }

      if (!vehicle.isFriendly && fresh)
      {
        ++pinged;
      }

      if (listRows)
      {
        Logger::Print("compassstat: vehicle {} {} age {} {}\n",
                      i,
                      vehicle.isFriendly ? "friendly" : "hostile",
                      vehicle.lastUpdate > now ? 0 : now - vehicle.lastUpdate,
                      fresh ? "seen now" : "stale");
      }
    }

    Logger::Print("compassstat: {} of the {} vehicle rows at {:#x} hold anything, {} hostile, {} would carry a live ping\n",
                  written,
                  Game::MAX_COMPASS_VEHICLES,
                  reinterpret_cast<std::uintptr_t>(vehicles),
                  hostiles,
                  pinged);
  }

  void ForceUAV::PrintCompass()
  {
    if (Dedicated::IsEnabled())
    {
      // The compass is a client array: a dedicated server has no cgame to fill it.
      //
      Logger::Print("compassstat: the compass is the client's, so a dedicated server has nothing to read\n");
      return;
    }

    PrintActors();
    PrintVehicles();
  }

  void ForceUAV::RegisterDvars()
  {
    // One switch for the per-row lines, and it is off: the totals come out either way, and none of
    // this reaches the server, the connect string or the userinfo. A cheat dvar like the feature
    // above it, because the rows it names are enemy rows.
    //
    IW4x32CompassRows = Dvar::Register<bool>("iw4x32_compass_rows", false, Game::DVAR_CHEAT,
                                             "compassstat also prints one line per compass row, with its age");
  }

  ForceUAV::ForceUAV()
  {
    GCompassShowEnemies = Dvar::Register<bool>("g_compassShowEnemies", false, Game::DVAR_CHEAT, "Whether enemies are visible on the compass at all times");

    // IW4x-32: the read-back above. The command is the opt-in and the dvar only widens what it
    // prints. A dvar made at load time hangs the x64 game on the CopyString allocator the engine has
    // not initialised yet, so it lands on OnDvarInit (the same note as in ModelStat).
    //
    Events::OnDvarInit(RegisterDvars);
    Command::Add("compassstat", PrintCompass);

    // Note that x64 inlines the owner draw thunks that call these into
    // CG_OwnerDraw(), so we hook the calls there instead. There are two of
    // each, presumably one for the compass and one for the full map.
    //
    Utils::Hook(0x1400DEBC5, CG_CompassDrawEnemies_Stub, HOOK_CALL).install()->quick();
    Utils::Hook(0x1400DF2D8, CG_CompassDrawEnemies_Stub, HOOK_CALL).install()->quick();

    Utils::Hook(0x1400DEC79, CG_CompassDrawVehicles_Stub, HOOK_CALL).install()->quick();
    Utils::Hook(0x1400DF356, CG_CompassDrawVehicles_Stub, HOOK_CALL).install()->quick();
  }
}
