#pragma once

namespace Components
{
  // IW4x-32: the connection numbers of the local client. Filled every client frame
  // while cl_netStats is non-zero, from the engine's own bookkeeping: the netchan of
  // the active connection and the snapshot samples the lagometer keeps.
  //
  // Draw() shows the same numbers as text in a corner, so nothing here is sent
  // anywhere - the read stays local and the screen is the only output.
  //
  struct NetStatsData
  {
    bool connected; // the local client is on a server (CA_ACTIVE)
    int ping; // ms, the round trip the server measured and sent with the snapshot
    float jitter; // ms, the swing of the recent snapshot arrival intervals
    float packetLoss; // %, the netchan's lost packets out of all the ones it accounted for
    float snapshotDrops; // snapshot reads the client missed per second
    float snapshotRate; // snapshots the client read per second
    int netchanDropped; // netchan_t::dropped as it stands
    int netchanSequence; // netchan_t::incomingSequence as it stands
    int lastSnapshotPing; // ping of the newest snapshot sample, -1 when that one never arrived
  };

  class NetStats : public Component
  {
  public:
    // Snapshot arrival intervals kept for the jitter, rounded down to a power of two.
    //
    static constexpr int SNAPSHOT_INTERVALS = 32;

    // The numbers are per second, so this is how long a sample runs.
    //
    static constexpr int SAMPLE_WINDOW_MS = 1000;

    // An arrival later than this is a stall (a load, a map change), not a network
    // interval, so it is not part of the jitter.
    //
    static constexpr int MAX_INTERVAL_MS = 500;

    NetStats();

    // What the last client frame read. Zeroed until cl_netStats runs for the first time.
    //
    static const NetStatsData& Get();

    // IW4x-32: the numbers of Get() as text down the upper left corner, one line
    // per stat, while cl_netStats is non-zero. Components::Debug's CG_Draw2D()
    // hook calls it - that is where this build draws the 2D text the engine
    // compiled out of x64.
    //
    static void Draw(int localClientNum);

  private:
    static void RegisterDvars();
    static void Frame();
    static void PrintStats();

    static void AddInterval(int milliseconds);

    static Dvar::Var CLNetStats;
    static NetStatsData Data;

    // The current one second sample: what the counters stood at when it started.
    //
    static int SampleStart;
    static int SampleDropped;
    static int SampleSequence;
    static int SampleSnapshots;
    static int SampleDrops;

    // Snapshot arrivals: what lagometer.snapshotCount stood at in the frame before,
    // the time the last one came in, and the intervals of the last
    // SNAPSHOT_INTERVALS of them, for the jitter.
    //
    static int LastSnapshotCount;
    static int LastArrival;
    static int Intervals[SNAPSHOT_INTERVALS];
    static int IntervalCount;
    static int IntervalIndex;
  };
}
