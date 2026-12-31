#pragma once

// IW4x-32: the server performance governor's decisions, with nothing of the engine in them.
//
// The governor holds one number, a step from 0 up to Settings::MaxStep, and the step is what turns
// into sv_hugeSnapshotSize / sv_hugeSnapshotDelay values (see PerfGovernor.cpp for the two dvars and
// the image evidence that they are the engine's own snapshot pacing). Everything that decides the
// step - the smoothed frame time, the two counters that keep it from flapping, the step table -
// lives here, so that it can be replayed against a frame stream anywhere:
//
//   g++ -std=c++20 -O0 -I src/Components/Modules
//       -o gov_selftest iw4x32/tools/governor_core_selftest.cpp && ./gov_selftest
//
// A step must only ever mean FEWER snapshots and the owner's values must be reachable again at step
// 0, in both directions, for every owner setting; iw4x32/tools/check_governor.py re-checks that the
// numbers below are the ones its own model replays.

#include <algorithm>

namespace Components
{
  namespace PerfGovernorPolicy
  {
    // One second's worth of frames at the default budget to climb a step, and ten seconds clearly
    // under budget to give one back: a governor that reacts to a single frame is a governor that
    // reacts to a single frame. Falling back needs a run clearly under budget rather than merely not
    // over it, or a server sitting exactly on the line oscillates.
    //
    constexpr int RISE_FRAMES = 20;
    constexpr int FALL_FRAMES = 200;
    constexpr int FALL_CLEAR_PCT = 80;

    // A frame longer than this is a level load, a pause or the box swapping - not a server that
    // needs help.
    //
    constexpr long long IGNORE_FRAME_MS = 60000;

    // What one step is worth: this many bytes off the owner's sv_hugeSnapshotSize, this many msec on
    // their sv_hugeSnapshotDelay.
    //
    constexpr int SIZE_PER_STEP = 900;
    constexpr int DELAY_PER_STEP = 100;

    // The stock default of sv_hugeSnapshotSize. A server that runs it at 0 has switched the
    // huge-snapshot path off, and 0 is not a number to take bytes off, so the steps are measured
    // from the default instead.
    //
    constexpr int SNAP_SIZE_DEFAULT = 4000;

    struct Settings
    {
      int BudgetMs; // the server frame time the governor tries to stay under
      int MaxStep; // how far it may go; 0 means "never intervene"
    };

    struct State
    {
      int Step = 0;
      double FrameEwma = 0.0; // ms, smoothed over about a second of frames
      int FramePeak = 0; // the worst frame since the last step
      int OverRun = 0; // frames in a row over budget
      int UnderRun = 0; // frames in a row clearly under it
      unsigned long long Frames = 0; // frames counted since the governor took an interest

      void Reset()
      {
        *this = State{};
      }
    };

    // The smoothing is a first-order low-pass with a time constant of about a second at 20 fps,
    // which is the rate the budget is written for.
    //
    inline bool OnFrame(State &state, const Settings settings, const long long frameMs)
    {
      if (frameMs > IGNORE_FRAME_MS)
      {
        return false; // not a frame to learn from
      }

      ++state.Frames;
      state.FrameEwma += (static_cast<double>(frameMs) - state.FrameEwma) * 0.05;
      state.FramePeak = std::max(state.FramePeak, static_cast<int>(frameMs));

      if (state.FrameEwma > settings.BudgetMs)
      {
        ++state.OverRun;
        state.UnderRun = 0;
      }
      else if (state.FrameEwma * 100.0 < static_cast<double>(settings.BudgetMs) * FALL_CLEAR_PCT)
      {
        ++state.UnderRun;
        state.OverRun = 0;
      }
      else
      {
        // In the band between the two: hold. Moving for nothing is what flapping looks like.
        //
        state.OverRun = 0;
        state.UnderRun = 0;
      }

      const auto before = state.Step;

      if (state.Step < settings.MaxStep && state.OverRun >= RISE_FRAMES)
      {
        ++state.Step;
        state.OverRun = 0;
        state.UnderRun = 0;
        state.FramePeak = 0;
      }
      else if (state.Step > 0 && state.UnderRun >= FALL_FRAMES)
      {
        --state.Step;
        state.OverRun = 0;
        state.UnderRun = 0;
        state.FramePeak = 0;
      }

      return state.Step != before;
    }

    inline int TargetSize(const int ownerSize, const int floorSize, const int step)
    {
      if (step <= 0)
      {
        return ownerSize;
      }

      const auto base = ownerSize ? ownerSize : SNAP_SIZE_DEFAULT;

      // Never above what the owner asked for, never below their floor unless their own floor is
      // already the lower one.
      //
      return std::max(base - step * SIZE_PER_STEP, std::min(floorSize, base));
    }

    inline int TargetDelay(const int ownerDelay, const int ceilingDelay, const int step)
    {
      if (step <= 0)
      {
        return ownerDelay;
      }

      return std::min(ownerDelay + step * DELAY_PER_STEP, std::max(ceilingDelay, ownerDelay));
    }
  }
}
