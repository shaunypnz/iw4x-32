#pragma once

#include "Command.hpp"
#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: dvarflags - the archive-flag audit. Upstream PR-464 found one dvar of the turn
  // speed family registered without DVAR_ARCHIVE: the game passed flags 0, so the speed key a
  // player picked was never written to config_mp.cfg and reset to its default on every launch.
  // That is one dvar out of the whole pool, and the game has no way to say which of the rest
  // are in the same case. This walks the pool and prints the flags of every dvar it finds, and
  // marks the ones the console can set that the config will forget.
  //
  // Read-only. It prints and changes nothing - no flag is set or cleared, nothing goes on the
  // wire - so it reads the same whether the server underneath it is ours or a native one, and
  // a stock client sees none of it (the command is ours, the flags are the game's).
  //
  class DvarFlags : public Component
  {
  public:
    DvarFlags();

  private:
    static void RegisterDvars();

    // The command. The pool walk is the long form and only that one part costs anything, so it
    // is what the dvar switches on; the single-dvar lookup and the summary are always there.
    //
    static void Print(const Command::Params* params);
    static void PrintOne(const Game::dvar_t* dvar);

    static Dvar::Var IW4x32DvarFlagsVerbose;
  };
}