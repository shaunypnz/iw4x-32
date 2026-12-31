#include "LowLatency.hpp"
#include "Command.hpp"
#include "D3D9Ex.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Logger.hpp"
#include "Renderer.hpp"

#include <array>
#include <atomic>

namespace Components
{
  namespace
  {
    // Presented frames the in-flight ring remembers, and the samples one report line
    // covers. The ring has to outlast the deepest wait it can be asked for, and the
    // window wants to be long enough for a p99 to mean something.
    //
    constexpr int QUERY_RING = 16;
    constexpr int FRAME_SLOTS = 4096;
    constexpr int MARK_SLOTS = 1024;

    // A query that has not completed this long is a driver that will not answer (or a
    // device that is gone): stop waiting and say so once.
    //
    constexpr int WAIT_LIMIT_MS = 100;

    // The pacer spins rather than sleeps over the last stretch of a frame, because a
    // Sleep() wakes up to a scheduler quantum late.
    //
    constexpr long long SPIN_NS = 2000000;

    // A frame longer than 5/2 the window's median is a hitch, not a frame rate.
    //
    constexpr int HITCH_NUMERATOR = 5;
    constexpr int HITCH_DENOMINATOR = 2;

    // The window one report line covers, in seconds.
    //
    constexpr int WINDOW_SECONDS = 5;

    // IDirect3DQuery9::GetData's "do not ask the GPU to wait for me" flag. The Direct3D 9
    // headers this project builds against carry no name for it (June 2010's D3DNOWAIT is
    // not among them) and its value is 0: S_FALSE while the GPU has not reached the query,
    // S_OK once it has.
    //
    constexpr DWORD QUERY_NO_WAIT = 0;

    // The three settings, registered once the engine's own dvar init has run.
    //
    Dvar::Var RMaxFramesInFlight;
    Dvar::Var RFpsLimit;
    Dvar::Var RLatencyLog;

    using Clock = std::chrono::high_resolution_clock;

    // One clock for both threads. The engine's Sys_Milliseconds() is a coarser one and is
    // not comparable with this one, so nothing here reaches for it.
    //
    long long Ns(const Clock::time_point point)
    {
      return std::chrono::duration_cast<std::chrono::nanoseconds>(point.time_since_epoch()).count();
    }

    struct State
    {
      // What the limit was set up for: a vid_restart hands us a new device, and a dvar
      // change needs the same pass over it.
      //
      IDirect3DDevice9* device = nullptr;
      int requested = 0;

      // How the frame limit is held. "d3d9ex" is the device's own answer (readback says
      // what it is holding), "query" is our ring standing in for the fences a Vulkan
      // renderer would use, "none" is both refused, "off" is the dvar at its stock value
      // and nothing asked of the renderer at all.
      //
      const char* mechanism = "off";
      int readback = -1;
      bool ring = false;

      // The ring: one event query per presented frame, retired in order. A query that has
      // completed says the GPU was done with that frame, which is what a fence answers.
      //
      std::array<IDirect3DQuery9*, QUERY_RING> queries{};
      long long issued = 0;
      long long retired = 0;

      // Set when this device refused the ring, so it is not tried again every frame - and
      // so that it is tried again on the next device, which may answer better.
      //
      bool ringBroken = false;

      // The pacer's own schedule, and whether it is holding anything.
      //
      Clock::time_point deadline{};
      bool pacing = false;

      // The window one report line covers.
      //
      std::array<float, FRAME_SLOTS> frameMs{};
      std::array<float, MARK_SLOTS> markMs{};
      unsigned frameCount = 0;
      unsigned markCount = 0;
      Clock::time_point windowStart{};
      Clock::time_point lastFrame{};
    };

    State state;

    // The one value that crosses threads: the client thread stamps the input it is about to
    // send, the presenting thread spends the stamp on the first frame to reach the swap
    // boundary after it.
    //
    std::atomic<long long> inputStamp(0);

    // The latencyReport command asks for a line rather than writing one: everything the
    // line is made of belongs to the presenting thread.
    //
    std::atomic<bool> reportRequested(false);

    int RequestedLimit()
    {
      return std::clamp(RMaxFramesInFlight.get<int>(), 1, 3);
    }

    // The window's title, asked for nothing: the check script ties a line to a run by the
    // console file it came from, and a title with a space in it would only confuse a field
    // reader. What the line does name is the renderer it belongs to.
    //
    // The device answers for the extended interface, and that is the only evidence this
    // side has: r_backend vulkan is still a Direct3D 9 device today (step 1 of our own
    // renderer creates a device and draws nothing), so the line says which device a frame
    // went through in backend= and what r_backend was set to in its own field, rather than
    // naming a renderer that is not drawing.
    //
    const char* BackendName()
    {
      return state.mechanism[0] == 'd' ? "d3d9ex" : "d3d9";
    }

    const char* BackendSetting()
    {
      const Game::dvar_t* backend = Game::Dvar_FindVar("r_backend");
      return backend != nullptr && backend->current.string != nullptr ? backend->current.string : "d3d9";
    }

    // Whether the limit is really held. The stock depth needs no holding, a Direct3D 9Ex
    // device holds its own, and the ring holds it where the device cannot - "applied=0"
    // means all three of those failed, which is what the check script refuses to accept.
    //
    int Applied(const int requested)
    {
      if (requested >= 3)
        return 1;

      return state.mechanism[0] == 'd' || state.ring ? 1 : 0;
    }

    // The refresh rate of the monitor the window is on, because a pacer's numbers and a
    // frame budget only mean something against it. Every part of this can fail - no
    // monitor, a headless device - so the answer is 0 when it cannot be had rather than a
    // guess.
    //
    int WindowRefresh(IDirect3DDevice9* device)
    {
      D3DDEVICE_CREATION_PARAMETERS params{};

      if (FAILED(device->GetCreationParameters(&params)) || params.hFocusWindow == nullptr)
        return 0;

      // The monitor the window is on, by name, because a desktop with two of them has two
      // refresh rates and the frame budget belongs to the one being presented to.
      //
      MONITORINFOEXA monitor{};
      monitor.cbSize = sizeof(monitor);
      if (!GetMonitorInfoA(MonitorFromWindow(params.hFocusWindow, MONITOR_DEFAULTTOPRIMARY), &monitor))
        return 0;

      DEVMODEA mode{};
      mode.dmSize = sizeof(mode);
      if (!EnumDisplaySettingsExA(monitor.szDevice, ENUM_CURRENT_SETTINGS, &mode, 0))
        return 0;

      if (mode.dmDisplayFrequency == 0 || mode.dmDisplayFrequency > 1000)
        return 0;

      return static_cast<int>(mode.dmDisplayFrequency);
    }

    // A Direct3D 9Ex device answers for its own frame latency and is the only one that can
    // say what it is holding, so it is asked rather than trusted: a driver that takes the
    // call and ignores it has to show up as refused, not as applied.
    //
    void ApplyDeviceLimit(IDirect3DDevice9* device, const int limit)
    {
      state.mechanism = "none";
      state.readback = -1;

      IDirect3DDevice9Ex* latency = D3D9Ex::ExtendedDevice(device);
      if (latency == nullptr)
        return;

      if (FAILED(latency->SetMaximumFrameLatency(static_cast<UINT>(limit))))
        return;

      UINT held = 0;
      if (FAILED(latency->GetMaximumFrameLatency(&held)))
        return;

      state.readback = static_cast<int>(held);

      if (held == static_cast<UINT>(limit))
        state.mechanism = "d3d9ex";
    }

    // The ring is built where the device is set up, not in the per-frame path: making and
    // freeing a query every frame would be overhead of the sort this option is meant to
    // remove. Creating the whole ring up front is also the probe - a device that has no
    // event queries says so here, once, instead of on the first frame that matters.
    //
    void BuildRing(IDirect3DDevice9* device)
    {
      for (auto& query : state.queries)
      {
        if (query != nullptr)
        {
          query->Release();
          query = nullptr;
        }
      }

      state.issued = 0;
      state.retired = 0;
      state.ring = false;

      if (state.ringBroken)
        return;

      for (auto& query : state.queries)
      {
        if (FAILED(device->CreateQuery(D3DQUERYTYPE_EVENT, &query)))
        {
          query = nullptr;
        }
      }

      for (const auto* query : state.queries)
      {
        if (query == nullptr)
        {
          for (auto& built : state.queries)
          {
            if (built != nullptr)
            {
              built->Release();
              built = nullptr;
            }
          }

          state.ringBroken = true;
          Logger::Print("IW4x32LL: this device has no event queries, so r_maxFramesInFlight has nothing to "
                        "wait on - the pacer is all that is left\n");
          return;
        }
      }

      state.ring = true;
    }

    // Frames the GPU has finished since we were last asked, and only those: everything
    // still running is left for the next frame.
    //
    void RetireFrames()
    {
      while (state.retired < state.issued)
      {
        IDirect3DQuery9* query = state.queries[state.retired % QUERY_RING];

        // A hole in the ring (a query the device refused) is a frame we cannot prove, so
        // it counts as finished rather than as a frame to wait for forever.
        //
        if (query == nullptr || query->GetData(nullptr, 0, QUERY_NO_WAIT) != S_FALSE)
          ++state.retired;
        else
          break;
      }
    }

    // The wait itself: hold here until no more than "limit" frames sit in front of the
    // GPU. It is bounded, because a driver that never completes an event query must not be
    // able to freeze the game - the ring is switched off for the device instead, once, with
    // a line in the console saying so.
    //
    void WaitForFrameBudget(const int limit)
    {
      if (!state.ring)
        return;

      RetireFrames();

      const auto started = Clock::now();

      while (state.issued - state.retired > limit)
      {
        IDirect3DQuery9* query = state.queries[state.retired % QUERY_RING];

        if (query == nullptr || query->GetData(nullptr, 0, QUERY_NO_WAIT) != S_FALSE)
        {
          ++state.retired;
          continue;
        }

        if (Ns(Clock::now()) - Ns(started) > static_cast<long long>(WAIT_LIMIT_MS) * 1000000LL)
        {
          state.ring = false;
          state.ringBroken = true;

          Logger::Print("IW4x32LL: no in-flight answer from this device in {}ms - r_maxFramesInFlight rests on "
                        "the pacer alone\n",
                        WAIT_LIMIT_MS);
          return;
        }

        Sleep(1);
      }
    }

    // One query per presented frame, in order, so that retiring them says which frame the
    // GPU is done with. Issued at the swap boundary, which is where a fence would go up.
    //
    void IssueFrameQuery(IDirect3DDevice9* device)
    {
      if (!state.ring)
        return;

      const auto slot = static_cast<unsigned>(state.issued % QUERY_RING);
      IDirect3DQuery9* query = state.queries[slot];

      // The device was set up with the whole ring, so a hole here means the driver took
      // the ring away from under us. Drop it rather than lose track of a frame.
      //
      if (query == nullptr)
      {
        if (FAILED(device->CreateQuery(D3DQUERYTYPE_EVENT, &query)))
        {
          state.queries[slot] = nullptr;
          state.ring = false;
          state.ringBroken = true;
          return;
        }

        state.queries[slot] = query;
      }

      if (FAILED(query->Issue(0)))
      {
        state.ring = false;
        state.ringBroken = true;
        return;
      }

      ++state.issued;
    }

    // The optional limiter: sleep while the wait is long, spin over the last stretch of it.
    // Sleep() alone wakes up to a scheduler quantum late (a millisecond, and fifteen when
    // nothing holds the timer resolution), which is most of a 60 Hz frame; a plain busy wait
    // costs a whole core, so it is only the tail.
    //
    void Pace(const Clock::time_point now)
    {
      const auto fps = RFpsLimit.get<int>();

      if (fps <= 0)
      {
        state.pacing = false;
        state.deadline = now;
        return;
      }

      state.pacing = true;

      const auto budget = std::chrono::nanoseconds(1000000000LL / fps);
      const auto target = state.deadline + budget;

      // A frame that overran by more than two budgets is a load spike, not a schedule to
      // catch up on: pay the frame back and start again from now, or the pacer spends the
      // next second flat out making up for one stall and every frame in it reads as a hitch.
      //
      if (now - target > 2 * budget)
      {
        state.deadline = now;
        return;
      }

      for (;;)
      {
        const auto left = target - Clock::now();
        if (left <= std::chrono::nanoseconds::zero())
          break;

        const auto leftNs = std::chrono::duration_cast<std::chrono::nanoseconds>(left).count();

        if (leftNs > SPIN_NS)
        {
          const auto sleepMs = static_cast<DWORD>((leftNs - SPIN_NS) / 1000000LL);
          if (sleepMs > 0)
            Sleep(sleepMs);
        }
        else if (leftNs > SPIN_NS / 4)
        {
          SwitchToThread();     // somebody else's turn first - but we are close now
        }
      }

      state.deadline = target;
    }

    // Frame times: the distance between two presents, which is what a p99 and a hitch are
    // measured over.
    //
    void CountFrame(const Clock::time_point now)
    {
      // The first call only sets the clock. Told by the clock and not by frameCount, which is 0 again after every
      // report and stayed 0 for good: no frame was ever counted.
      if (state.lastFrame == Clock::time_point{})
      {
        state.lastFrame = now;
        return;
      }

      const auto delta = std::chrono::duration_cast<std::chrono::nanoseconds>(now - state.lastFrame).count();
      state.lastFrame = now;

      if (delta <= 0)
        return;

      state.frameMs[state.frameCount % FRAME_SLOTS] = static_cast<float>(delta) / 1000000.0f;

      if (state.frameCount < static_cast<unsigned>(FRAME_SLOTS))
        ++state.frameCount;
    }

    // Input-to-present: how long the newest input waited before the frame that carried it
    // reached the swap boundary. At most one sample per frame, and only for a stamp that
    // was really waiting, so an idle client reports nothing instead of inventing a number.
    //
    void CountMark(const Clock::time_point now)
    {
      const auto stamp = inputStamp.exchange(0, std::memory_order_relaxed);
      if (stamp == 0)
        return;

      const auto age = Ns(now) - stamp;
      if (age <= 0)
        return;

      state.markMs[state.markCount % MARK_SLOTS] = static_cast<float>(age) / 1000000.0f;

      if (state.markCount < static_cast<unsigned>(MARK_SLOTS))
        ++state.markCount;
    }

    void Percentiles(float* values, const unsigned count, float& median, float& nineNine, float& maximum)
    {
      std::sort(values, values + count);

      median = values[count / 2];

      auto index = (count * 99) / 100;
      if (index >= count)
        index = count - 1;

      nineNine = values[index];
      maximum = values[count - 1];
    }

    // One line per window. It names the mechanism that holds the limit, so a reader can
    // tell the device's own answer from ours, and it names what the input waited, which is
    // the number the whole option exists to move.
    //
    void PrintReport()
    {
      const unsigned frames = state.frameCount;
      if (frames < 2)
      {
        state.frameCount = 0;
        state.markCount = 0;
        return;
      }

      float frameTimes[FRAME_SLOTS];
      std::memcpy(frameTimes, state.frameMs.data(), frames * sizeof(float));

      float median = 0.0f, nineNine = 0.0f, maximum = 0.0f;
      Percentiles(frameTimes, frames, median, nineNine, maximum);

      unsigned hitches = 0;
      for (unsigned i = 0; i < frames; ++i)
      {
        if (frameTimes[i] * HITCH_DENOMINATOR > median * HITCH_NUMERATOR)
          ++hitches;
      }

      unsigned marks = state.markCount;
      float markMedian = 0.0f, markNineNine = 0.0f, markMax = 0.0f;
      if (marks >= 2)
      {
        float markTimes[MARK_SLOTS];
        std::memcpy(markTimes, state.markMs.data(), marks * sizeof(float));
        Percentiles(markTimes, marks, markMedian, markNineNine, markMax);
      }
      else
      {
        marks = 0;
      }

      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(state.lastFrame -
                                                                                 state.windowStart).count();

      Logger::Print("IW4x32LL-STAT window={} frames={} fps={:.1f} p50_ms={:.2f} p99_ms={:.2f} max_ms={:.2f} "
                    "hitches={} marks={} mark_p50_ms={:.2f} mark_p99_ms={:.2f} mark_max_ms={:.2f} "
                    "in_flight={} pacer={} elapsed_ms={}\n",
                    WINDOW_SECONDS, frames, 1000.0 / median, median, nineNine, maximum, hitches, marks,
                    markMedian, markNineNine, markMax, state.issued - state.retired, state.pacing ? 1 : 0,
                    elapsed);

      state.frameCount = 0;
      state.markCount = 0;
      state.windowStart = state.lastFrame;
    }

    // The settings as the device took them, in the words the check script reads. Only ever
    // when something about them changed, and by the latencyReport command - never per frame.
    //
    void PrintConfig(IDirect3DDevice9* device, const char* reason)
    {
      Logger::Print("IW4x32LL-CFG {} backend={} requested={} applied={} readback={} paced_fps={} log_s={} "
                    "mechanism={} refresh={} r_backend={}\n",
                    reason, BackendName(), RequestedLimit(), Applied(RequestedLimit()), state.readback,
                    RFpsLimit.get<int>(), RLatencyLog.get<int>(), state.mechanism, WindowRefresh(device),
                    BackendSetting());
    }
  }

  void LowLatency::RegisterDvars()
  {
    // 3 is the depth a Direct3D 9Ex device ships with, so the default is the stock queue -
    // and at the default this component asks the renderer for nothing at all.
    //
    RMaxFramesInFlight = Dvar::Register<int>("r_maxFramesInFlight", 3, 1, 3, Game::DVAR_ARCHIVE,
                                             "Frames the renderer may keep in flight (1 waits for the GPU every frame, 3 is the stock depth)");

    RFpsLimit = Dvar::Register<int>("r_fpsLimit", 0, 0, 1000, Game::DVAR_ARCHIVE,
                                    "Frame rate the sleep-and-spin pacer holds (0 = do not pace)");

    RLatencyLog = Dvar::Register<int>("r_latencyLog", 0, 0, 600, Game::DVAR_ARCHIVE,
                                      "Seconds between IW4x32LL-STAT lines of input-to-present and frame times (0 = off)");
  }

  void LowLatency::MarkInput(Game::usercmd_s* cmd)
  {
    // The usercmd carries no stamp of its own that we would want: the input a frame sends is
    // whatever the mouse and keys held when the engine built it, so the moment of this call
    // is the moment to remember.
    //
    if (cmd == nullptr)
      return;

    inputStamp.store(Ns(Clock::now()), std::memory_order_relaxed);
  }

  void LowLatency::BackendFrame(IDirect3DDevice9* device)
  {
    if (device == nullptr)
      return;

    const auto requested = RequestedLimit();

    if (state.device != device || state.requested != requested)
    {
      const IDirect3DDevice9* const previous = state.device;
      const int before = state.requested;
      const char* reason = previous == nullptr ? "init" : (previous != device ? "device" : "cvar");

      // A new device is a device that might answer better than the last one, so the ring
      // gets its chance again; the same device refusing twice would be a loop.
      //
      if (previous != device)
        state.ringBroken = false;

      state.device = device;
      state.requested = requested;
      state.windowStart = Clock::now();

      // At the stock depth the device is left as it is unless it was us who moved it: a run
      // that asks for nothing costs the renderer no device call at all, and a player who
      // sets the cvar back to 3 gets the stock depth rather than the number we left behind.
      //
      if (requested < 3 || (previous == device && before < 3))
        ApplyDeviceLimit(device, requested);
      else
      {
        state.mechanism = "off";
        state.readback = -1;
      }

      // The ring stands in for a device with no frame-latency method of its own. Where the
      // device holds the limit itself there is nothing to add on top of it: two limits in
      // series cost frame rate and buy no latency.
      //
      state.ring = false;

      if (requested < 3 && state.mechanism[0] != 'd')
        BuildRing(device);

      if (requested >= 3)
        state.mechanism = "off";
      else if (state.mechanism[0] != 'd')
        state.mechanism = state.ring ? "query" : "none";

      PrintConfig(device, reason);
    }

    const auto now = Clock::now();

    // The wait comes first: this is the point a frame's work is finished and the next one
    // has not begun, so blocking here keeps the queue short without touching the frame that
    // is about to be shown.
    //
    if (requested < 3)
    {
      WaitForFrameBudget(requested);
      IssueFrameQuery(device);
    }

    CountMark(now);
    Pace(now);
    CountFrame(Clock::now());

    const auto seconds = RLatencyLog.get<int>();
    const bool due = seconds > 0 && state.frameCount > 0 &&
                     std::chrono::duration_cast<std::chrono::seconds>(state.lastFrame - state.windowStart).count() >=
                         seconds;

    if (due || reportRequested.exchange(false))
    {
      PrintReport();
      PrintConfig(device, due ? "window" : "report");
    }
  }

  void LowLatency::PrintUsage()
  {
    Logger::Print("r_maxFramesInFlight <1-3>  frames the renderer may keep in flight (3 = the stock depth)\n"
                  "r_fpsLimit <0-1000>        frame rate to hold, 0 = off; the pacer sleeps, then spins\n"
                  "r_latencyLog <0-600>       seconds between IW4x32LL-STAT lines, 0 = off\n"
                  "latencyReport              print the current window and the settings now\n");
  }

  LowLatency::LowLatency()
  {
    if (Dedicated::IsEnabled())
      return;

    // Dvar_RegisterNew copies its name with an allocator the engine has not initialised at
    // load time, so the dvars land once the engine's own dvar init has run (the same note as
    // in SceneUpscale.cpp and NetStats.cpp).
    //
    Events::OnDvarInit(RegisterDvars);

    // The swap boundary of whichever renderer is drawing, and the client thread's input -
    // both of them sites the client pipeline already has, so this adds no patch site of its
    // own and nothing a server could see.
    //
    // The queries belong to the device that is going away, and the next one can sit at the same address.
    //
    Renderer::OnDeviceRecoveryBegin([]
    {
      for (auto& query : state.queries)
      {
        if (query != nullptr)
        {
          query->Release();
          query = nullptr;
        }
      }

      state.ring = false;
      state.device = nullptr;
    });

    Renderer::OnBackendFrame([](IDirect3DDevice9* device)
    {
      BackendFrame(device);
    });

    Events::OnClientCmdButtons([](Game::usercmd_s* cmd)
    {
      MarkInput(cmd);
    });

    Command::Add("latencyReport", []
    {
      reportRequested = true;
    });

    Command::Add("latencyHelp", PrintUsage);

    // The pacer sleeps in millisecond steps (Threading does the same for the same reason).
    //
    timeBeginPeriod(1);
  }
}
