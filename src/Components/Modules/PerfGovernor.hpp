#pragma once

namespace Components
{
  // IW4x-32: the server performance governor (see PerfGovernor.cpp). The dvars
  // it drives are private to it, so this header only carries the component.
  class PerfGovernor : public Component
  {
  public:
    PerfGovernor();
  };
}
