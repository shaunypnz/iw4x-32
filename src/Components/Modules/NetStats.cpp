#include "NetStats.hpp"
#include "Command.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"

namespace Components
{
  namespace
  {
    // The corner the overlay stands in, in the game's 640x480 virtual
    // coordinates, which is what ScrPlace maps. The upper left is the corner the
    // engine's own debug text leaves free: cg_drawFPS, cg_drawSnapshot and the
    // viewpos line all run down the upper right (Game::CG_DrawUpperRightDebugInfo).
    //
    constexpr float OVERLAY_X = 8.0f;
    constexpr float OVERLAY_Y = 8.0f;

    // The room between two lines, as a multiple of the height the draw of the
    // line came back with - the corner debug lines step the same way.
    //
    constexpr float LINE_SPACING = 1.2f;

    // What CG_DrawDevString() wants for text standing at a corner and running
    // right and down from it: horizontal alignment in the low two bits of the
    // align, vertical in the next two.
    //
    constexpr float TEXT_SCALE = 1.0f;
    constexpr int TEXT_ALIGN_LEFT_TOP = 1 | 4;

    // The values all start after the widest label.
    //
    constexpr const char* WIDEST_LABEL = "Jitter:";

    // A stat with nothing to read yet - no connection, or no finished one second
    // sample. A zero there would read as a perfect connection.
    //
    constexpr const char* NO_READING = "--";

    constexpr float COLOR_LABEL[4] = {1.0f, 1.0f, 1.0f, 0.75f};
    constexpr float COLOR_VALUE[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    constexpr float COLOR_NONE[4] = {1.0f, 0.4f, 0.4f, 1.0f};
  }

  Dvar::Var NetStats::CLNetStats;
  NetStatsData NetStats::Data{};

  int NetStats::SampleStart = 0;
  int NetStats::SampleDropped = 0;
  int NetStats::SampleSequence = 0;
  int NetStats::SampleSnapshots = 0;
  int NetStats::SampleDrops = 0;

  int NetStats::LastSnapshotCount = 0;
  int NetStats::LastArrival = 0;
  int NetStats::Intervals[NetStats::SNAPSHOT_INTERVALS];
  int NetStats::IntervalCount = 0;
  int NetStats::IntervalIndex = 0;

  const NetStatsData& NetStats::Get()
  {
    return Data;
  }

  void NetStats::RegisterDvars()
  {
    // IW4x-32: one client-side switch for the whole module. It is read-only in what it
    // touches: no dvar here reaches the server, the connect string or the userinfo.
    //
    CLNetStats = Dvar::Register<int>("cl_netStats", 0, 0, 2, Game::DVAR_NONE,
                                     "Read the connection numbers of the local client (2 also prints them once a second)");
  }

  void NetStats::AddInterval(const int milliseconds)
  {
    Intervals[IntervalIndex] = milliseconds;
    IntervalIndex = (IntervalIndex + 1) % SNAPSHOT_INTERVALS;
    IntervalCount = std::min(IntervalCount + 1, SNAPSHOT_INTERVALS);
  }

  void NetStats::Frame()
  {
    if (CLNetStats.get<int>() == 0)
    {
      return;
    }

    const auto now (Game::Sys_Milliseconds());
    const auto* clc (Game::CL_GetLocalClientConnection(0));

    Data.connected = Game::CL_GetLocalClientConnectionState(0) == Game::CA_ACTIVE;
    Data.ping = Game::clients[0].snap.ping;
    Data.netchanDropped = clc->netchan.dropped;
    Data.netchanSequence = clc->netchan.incomingSequence;

    // What the cgame read out of the netchan since the frame before. The lagometer
    // keeps one sample per read: the ping the server sent with the snapshot, or -1
    // when there was none to read, which is the bar its net graph draws in red.
    //
    const auto snapshotCount (Game::lagometer.snapshotCount);
    auto arrived = snapshotCount - LastSnapshotCount;
    LastSnapshotCount = snapshotCount;

    // More than one ring of reads in a frame is a demo seek rather than a run of
    // snapshots, so count the last ring of them at most.
    //
    arrived = std::clamp(arrived, 0, Game::LAG_SAMPLES);

    int drops = 0;
    if (arrived > 0)
    {
      for (auto i = snapshotCount - arrived; i != snapshotCount; ++i)
      {
        if (Game::lagometer.snapshotSamples[i & (Game::LAG_SAMPLES - 1)] < 0)
        {
          ++drops;
        }
      }

      // One interval for the frame they came in, however many of them it was.
      //
      if (LastArrival != 0 && now > LastArrival && now - LastArrival < MAX_INTERVAL_MS)
      {
        AddInterval(now - LastArrival);
      }

      LastArrival = now;
      Data.lastSnapshotPing = Game::lagometer.snapshotSamples[(snapshotCount - 1) & (Game::LAG_SAMPLES - 1)];

      // The swing of the recent arrivals: how far each of them sits from their mean.
      //
      if (IntervalCount > 1)
      {
        int total = 0;
        for (auto i = 0; i < IntervalCount; ++i)
        {
          total += Intervals[i];
        }

        const auto mean = total / IntervalCount;

        int deviation = 0;
        for (auto i = 0; i < IntervalCount; ++i)
        {
          deviation += std::abs(Intervals[i] - mean);
        }

        Data.jitter = static_cast<float>(deviation) / static_cast<float>(IntervalCount);
      }
    }

    SampleSnapshots += arrived;
    SampleDrops += drops;

    if (SampleStart == 0)
    {
      SampleStart = now;
      SampleDropped = Data.netchanDropped;
      SampleSequence = Data.netchanSequence;
      return;
    }

    // A new connection counts from the start again: nothing of this sample can be compared with the one before.
    //
    if (Data.netchanSequence < SampleSequence || Data.netchanDropped < SampleDropped)
    {
      SampleStart = now;
      SampleDropped = Data.netchanDropped;
      SampleSequence = Data.netchanSequence;
      SampleSnapshots = 0;
      SampleDrops = 0;
      return;
    }

    if (now - SampleStart < SAMPLE_WINDOW_MS)
    {
      return;
    }

    const auto elapsed = static_cast<float>(now - SampleStart) / 1000.0f;
    Data.snapshotRate = static_cast<float>(SampleSnapshots) / elapsed;
    Data.snapshotDrops = static_cast<float>(SampleDrops) / elapsed;

    // The netchan counts a packet lost when the sequence number of the next one is
    // higher than its own successor, so the packets it accounted for are the ones
    // that arrived plus the ones it missed.
    //
    const auto dropped = static_cast<unsigned int>(Data.netchanDropped - SampleDropped);
    const auto received = static_cast<unsigned int>(Data.netchanSequence - SampleSequence);
    const auto accounted = dropped + received;
    Data.packetLoss = accounted > 0 ? 100.0f * static_cast<float>(dropped) / static_cast<float>(accounted) : 0.0f;

    if (CLNetStats.get<int>() > 1)
    {
      PrintStats();
    }

    SampleStart = now;
    SampleDropped = Data.netchanDropped;
    SampleSequence = Data.netchanSequence;
    SampleSnapshots = 0;
    SampleDrops = 0;
  }

  void NetStats::Draw(const int localClientNum)
  {
    // The numbers are the local client's own, so one corner of them is enough.
    //
    if (localClientNum != 0 || CLNetStats.get<int>() == 0)
    {
      return;
    }

    // The dev font is a zone asset and the placement belongs to the client, so
    // neither is there on the first frames. Nothing here reads the connection
    // either: what the client frame left in Data is what gets printed, and that
    // stands zeroed until the first one runs.
    //
    if (Game::cgMedia == nullptr || Game::cgMedia->smallDevFont == nullptr)
    {
      return;
    }

    const auto* scrPlace (Game::ScrPlace_GetActivePlacement(localClientNum));
    if (scrPlace == nullptr)
    {
      return;
    }

    auto* font (Game::cgMedia->smallDevFont);
    const auto valueX (OVERLAY_X + static_cast<float>(Game::R_TextWidth(WIDEST_LABEL, 0, font)));

    // Nothing means what it says until the client sits on a server and a whole
    // one second sample of snapshots has been read: before that the four numbers
    // a fresh connection leaves at zero read as a perfect one, so they print
    // blank and red instead.
    //
    const auto live (Data.connected && Data.snapshotRate > 0.0f);
    const auto* color (live ? COLOR_VALUE : COLOR_NONE);

    auto y (OVERLAY_Y);

    // One line: the label at the corner, the value after it, and one font
    // height's room under it.
    //
    const auto line ([&](const char* label, const std::string& text, const float* ink)
    {
      Game::CG_DrawDevString(scrPlace, OVERLAY_X, y, TEXT_SCALE, TEXT_SCALE, label, COLOR_LABEL, TEXT_ALIGN_LEFT_TOP, font);

      const auto height (Game::CG_DrawDevString(scrPlace, valueX, y, TEXT_SCALE, TEXT_SCALE,
                                                text.c_str(), ink, TEXT_ALIGN_LEFT_TOP, font));

      y += static_cast<float>(height) * LINE_SPACING;
    });

    // A stat reads what it stands for once there is a reading, and "--" before.
    //
    const auto value ([live](std::string reading, const char* suffix)
    {
      return live ? reading + suffix : std::string(NO_READING);
    });

    line("Ping:", value(std::format("{}", Data.ping), " ms"), color);
    line("Jitter:", value(std::format("{:.1f}", Data.jitter), " ms"), color);
    line("Loss:", value(std::format("{:.1f}", Data.packetLoss), " %"), color);
    line("Drops:", value(std::format("{:.1f}", Data.snapshotDrops), "/s"), color);
    line("Rate:", value(std::format("{:.1f}", Data.snapshotRate), "/s"), color);
  }

  void NetStats::PrintStats()
  {
    Logger::Print("netstats: ping {}ms jitter {:.1f}ms loss {:.1f}% drops {:.1f}/s rate {:.1f}/s "
                  "netchan(seq {} dropped {}) {}\n",
                  Data.ping,
                  Data.jitter,
                  Data.packetLoss,
                  Data.snapshotDrops,
                  Data.snapshotRate,
                  Data.netchanSequence,
                  Data.netchanDropped,
                  Data.connected ? "connected" : "not connected");
  }

  NetStats::NetStats()
  {
    // Dvar_RegisterNew copies the name with CopyString, whose allocator lock the engine
    // has not initialised yet at load time, so dvars can only be registered once the
    // engine's own dvar init ran (see the same note in SceneUpscale.cpp).
    //
    Events::OnDvarInit(RegisterDvars);

    // IW4x-32: the client frame of the existing client pipeline (CL_CheckForResend), so this
    // adds no patch site of its own, and the command that prints what the last frame read.
    //
    Scheduler::Loop(Frame, Scheduler::Pipeline::CLIENT);

    Command::Add("netStats", PrintStats);
  }
}
