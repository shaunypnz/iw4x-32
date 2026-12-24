#pragma once

// IW4x-32: the cursor-clip reading of `mousestat`, with nothing of Windows in it.
//
// RawMouse confines the OS cursor to our window while the user is in-game (ClipCursor is
// process-global), and the PR-461 port releases only a clip that is still ours. The console
// diagnostic around it has to answer one question per frame and per command: who holds the
// cursor right now - us, nobody, or another application. Windows makes that a policy question,
// not a read: with no clip in force GetClipCursor reports the whole virtual screen, and when
// we play fullscreen OUR clip is exactly the whole virtual screen. So the rectangle we recorded
// has to be tested before the "no clip" rectangle, or the diagnostic names the most common
// clipped state "none". That ordering is the whole content of this header, small enough to be
// worth owning outright - it is replayed, with its bad cases, by:
//
//   g++ -std=c++20 -O0 -I src/Components/Modules
//       -o mousestat_selftest iw4x32/tools/mousestat_selftest.cpp && ./mousestat_selftest
//   ./mousestat_selftest --plant screenfirst   our rectangle tested last instead of first:
//                                              the fullscreen gate must fail (exit 1)

#include <cstdint>

namespace Components
{
  namespace MouseStatPolicy
  {
    enum class Clip
    {
      None, // no clip in force
      Ours, // the clip in force is the rectangle RawMouse::IN_ClipCursor recorded
      Other // someone else's clip - typically the application the user switched to
    };

    // The four LONGs of a Win32 RECT, by value, so the policy compiles off Windows.
    //
    struct Rect
    {
      std::int32_t left, top, right, bottom;
    };

    inline bool
    RectEqual (const Rect& a, const Rect& b)
    {
      return a.left == b.left && a.top == b.top && a.right == b.right &&
             a.bottom == b.bottom;
    }

    // clippedByUs: RawMouse::CursorClipped - we asked for a clip and recorded it.
    // gotClip / current: what GetClipCursor answered.
    // ours: the rectangle IN_ClipCursor recorded via GetClipCursor (Windows' own
    //       clamped answer, not the ask).
    // virtualScreen: SM_*VIRTUALSCREEN, what Windows reports when nothing is clipped.
    //
    inline Clip
    ClassifyClip (bool clippedByUs, bool gotClip, const Rect& current,
                  const Rect& ours, const Rect& virtualScreen)
    {
      if (!gotClip)
        return Clip::None;

      // Ours first: fullscreen clips to exactly the virtual screen, so testing
      // the virtual screen here would call our own clip "none".
      //
      if (clippedByUs && RectEqual (current, ours))
        return Clip::Ours;

      if (RectEqual (current, virtualScreen))
        return Clip::None;

      return Clip::Other;
    }
  }
}
