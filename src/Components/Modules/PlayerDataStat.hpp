#pragma once

#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: our own player data, read back. Upstream's PR-441 (merged) lets the setPlayerData
  // menu script write while connected, which turns a silent no-op into a silent write: after it
  // the buffer changes and the game marks it changed-since-saved, and nothing in the client says
  // so. A mod author with an in-game calling-card picker and a player reporting "my card reset"
  // both have to answer the same three questions with a debugger: do we even have stats (the
  // write still needs them - the game hands out the buffer only when we do), was the buffer
  // rewritten since, and what does the field the menu set actually hold now.
  //
  // This is the read-back. playerdatastat prints the state of that pipeline - stats or not, the
  // connection state next to the rule the menu script's gate used, whether the buffer is marked
  // changed, and the profile file it all lands in with its size and its age. With
  // iw4x32_playerdata_fields on it also walks mp/playerdata.def and prints one line per top-level
  // field, by name, with the value the buffer holds, so a menu pick is a printed fact.
  //
  // Read-only and local: it reads our own controller's stats block, the schema the game already
  // loaded, and the filesystem. Nothing here sends a byte, changes a string the server sees, or
  // touches another player's data, so it reads the same on a native server as on ours.
  //
  class PlayerDataStat : public Component
  {
  public:
    PlayerDataStat();

  private:
    static void RegisterDvars();

    static void Print();

    // The field dump. Long form, so it is what the dvar switches on: a walk of the schema is a
    // few hundred lines of console at most, and nobody wants it by default.
    //
    static void PrintFields(const std::uint8_t* data);

    static Dvar::Var IW4x32PlayerDataFields;
  };
}
