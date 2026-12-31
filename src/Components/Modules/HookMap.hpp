#pragma once

#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: what this DLL put into the game's code. Upstream's PR-435 moved the
  // inline assembly out of the modules and into one MASM unit each, and our x64
  // build is built on those units: a hook is a stub in Foo.asm reached from an
  // address the C++ writes as a literal and nobody writes down. When a live test
  // faults the console names a game address and the chain ends at a stub with no
  // name, and "who patched 0x14012E97E" then had no answer short of a grep through
  // every module. This is the list the hooking layer keeps of the sites it rewrote -
  // hooks, detours and the blanks it leaves with Hook::Nop - printed: how many, which,
  // how wide, which image the stub that takes the site lives in, and the pairs of
  // sites that share bytes: the one thing in the report that is a bug on sight, and,
  // for the pairs on one address, which of the two the game actually runs.
  //
  // The hooking layer's list and nothing else: the x64 engine tables write their own
  // bytes into the image through a helper of their own (IW4x32X64.cpp Write - the
  // relocated operands and the slot-count patches) and Hook::Set writes data, so this
  // answers "whose stub took this code site", not "what ever touched this byte", and
  // it says so on its first line.
  //
  // Read-only, and read from this process alone: nothing here is asked of a server,
  // nothing about any other player is printed, and the protocol, the connect
  // string, the userinfo and the checked files are untouched, so a client that runs
  // it talks to a native server exactly as one that never heard of it.
  //
  class HookMap : public Component
  {
  public:
    HookMap();

  private:
    static void RegisterDvars();

    // The command. The summary answers "is this site mine, and how many sites did
    // we put in" on its own; the dvar adds the line per site.
    //
    static void Print();

    static Dvar::Var IW4x32HookMapAll;
  };
}
