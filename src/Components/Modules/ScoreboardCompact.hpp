#pragma once

namespace Components
{
  // The compact scoreboard look (IW4x-32). cg_scoreboardCompact=1 draws the board's rows at a short row height,
  // so a full 32-player board fits the stock rect instead of clipping at the stock ~14 rows; 0 - the default -
  // leaves every stock byte, the 18-slot path and the stock row geometry untouched.
  //
  // Two hooks into the pinned x64 image do the work (sites named in ScoreboardCompact.cpp):
  // - the row advance (0x1400E5221): with the switch on, a row steps by the compact pitch (item + the stock
  //   4.0 gap) instead of the stock item height + gap; with the switch off the stock instruction runs unchanged.
  // - the row limiter (0x1400E34D7, just after its entry, which the x64 engine tables rewrite): with the
  //   switch on, the bottom-of-rect fit test measures the compact row height, so the list runs to the rect's
  //   bottom instead of latching after the stock few rows.
  //
  // The row count needs nothing here: the x64 engine tables already widened the parse clamp (18 rows in the
  // stock client) to the full player count, so with the switch on the compact geometry is what lets a 32-row
  // board through. Sort order and paging are separate tasks.
  class ScoreboardCompact : public Component
  {
  public:
    ScoreboardCompact();
  };
}