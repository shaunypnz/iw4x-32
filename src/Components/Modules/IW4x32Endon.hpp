#pragma once

namespace Components
{
  // The endon entries of the script engine, kept outside its pool of script objects (IW4x-32).
  //
  // The game makes one script object for every endon of every thread. The game's own scripts have about 250 per
  // player, and object numbers are 16 bits: 128 players do not fit. Here an endon is a record in memory of our own.
  // What a script sees stays the same, the order in which one notify ends and wakes threads included.
  //
  // -stock-endon on the command line leaves the game's own way in place.
  class IW4x32Endon : public Component
  {
  public:
    IW4x32Endon();

    // The running thread executes a waittill (called where the game copies its stack).
    static void WaitBegins();

    // The endon entries of one thread, and of all threads.
    static int Count(unsigned int thread);
    static int Live();
    static int Most();
    static bool Active();
  };
}
