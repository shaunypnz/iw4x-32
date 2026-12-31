#pragma once

namespace Components
{
  // IW4x-32: low-latency mode. How many frames the renderer may keep in flight, an
  // optional frame-rate pacer, and the input-to-present stamp that says what either
  // of them is worth on a given machine.
  //
  // A frame in flight is one the CPU has already built and the GPU has not finished.
  // Every frame still queued in front of the newest one is a frame of latency the
  // player pays before it reaches the screen, so the cvar trades raw throughput for
  // the wait: r_maxFramesInFlight 1 runs the CPU at the GPU's pace instead of three
  // frames ahead of it.
  //
  // Three devices, one setting:
  //   - a Direct3D 9Ex device answers it itself (SetMaximumFrameLatency),
  //   - a plain Direct3D 9 device has no such method, so a ring of event queries -
  //     one issued per frame - stands in for the fences Vulkan would use,
  //   - our Vulkan renderer is step 1 (it creates a device and draws nothing), so a
  //     run on r_backend vulkan is still a D3D9 run and gets whichever of those two
  //     the device answers for. iw4x32/tools/check_low_latency.py says which one did.
  //
  // The default (3) is the value a D3D9Ex device ships with, and it asks the renderer
  // for nothing at all: no device call, no query, one dvar read per frame. The ring's
  // depth, the pacer's spin stretch and the report window are the .cpp's business, with
  // the dvars - the helpers that read them live beside them, not in here.
  class LowLatency : public Component
  {
  public:
    LowLatency();

  private:
    // The presenting thread, at the swap boundary: apply the limit, wait for the
    // frames that must not be in flight, pace, and take the numbers.
    //
    static void BackendFrame(IDirect3DDevice9* device);

    // The client thread, with the input the frame is about to send: the timestamp marker.
    //
    static void MarkInput(Game::usercmd_s* cmd);

    static void RegisterDvars();

    static void PrintUsage();
  };
}
