#pragma once

namespace Components
{
  // The scoreboard of more than 32 players (IW4x-32). The game sends it as one server command, which holds 1023
  // characters or about 40 players. A server with more than 32 slots sends it in parts, and the client hands the
  // parts to the game as one command. Up to 32 slots nothing changes.
  class IW4x32Scoreboard : public Component
  {
  public:
    IW4x32Scoreboard();
  };
}
