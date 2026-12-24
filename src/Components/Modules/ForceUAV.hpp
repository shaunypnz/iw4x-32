#pragma once

namespace Components
{
  class ForceUAV : public Component
  {
  public:
    ForceUAV();

    static Dvar::Var GCompassShowEnemies;

    // IW4x-32: the shape of the compass actor array as this build leaves it. The stock image keeps
    // 18 player rows and then 8 corpse rows (Game::MAX_COMPASS_ACTORS); our x64 engine tables move
    // the array and grow its player rows to the slot count, so everything that walks it walks ours.
    //
    static constexpr std::size_t PLAYER_ROWS = Game::MAX_CLIENTS;
    static constexpr std::size_t CORPSE_ROWS = Game::MAX_COMPASS_ACTORS - Game::STOCK_CLIENTS;
    static constexpr std::size_t ACTOR_ROWS = PLAYER_ROWS + CORPSE_ROWS;

    // IW4x-32: the "compassstat" command reads the compass arrays back (see the note in ForceUAV.cpp).
    //
    static void PrintCompass();

  private:
    static constexpr auto RECENTLY_SEEN_MS = 500;

    static bool IsRecentlySeen(int lastUpdate, int now);

    static void PingAllVisibleEnemies(int localClientNum);
    static void PingAllVisibleVehicles(int localClientNum);

    static void CG_CompassDrawEnemies_Stub(int localClientNum, Game::CompassType compassType, const Game::rectDef_s* parentRect, const Game::rectDef_s* rect, float* color);
    static void CG_CompassDrawVehicles_Stub(int localClientNum, Game::CompassType compassType, const Game::rectDef_s* parentRect, const Game::rectDef_s* rect, float* color);

    static void RegisterDvars();
    static void PrintActors();
    static void PrintVehicles();

    static Dvar::Var IW4x32CompassRows;
  };
}
