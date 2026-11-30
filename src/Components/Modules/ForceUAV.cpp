#include "ForceUAV.hpp"
#include "IW4x32.hpp" // IW4x-32: the engine arrays this reads were moved by the patch

namespace Components
{
  Dvar::Var ForceUAV::GCompassShowEnemies;

  bool ForceUAV::IsRecentlySeen(const int lastUpdate, const int now)
  {
    return lastUpdate > 0 && lastUpdate <= now && lastUpdate >= now - RECENTLY_SEEN_MS;
  }

  void ForceUAV::PingAllVisibleEnemies(const int localClientNum)
  {
    const auto* cgameGlob = Game::CL_GetLocalClientGlobals(localClientNum);
    const auto now = cgameGlob->time;
    const auto self = cgameGlob->predictedPlayerState.clientNum;

    // IW4x-32: upstream walks one entry per client of its own 18-slot engine, straight out of the image at
    // 0x7D7FA8. Here the engine's actor block is both moved and grown: IW4x32 relocates array
    // "compass_actors" (the engine's own tail reference at 0x57F707 moves from entry 18 to entry 96, the new
    // block holds MAX_CLIENTS + the 8 entries it keeps behind them), so the stock Game::s_compassActors is a
    // dead 26-entry block once the exe carries the patch - and MAX_CLIENTS entries past it on a stock one.
    // Take the live block and its real entry count; localClientNum is 0 on every path here (the stubs check
    // it), so upstream's per-local-client stride was already a no-op.
    auto* actors = Game::s_compassActors;
    std::size_t count = STOCK_COMPASS_CLIENTS;
    const auto wide = IW4x32::GetArray("compass_actors");
    if (wide)
    {
      actors = static_cast<Game::CompassActor*>(wide);
      count = Game::MAX_CLIENTS;
    }

    for (std::size_t i = 0; i < count; ++i)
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

  ForceUAV::ForceUAV()
  {
    GCompassShowEnemies = Dvar::Register<bool>("g_compassShowEnemies", false, Game::DVAR_CHEAT, "Whether enemies are visible on the compass at all times");

    Utils::Hook(0x495FF1, CG_CompassDrawEnemies_Stub, HOOK_CALL).install()->quick();
    Utils::Hook(0x496511, CG_CompassDrawEnemies_Stub, HOOK_CALL).install()->quick();

    Utils::Hook(0x49607C, CG_CompassDrawVehicles_Stub, HOOK_CALL).install()->quick();
    Utils::Hook(0x49655A, CG_CompassDrawVehicles_Stub, HOOK_CALL).install()->quick();
  }
}
