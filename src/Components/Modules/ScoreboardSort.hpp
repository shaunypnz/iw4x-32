#pragma once

namespace Components
{
  // The scoreboard's row order (IW4x-32). With cg_scoreboardCompact=1 the board's rows are sorted before they
  // are drawn: team first, score descending inside a team. 0 - the default - leaves the row list exactly as
  // the server sent it (best player first), so the 18-slot path and every stock client see the stock order.
  //
  // One hook into the pinned x64 image does the work (site named in ScoreboardSort.cpp): the scoreboard draw
  // function's entry (0x1400E4800). With the switch on, the row list is sorted in place before the draw runs;
  // with the switch off the stock path runs unchanged. The sort feeds the row loop the compact geometry
  // (ScoreboardCompact) made run to the bottom of the rect: every row the limiter lets through is drawn in
  // team-then-score order instead of the server's send order.
  //
  // The board already draws its rows in team bands (its own loop filters the list per team), so the team key
  // keeps the list grouped the way the bands read it; the score key is what reorders the rows inside a team.
  class ScoreboardSort : public Component
  {
  public:
    ScoreboardSort();
  };
}