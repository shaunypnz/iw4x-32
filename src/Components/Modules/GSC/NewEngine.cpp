#include "NewEngine.hpp"

// IW4x-32: the engine crate is still being built and is not in the public source, and what we ship must build from what
// we publish. So a build without the crate has no script_engine and no gsc_oldcheck: the game's own engine runs.
#if __has_include("../../../../iw4x32/rust/gsc/include/iw4x32_gsc.h")

// IW4x-32: the C edge of the Rust engine, four levels up to the repo root (the crate
// sources live under iw4x32/rust/gsc; NewEngine.cpp sits one directory below
// IW4x32NativeBots.cpp, whose include is one level shorter).
#include "../../../../iw4x32/rust/gsc/include/iw4x32_gsc.h"

#include <Components/Modules/Dedicated.hpp>
#include <Components/Modules/Scheduler.hpp>
#include <Components/Modules/Command.hpp>
#include <Components/Modules/Logger.hpp>

// IW4x-32: the generated pass-through stubs, their counter and the trampoline slots
// (NewEngineStubs.asm). The stub table's order is the detourable rows of NewEngineTables.hpp
// in order; the C++ side zips them at install and fills each slot with the trampoline
// Detour handed back.
extern "C"
{
  extern void* GSC_EntryStubs[];
  extern void* GSC_EntryTrampAddrs[];
  extern std::uint64_t GSC_OldEntered[];
}

namespace Components::GSC
{
  namespace
  {
    // The host builtin: every name the machine does not find in a loaded script comes here.
    // Stage 4 widens this to the game's builtin set; until then a name with no host answer
    // stops the thread the way the old engine stops a failed call, and the words go to the
    // console. The machine never calls this before a script is loaded, and stage 3 loads
    // none - so in this build it is the unknown-function answer, nothing more.
    //
    // IW4x-32: the log is bounded. A full match is 128 slots of scripts calling names this
    // engine does not answer yet, and one console line per call would grow the log without
    // bound - the same unbounded growth the engine's own lists now cap. The first 64 names
    // print in full (the early debug value), then every 1000th prints with its running
    // count, so a flood stays visible without ever becoming one.
    std::int32_t HostBuiltin(const char* name, std::size_t name_len,
      const iw4x32_gsc::Value*, std::uint32_t, iw4x32_gsc::Value*)
    {
      static std::uint64_t calls = 0;
      const auto n_call = ++calls;
      if (n_call > 64 && n_call % 1000 != 0)
      {
        return iw4x32_gsc::ERR_BUILTIN;
      }
      char text[128];
      const auto n = name_len < sizeof(text) - 1 ? name_len : sizeof(text) - 1;
      std::memcpy(text, name, n);
      text[n] = 0;
      if (n_call <= 64)
      {
        Logger::Print("IW4x-32: gsc: unknown builtin \"{}\" (the new engine does not answer it yet)\n", text);
      }
      else
      {
        Logger::Print("IW4x-32: gsc: unknown builtin \"{}\" (call {} - the log prints every 1000th past 64)\n",
          text, n_call);
      }
      return iw4x32_gsc::ERR_BUILTIN;
    }
  }

  Game::dvar_t* NewEngine::script_engine = nullptr;
  bool NewEngine::installed = false;
  std::uint64_t NewEngine::hooked = 0;
  std::uint64_t NewEngine::skipped = 0;

  NewEngine::NewEngine()
  {
    script_engine = Game::Dvar_RegisterInt("script_engine", 0, 0, 1, Game::DVAR_NONE,
      "IW4x-32: 1 hooks the script engine entries for the new (Rust) engine; 0 leaves the game alone");

    Command::Add("gsc_oldcheck", []()
    {
      // The count the test build lives by: with script_engine 1 every old runtime function
      // still entered shows here; the count stays 0 only once the new engine answers them.
      std::uint64_t total = 0;
      std::uint64_t entered = 0;
      for (std::uint64_t i = 0; i < NewEngineTables::ENTRY_COUNT; ++i)
      {
        total += GSC_OldEntered[i];
        if (GSC_OldEntered[i] != 0)
        {
          ++entered;
        }
      }
      Logger::Print("IW4x-32: gsc_oldcheck: installed {} skipped {} entries-entered {} total {}"
        " (the new engine answers an entry only when its count stops growing)\n",
        NewEngine::hooked, NewEngine::skipped, entered, total);
      for (std::uint64_t i = 0; i < NewEngineTables::ENTRY_COUNT; ++i)
      {
        if (GSC_OldEntered[i] == 0)
        {
          continue;
        }
        const auto& entry = NewEngineTables::ENTRIES[i];
        Logger::Print("  {} ({}): {}\n", entry.name ? entry.name : "entry",
          entry.address, GSC_OldEntered[i]);
      }
    });

    if (Dedicated::IsEnabled())
    {
      // The +set on the command line is applied by the engine after the components are
      // built (the bot_native precedent), so the choice is read when the game is ready,
      // not here. script_engine 0 installs nothing at all.
      Scheduler::OnGameInitialized(InstallIfEnabled, Scheduler::Pipeline::SERVER);
      Scheduler::Loop(PrintStats, Scheduler::Pipeline::SERVER, 10s);
    }
  }

  bool NewEngine::IsInstalled()
  {
    return installed;
  }

  const std::uint64_t* NewEngine::EnteredCounts()
  {
    return GSC_OldEntered;
  }

  void NewEngine::InstallIfEnabled()
  {
    if (installed)
    {
      return;
    }
    if (!script_engine || script_engine->current.integer != 1)
    {
      return; // script_engine 0: the game runs exactly as it ran before
    }

    if (iw4x32_gsc_abi() != iw4x32_gsc::ABI)
    {
      Logger::Print("IW4x-32: gsc: the linked engine is ABI {} but this build wants {} - not installing\n",
        iw4x32_gsc_abi(), iw4x32_gsc::ABI);
      return;
    }
    if (iw4x32_gsc_init() != iw4x32_gsc::OK)
    {
      char err[256];
      iw4x32_gsc_last_error(err, sizeof(err));
      Logger::Print("IW4x-32: gsc: the new engine would not start ({}) - not installing\n", err);
      return;
    }
    iw4x32_gsc_set_builtin(&HostBuiltin);

    // IW4x-32: the pass-through detours stay HELD BACK until their trampoline fault is fixed.
    // This build installed one detour per detourable entry (124 of 195) and a pass-through stub
    // calling its trampoline slot faulted deterministically - on the first hooked call of the
    // level load and, on the match probe, on the first bot spawn (exception C0000005, rip
    // outside the image; identical signature across independent runs on two dll builds -
    // t1798518466, t1798526430, and the match probe's saved server log). The first fault is
    // pinned exactly: the stub at dll+314CC called its trampoline slot (0-based slot 12 =
    // detour 12 = table row 18 = entry 0x14021CC30) and landed on 0x13F8B4340. The slot is zero
    // on disk and the install read-back proved it held a valid trampoline before the first call,
    // so the value is a post-install clobber of the slot region, written by something outside
    // the install path - the trampoline / relay-page bookkeeping of the 124 same-range detours,
    // which no static check reproduced. It is not null (the stub's NULL guard cannot catch it)
    // and it cannot be a trampoline this hooking system produces (relay pages are 64 KiB
    // aligned, a trampoline sits at base+used with used < 4096, so its low 16 bits are < 0x1000;
    // 0x4340 is not). The stub/slot zip, the table's position-independence, the copied prologues
    // and the fork's engine patch were each ruled out as the cause (QWEN_REPORT.md).
    //
    // Skipping only the offending entry is not safe either: the clobber provably reached slot 12
    // and nothing bounds it to one slot - only slot 12 faulted because its entry was called
    // FIRST. The new engine answers no entry at this stage anyway, so the detours only counted
    // entries the new engine has not taken over - and that counting is what crashed the match.
    // Leaving the old entry points untouched keeps script_engine 1 a whole, runnable match (the
    // held-back behaviour passed the live CHECK four times: 32-slot and 128-slot, map change and
    // reconnect included); the counting and the detours return with the clobber fixed, and the
    // slots will then live outside the clobbered region. The new engine still initialises and
    // still prints its stats line, and script_engine still gates it.
    Logger::Print("IW4x-32: gsc: script_engine 1 - detours held back (trampoline fault, see "
      "QWEN_REPORT.md): every old entry runs untouched, the new engine answers none of them yet\n");

    installed = true;
  }

  void NewEngine::PrintStats()
  {
    if (!installed || !script_engine || script_engine->current.integer != 1)
    {
      return; // script_engine 0 says nothing, every 10 s or otherwise
    }

    iw4x32_gsc::Stats stats{};
    if (iw4x32_gsc_stats(&stats) != iw4x32_gsc::OK)
    {
      return;
    }
    Logger::Print("IW4X32_GSC;engine=new;objects={};fields={};threads={};texts={}\n",
      stats.objects, stats.fields, stats.threads, stats.texts);

    // IW4x-32 stage 5: the script time per frame, so a run folder carries the p50/p99 the
    // engine comparison needs. frames is 0 until the machine has run a frame.
    iw4x32_gsc::FrameStats frame_stats{};
    if (iw4x32_gsc_frame_stats(&frame_stats) == iw4x32_gsc::OK)
    {
      Logger::Print(
        "IW4X32_GSC;engine=new;frames={};frame_p50={};frame_p99={};frame_max={};frame_total={};frame_insns={}\n",
        frame_stats.frames, frame_stats.p50_ns, frame_stats.p99_ns, frame_stats.max_ns,
        frame_stats.total_ns, frame_stats.insns);
    }

    // IW4x-32 p3: the old-runtime counters beside the stats line, every 10 s while script_engine 1
    // is active. The counters live in NewEngineStubs.asm and only the pass-through stubs raise
    // them - the legacy GSC dispatch path through the counting hooks. The stubs are held back
    // (trampoline fault, InstallIfEnabled above), so with script_engine 1 every count here stays 0;
    // a non-zero total means an old entry ran through a counting hook, and the lines after it name
    // the entries and their counts. The same numbers the gsc_oldcheck command reads, on a timer.
    std::uint64_t total = 0;
    std::uint64_t entered = 0;
    for (std::uint64_t i = 0; i < NewEngineTables::ENTRY_COUNT; ++i)
    {
      total += GSC_OldEntered[i];
      if (GSC_OldEntered[i] != 0)
      {
        ++entered;
      }
    }
    Logger::Print("IW4X32_GSC;oldruntime={}\n", total);
    if (entered != 0)
    {
      for (std::uint64_t i = 0; i < NewEngineTables::ENTRY_COUNT; ++i)
      {
        if (GSC_OldEntered[i] == 0)
        {
          continue;
        }
        const auto& entry = NewEngineTables::ENTRIES[i];
        Logger::Print("IW4X32_GSC;oldruntime-entry={};count={}\n",
          entry.name ? entry.name : "entry", GSC_OldEntered[i]);
      }
    }
  }
}
#else
namespace Components::GSC
{
  NewEngine::NewEngine() = default;
}
#endif
