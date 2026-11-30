#pragma once

namespace Components
{
  class ForceUAV : public Component
  {
  public:
    ForceUAV();

    static Dvar::Var GCompassShowEnemies;

  private:
    static constexpr auto RECENTLY_SEEN_MS = 500;
    // IW4x-32: entries a stock 18-slot engine keeps for players in its compass actor block (it holds 26; the
    // 8 behind the players are not clients). Read off the engine's own tail reference at 0x57F707.
    static constexpr std::size_t STOCK_COMPASS_CLIENTS = 18;

    static bool IsRecentlySeen(int lastUpdate, int now);

    static void PingAllVisibleEnemies(int localClientNum);
    static void PingAllVisibleVehicles(int localClientNum);

    static void CG_CompassDrawEnemies_Stub(int localClientNum, Game::CompassType compassType, const Game::rectDef_s* parentRect, const Game::rectDef_s* rect, float* color);
    static void CG_CompassDrawVehicles_Stub(int localClientNum, Game::CompassType compassType, const Game::rectDef_s* parentRect, const Game::rectDef_s* rect, float* color);
  };
}
