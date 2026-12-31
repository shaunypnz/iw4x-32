#pragma once

namespace Components
{
  // IW4x-32: 32 players on the x64 game image. Moves the server's per-client arrays (svs.clients, g_clients,
  // the server bgs with its clientinfo[], level.sortedClients) to 32 rows and rewrites every instruction that
  // reaches them, then patches the slot count where the image hard-codes it - all from the generated
  // src/Game/IW4x32X64Engine.hpp, each site checked against its stock bytes first.
  //
  // The entity layout (body clones at 36 instead of 18) is the "wide" layout. A server switches to it when it
  // runs more than 18 slots and back to stock otherwise, so an 18-slot server stays what a stock client
  // expects.
  class IW4x32X64 : public Component
  {
  public:
    IW4x32X64();

    // The other components have installed their hooks by now: none of them may sit on one of our sites.
    static void VerifyAfterLoad();

    static bool IsWide();
    // IW4x-32: pick the layout - stock at 18 slots or fewer, the wide one above; `slots` (sv_maxclients)
    // picks the live profile, the smallest PROFILES row that covers it.
    static void SetLayout(bool wide, int slots);

    // IW4x-32: sharedUiInfo.playerClientNums is one of the moved regions, so once the tables are in the image
    // the game fills the region and the stock array behind Game::sharedUiInfo holds nothing. Anything in this
    // DLL that reads the UI's player list has to follow the region.
    static const int* UiPlayerClientNums();

    // IW4x-32: a component may move one of the table's operands to an array of its own after the tables went
    // in - Weapon does, for the alternate mode bits the game keeps inside cg_s, which only need room for its
    // own weapon count. Claim the site here and VerifyAfterLoad() checks that it reaches `to`; a site nobody
    // claimed still has to reach its region, so a rewrite nobody meant stays caught.
    static void RetargetedOperand(std::uint64_t va, std::uint64_t to);
  };
}
