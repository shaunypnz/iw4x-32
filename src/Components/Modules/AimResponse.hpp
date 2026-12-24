#pragma once

#include "Dvar.hpp"

namespace Components
{
  // IW4x-32: what the look stick actually does. Upstream's PR-453 put fourteen
  // stick response curves in front of players - seven shapes, each in two readings
  // - and the difference between them is an exponent nobody can see: the PR's own
  // comment calls writing a graph in one reading and running it in the other "a
  // trap", and the only way to compare `quadratic (iw4x)` with `cubic (ds4)` today
  // is to play ten minutes with each. The same PR makes the deadzone selectable
  // between our radial one and DS4Windows' per-axis one, whose diagonals fall
  // short by a percentage the PR states in a comment and nothing in the game shows.
  //
  // So: ask a running client. `aimresponse` prints the response the CURRENT
  // settings produce - the deadzone as configured and whether it was accepted, the
  // engine graph `aim_input_graph_index` selects with its knot count and ends, one
  // line per sampled deflection giving the magnitude the aim code sees after the
  // deadzone, the response applied there, and the magnitude that ends up driving
  // the turn rate, and the fraction of full output a 45-degree push reaches. It
  // computes those numbers with the code that produces them - aim::apply for the
  // deadzone, aim::gain for the curve, the same scaled-knot read view_driver does -
  // so it reports what the game will do, not what this file believes.
  //
  // `iw4x32_aimresponse_all` (off) widens it to all fourteen aim_curve values at
  // the same deadzone and graph, which is what you want before you change one.
  //
  // Read-only, and read from this process alone: it asks the controller's own
  // dvars and evaluates pure functions, writes nothing, and touches no packet,
  // connect string, userinfo or checked file, so a client that runs it talks to a
  // native server exactly as one that never heard of it.
  //
  class AimResponse : public Component
  {
  public:
    AimResponse();

  private:
    static void RegisterDvars();

    // The command. The current settings are the answer on their own; the dvar adds
    // the fourteen-way comparison table.
    //
    static void Print();

    static Dvar::Var IW4x32AimResponseAll;
  };
}
