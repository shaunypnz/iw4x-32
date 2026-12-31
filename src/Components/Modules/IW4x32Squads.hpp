#pragma once

namespace Components
{
  // IW4x-32: squads for big lobbies. With sv_squads on and the server running more than 18 slots, the
  // players split into squads of four - party members stay together, the rest are filled in. Squad
  // members get their own colour on the compass, over the head and on the scoreboard, and may spawn
  // beside a squad member who is alive, not hurt in the last 5 s and not near an enemy. With 18 slots
  // or fewer, or with sv_squads off, none of it happens and a stock client sees a stock server.
  // What is built here: the server-side tables and switches, and the client's report line. The
  // colours (cg_squadMarks) and the squad-beside spawn are not drawn yet - cg_squadMarks is
  // registered and saved but drives nothing.
  class IW4x32Squads : public Component
  {
  public:
    IW4x32Squads();

    // The squad a client is in (0-based), or -1 when it is not in one. Server side.
    static int SquadOf(int clientNum);
    // How many squads the server has formed right now. Server side.
    static int SquadCount();
    // True when squads are on for this server right now (sv_squads and more than 18 slots).
    static bool Active();
  };
}
