#pragma once

// IW4x-32 script engine rewrite (stage 3): script_engine 1 takes the game's script engine
// entries over, one at a time. Until an entry is taken over, its hook counts the entry and
// passes the call straight to the game's own function - so script_engine 1 with the new
// engine not yet running changes behaviour not at all, and the count is the proof: every
// count here stays 0 only once the new engine answers the entry itself.
//
// script_engine 0 (the default) installs nothing: the game runs exactly as it ran before.
//
// The entries, their detour lengths and the stubs come from iw4x32/tools/
// gen_newengine_tables.py (NewEngineTables.hpp, NewEngineStubs.asm) - generated, never
// hand-edited (AGENTS.md rule 1).

#include "NewEngineTables.hpp"

namespace Components::GSC
{
  class NewEngine : public Component
  {
  public:
    NewEngine();

    // True once the entries are hooked (script_engine 1 read at game init).
    static bool IsInstalled();

    // The count of every table entry, in NewEngineTables.hpp's order: how many times the
    // game still entered the old runtime function through the pass-through hook.
    static const std::uint64_t* EnteredCounts();

  private:
    static void InstallIfEnabled();
    static void PrintStats();

    static Game::dvar_t* script_engine;
    static bool installed;
    static std::uint64_t hooked;   // entries the hooks now cover
    static std::uint64_t skipped;  // entries left alone (src/ hooks them, or no clean detour)
  };
}