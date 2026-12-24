#include "PerfGovernor.hpp"
#include "PerfGovernorCore.hpp"
#include "Command.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Scheduler.hpp"

#include <chrono>

// IW4x-32: the server performance governor.
//
// A big lobby spends the server's frame budget on the work that scales with the player count, and
// the one stream the engine lets us shed is the snapshot stream: SV_SendClientMessages() builds a
// snapshot per client per frame and paces it only by that client's rate. When the frame goes over
// budget this is the first thing to give - and the engine already has a load-shedding path for it, a
// stock one, so we drive that instead of inventing our own:
//
//   sv_hugeSnapshotSize  - a snapshot built over this many bytes marks its
//                          netchan 'huge' (r5423 x64: the compare at
//                          0x14023D455, the flag stored at netchan + 0x14),
//   sv_hugeSnapshotDelay - and SV_SendClientMessages() then pushes that
//                          client's next snapshot time back by this many msec
//                          on top of the time it just worked out from the
//                          client's rate (r5423 x64: 0x1402401E3).
//
// Both are plain int dvars registered with flags 0 at 0x140238DAE and 0x140238DDF (defaults 4000
// bytes and 200 msec), so writing them is exactly what a server owner typing '/sv_hugeSnapshotSize
// 2000' does: no protocol, no connect string, no systeminfo, no userinfo, nothing a client, a stock
// upstream server or another build of ours can tell apart. That is what keeps this inside the
// native-server compatibility rule (owner, 2026-11-29). iw4x32/tools/check_governor.py re-proves
// every address above against the pinned x64 image, so a rebase that moves one fails here.
//
// The step itself - when to take one, when to give one back, what each one is worth - is in
// PerfGovernorCore.hpp, which holds nothing of the engine and is replayed against frame streams by
// iw4x32/tools/governor_core_selftest.cpp. What is here is only the wiring: read the frame clock on
// the server pipeline, hand the step to the two dvars, and hand the owner's own values back the
// moment we have no business sitting on them.
//
// What it does not do yet: the same for the script side. The bots on this engine think in GSC, so
// scaling bot think rate means the bot scripts waiting longer between decisions, and the
// script-variable pool's fill level - the other thing worth governing here - has no counter in the
// x64 image: the dump string the r5154 census tools parse is not in it. The step is published as a
// dvar so a script can read it; the threads themselves are the bot tree's half of this.

namespace Components
{
  namespace
  {
    namespace Policy = PerfGovernorPolicy;

    Dvar::Var Governor;
    Dvar::Var Budget;
    Dvar::Var MaxStep;
    Dvar::Var SnapFloor;
    Dvar::Var SnapDelayMax;
    Dvar::Var StepOut;
    Dvar::Var Log;

    const Game::dvar_t* SnapshotSize = nullptr; // sv_hugeSnapshotSize
    const Game::dvar_t* SnapshotDelay = nullptr; // sv_hugeSnapshotDelay

    // The server's own values: whatever the two dvars hold while the governor is at step 0. Re-read
    // every frame it is not intervening, so an owner who tunes them by hand is followed, and put
    // back untouched on the way out.
    //
    int SnapshotSizeOwner = Policy::SNAP_SIZE_DEFAULT;
    int SnapshotDelayOwner = 0;
    bool SnapshotOwned = false;

    Policy::State FrameState;
    std::chrono::steady_clock::time_point LastFrame{};

    void WriteSnapshotPacing(const int step)
    {
      if (!SnapshotOwned)
      {
        return; // the two dvars were never found: there is nothing to drive
      }

      Game::Dvar_SetInt(SnapshotSize, Policy::TargetSize(SnapshotSizeOwner, SnapFloor.get<int>(), step));
      Game::Dvar_SetInt(SnapshotDelay, Policy::TargetDelay(SnapshotDelayOwner, SnapDelayMax.get<int>(), step));
    }

    void Release(const char* reason)
    {
      if (FrameState.Step != 0 && SnapshotOwned)
      {
        WriteSnapshotPacing(0);

        if (Log.get<bool>())
        {
          Game::Com_PrintWarning(Game::CON_CHANNEL_SYSTEM,
            "iw4x32_governor: %s - snapshot pacing back to %i / %i\n",
            reason, SnapshotSizeOwner, SnapshotDelayOwner);
        }
      }

      FrameState.Reset();
      LastFrame = std::chrono::steady_clock::time_point{};
    }

    void Tick()
    {
      if (!Governor.get<bool>() || !Dedicated::IsRunning())
      {
        // Off, or no server running: hand the dvars back rather than sit on them. Note that this is
        // the only cost of the component when off.
        //
        Release(Governor.get<bool>() ? "server stopped" : "governor off");
        return;
      }

      if (!SnapshotSize)
      {
        SnapshotSize = Game::Dvar_FindVar("sv_hugeSnapshotSize");
      }

      if (!SnapshotDelay)
      {
        SnapshotDelay = Game::Dvar_FindVar("sv_hugeSnapshotDelay");
      }

      const auto now = std::chrono::steady_clock::now();
      const bool first = LastFrame.time_since_epoch().count() == 0;
      const auto frameMs = first ? Policy::IGNORE_FRAME_MS
                                 : std::chrono::duration_cast<std::chrono::milliseconds>(now - LastFrame).count();
      LastFrame = now;

      if (SnapshotSize && SnapshotDelay)
      {
        SnapshotOwned = true;
      }

      if (!SnapshotOwned)
      {
        return; // measure nothing yet either: no frame is a first frame of a session
      }

      if (FrameState.Step == 0)
      {
        SnapshotSizeOwner = SnapshotSize->current.integer;
        SnapshotDelayOwner = SnapshotDelay->current.integer;
      }

      const Policy::Settings settings{Budget.get<int>(), MaxStep.get<int>()};
      const bool stepped = Policy::OnFrame(FrameState, settings, frameMs);

      if (!stepped)
      {
        return;
      }

      const auto logged = Log.get<bool>();
      StepOut.set(FrameState.Step);
      WriteSnapshotPacing(FrameState.Step);

      if (logged)
      {
        Game::Com_PrintWarning(Game::CON_CHANNEL_SYSTEM,
          "iw4x32_governor: step %i of %i - %.1f ms over a %i ms budget, sv_hugeSnapshotSize %i, sv_hugeSnapshotDelay %i\n",
          FrameState.Step, settings.MaxStep, FrameState.FrameEwma, settings.BudgetMs,
          Policy::TargetSize(SnapshotSizeOwner, SnapFloor.get<int>(), FrameState.Step),
          Policy::TargetDelay(SnapshotDelayOwner, SnapDelayMax.get<int>(), FrameState.Step));
      }
    }

    void Report()
    {
      Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "governor: %s, step %i of %i, budget %i ms\n",
        Governor.get<bool>() ? "on" : "off", FrameState.Step, MaxStep.get<int>(), Budget.get<int>());
      Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "governor: %llu frames, %.1f ms smoothed, %i ms worst since the last step\n",
        FrameState.Frames, FrameState.FrameEwma, FrameState.FramePeak);

      if (!SnapshotSize || !SnapshotDelay)
      {
        Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "governor: no sv_hugeSnapshotSize / sv_hugeSnapshotDelay to drive\n");
        return;
      }

      Game::Com_Printf(Game::CON_CHANNEL_SYSTEM,
        "governor: sv_hugeSnapshotSize %i (yours %i, step %i asks %i), sv_hugeSnapshotDelay %i (yours %i, step %i asks %i)\n",
        SnapshotSize->current.integer, SnapshotSizeOwner, FrameState.Step,
        Policy::TargetSize(SnapshotSizeOwner, SnapFloor.get<int>(), FrameState.Step),
        SnapshotDelay->current.integer, SnapshotDelayOwner, FrameState.Step,
        Policy::TargetDelay(SnapshotDelayOwner, SnapDelayMax.get<int>(), FrameState.Step));
    }

    void RegisterDvars()
    {
      // Off by default: a server that never asks for this keeps the stock snapshot pacing and pays
      // nothing for the component but one clock read per server frame. Note that this is on dvar
      // init and not in the component's constructor, for the same reason the upscaler's dvars are
      // (2026-12-03: Dvar_RegisterNew's CopyString allocator is not up at DLL load on x64, and the
      // game waits on that lock forever).
      //
      Governor = Dvar::Register<bool>("iw4x32_governor", false, Game::DVAR_NONE,
        "Slow the server's snapshot stream down when its frame time goes over budget, and back up when it recovers");
      Budget = Dvar::Register<int>("iw4x32_governor_budget", 30, 5, 200, Game::DVAR_NONE,
        "The server frame time in ms the governor tries to stay under");
      MaxStep = Dvar::Register<int>("iw4x32_governor_maxStep", 3, 0, 5, Game::DVAR_NONE,
        "How far the governor may slow the snapshot stream (0 leaves the server's own settings alone)");
      SnapFloor = Dvar::Register<int>("iw4x32_governor_snapFloor", 1500, 256, 16384, Game::DVAR_NONE,
        "The smallest sv_hugeSnapshotSize the governor may ask for");
      SnapDelayMax = Dvar::Register<int>("iw4x32_governor_snapDelayMax", 600, 0, 5000, Game::DVAR_NONE,
        "The largest sv_hugeSnapshotDelay the governor may ask for");
      Log = Dvar::Register<bool>("iw4x32_governor_log", false, Game::DVAR_NONE,
        "Print a console line every time the governor changes step");

      // Which of the stock dvars the governor is currently asking for, and how far it is willing to
      // go: the two numbers a server owner looks at first when the lobby is big.
      //
      StepOut = Dvar::Register<int>("iw4x32_governor_step", 0, 0, 5, Game::DVAR_NONE,
        "The step the governor is holding right now (0 = the server's own snapshot pacing)");

      Command::Add("iw4x32_governor_report", []
      {
        Report();
      });
    }
  }

  PerfGovernor::PerfGovernor()
  {
    Events::OnDvarInit(RegisterDvars);

    Scheduler::Loop(Tick, Scheduler::Pipeline::SERVER);
    Scheduler::OnGameShutdown([]
    {
      Release("game shutdown");
    });
  }
}
