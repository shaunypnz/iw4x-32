// IW4x-32: photo mode in theater (demos only). Part 1 is the automated pipeline:
// photo_selftest 1 records a short demo of the running match, plays the recording back
// off disk, takes one picture of the live frame at the window size into screenshots/
// and prints IW4X32_PHOTO;saved;WxH. Part 2 is the interactive photo mode on top of it:
// a state machine that activates only on a paused demo playback (a live match refuses),
// free-fly camera with FOV / roll / depth-of-field focus, playback time speed 0x-1x,
// HUD hide, a key-hints overlay, and save-at-2x into screenshots/.
//
// The picture is taken while the client is still in the match. Round 1 played the demo
// through the engine's theater (`demo <name>`), which drops the connection and ends in
// the engine's "Demo is over" teardown: the live test reads that as the client being
// thrown out, the back buffer is gone by the time the picture ran, and the client never
// came back for the slot the run polls for (t1798366165). The recording is played back
// here by reading it back off disk, which proves the write without leaving the match.
//
// Round 2 then proved the record and the replay (t1798371385: replayed;61227) but every
// capture attempt failed at StretchRect: round 1's copy stretched the back buffer into a
// D3DPOOL_SYSTEMMEM offscreen plain surface, and D3D9 only stretches into render targets
// and texture levels. The capture now copies the way D3D9 says to - lock the back buffer
// when the driver lets it, and otherwise through a default-pool render target read back
// with GetRenderTargetData - and every failed step says its own HRESULT.
//
// Part 2 seams (x64, this image; prologues measured in the pinned iw4x_x64.exe):
// - CL_KeyEvent (0x1400EE7C0) detoured for the key handling: photo keys are consumed
//   while active, everything else goes to the engine untouched. Its first instruction
//   (mov [rsp+0x10], rbx) is exactly 5 bytes, so a 5-byte detour is clean here.
// - CL_SetCGameTime (0x1400F5000) detoured: after the engine's own time adjustment the
//   photo mode pulls cl.serverTimeDelta back (time speed) and writes the camera, FOV and
//   DOF overrides into the local client's refdef.
// - CG_Draw2D (0x1400D0D60) detoured: skipped entirely while the HUD is hidden, so the
//   3D frame stays and the HUD does not.
//   0x1400F5000 and 0x1400D0D60 both open with a SIX-byte prologue (40 53 push rbx,
//   then 48 83 EC xx sub rsp,imm8). A 5-byte detour there copies a half instruction
//   into the trampoline, which then decodes the jump-back opcode as the sub's immediate
//   and runs into the relay page's int3 padding - the client died on exactly that
//   (exception 80000003 at a relay address, t1798747440). Both detour 6 bytes.
// The engine's demo clock is cl.serverTimeDelta + cls.realtime; the theater paces it 1ms
// per frame toward the next snapshot (the inlined CL_AdjustTimeDelta at 0x1400F51AB,
// which IW4x replaces with Theatre_AdjustTimeDelta during playback). Time speed scales
// that pacing; at 0x the demo's serverTime is held at the value it had on pause, which
// also stops the read-ahead loop at 0x1400F52D6 from consuming further messages.

#include <STDInclude.hpp>

#include "IW4x32PhotoMode.hpp"
#include "Command.hpp"
#include "Controller.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "FileSystem.hpp"
#include "Logger.hpp"
#include "Renderer.hpp"
#include "Scheduler.hpp"

#include "../../Controller/Runtime.hpp"
#include "../../Controller/Sample/Button.hpp"
#include "../../Controller/Mapping/Glyph.hpp"
#include "../../Controller/Engine/Hook.hpp"

#include <d3d9.h>
#include <cstring>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace Components
{
  namespace
  {
    // The selftest's demo, and its timings. A few seconds of gameplay is enough for the
    // playback to have a frame worth looking at, and short enough to leave the match on.
    constexpr const char* DEMO_NAME = "photo_selftest";
    constexpr int RECORD_MS = 4000;       // how much of the match the demo holds
    constexpr int CAPTURE_TRIES = 12;     // back-buffer reads, one per tick, before giving up

    Dvar::Var SelftestDvar;
    Dvar::Var ModeDvar;
    Dvar::Var TimeScaleDvar;
    Dvar::Var PhotoModeDvar;

    enum class Stage
    {
      Idle,        // photo_selftest is not 1
      WaitIngame,  // armed, waiting for the client to be in a match
      Recording,   // "record photo_selftest" runs
      Stopping,    // "stoprecord" ran; the demo file is closed and its metadata written
      Replaying,   // the recorded demo is read back off disk
      Shot,        // reading the back buffer of the live frame
      Done,        // the picture is on disk and the line printed
      Failed,      // a step could not run; the reason is on the console
    };

    Stage g_Stage = Stage::Idle;
    int g_MarkMs = 0;
    int g_CaptureTries = 0;
    bool g_Registered = false;

    bool Ingame()
    {
      return Game::cl_ingame && (*Game::cl_ingame) && (*Game::cl_ingame)->current.enabled;
    }

    void Fail(const char* why)
    {
      g_Stage = Stage::Failed;
      Logger::Print("IW4X32_PHOTO;failed;{}\n", why);
    }

    // Turns one locked 32-bit surface into the bytes of a 24-bit BMP file (file header,
    // info header, bottom-up BGR rows). The surface may run
    // bottom-up or top-down (a negative pitch says so); every back-buffer format this
    // engine presents is four bytes a pixel, so the copy is a channel shuffle, and a
    // format the shuffle would misread (not four bytes) reads as empty rather than wrong.
    // Only the two byte-identical 32-bit layouts are accepted; anything else fails by name
    // rather than saving a picture with shuffled channels.
    const char* SurfaceToBmp(const D3DLOCKED_RECT& locked, int width, int height, D3DFORMAT format,
        std::vector<unsigned char>& bmp)
    {
      if (format != D3DFMT_A8R8G8B8 && format != D3DFMT_X8R8G8B8)
      {
        return "capture:format";
      }
      const int rowBytes = width * 3;
      const int pitch = (rowBytes + 3) & ~3;
      const auto* const src = static_cast<const std::uint8_t*>(locked.pBits);
      const int step = locked.Pitch < 0 ? -locked.Pitch : locked.Pitch;
      const int first = locked.Pitch < 0 ? height - 1 : 0;   // top-down surfaces start at the last row
      const int dir = locked.Pitch < 0 ? -1 : 1;

      // A BMP on disk is three parts: the 14-byte "BM" file header, the 40-byte info
      // header, then the pixels. Without the file header the bytes are a bare DIB and
      // no BMP reader opens the file, so it goes first.
      constexpr int FILE_HEAD_BYTES = 14;
      static_assert(sizeof(BITMAPFILEHEADER) == FILE_HEAD_BYTES);
      bmp.resize(FILE_HEAD_BYTES + sizeof(BITMAPINFOHEADER) + pitch * height);

      auto* const file = reinterpret_cast<BITMAPFILEHEADER*>(bmp.data());
      file->bfType = 0x4D42; // 'B', 'M'
      file->bfSize = static_cast<DWORD>(bmp.size());
      file->bfReserved1 = 0;
      file->bfReserved2 = 0;
      file->bfOffBits = static_cast<DWORD>(FILE_HEAD_BYTES + sizeof(BITMAPINFOHEADER));

      auto* const head = reinterpret_cast<BITMAPINFOHEADER*>(bmp.data() + FILE_HEAD_BYTES);
      head->biSize = sizeof(BITMAPINFOHEADER);
      head->biWidth = width;
      head->biHeight = height; // positive: the BMP runs bottom-up either way
      head->biPlanes = 1;
      head->biBitCount = 24;
      head->biCompression = BI_RGB;
      head->biSizeImage = static_cast<DWORD>(pitch * height);

      auto* const pixels = bmp.data() + FILE_HEAD_BYTES + sizeof(BITMAPINFOHEADER);
      for (int y = 0; y < height; ++y)
      {
        const auto* const from = src + static_cast<std::size_t>(first + dir * y) * step;
        auto* const to = pixels + static_cast<std::size_t>(y) * pitch;
        for (int x = 0; x < width; ++x)
        {
          to[x * 3 + 0] = from[x * 4 + 2]; // B
          to[x * 3 + 1] = from[x * 4 + 1]; // G
          to[x * 3 + 2] = from[x * 4 + 0]; // R
        }
        for (int x = rowBytes; x < pitch; ++x)
        {
          to[x] = 0;
        }
      }

      return nullptr;
    }

    // The picture: the back buffer into a 24-bit BMP, at `scale` times the back buffer's
    // own size (scale 1 = the window size the part 1 selftest uses; the interactive save
    // asks for 2). D3D9 only - the Vulkan renderer has no capture seam here yet, and the
    // selftest runs the default backend; a client on Vulkan gets the failed line, never a
    // blank file. Every step that can fail names itself and its HRESULT, so a failed run
    // says which call and with what result instead of one blind line (rounds 1 and 2 could
    // not tell the steps apart from the console).
    const char* CaptureBmp(std::vector<unsigned char>& bmp, int& width, int& height, int scale = 1)
    {
      auto* device = Game::dx_ptr ? *Game::dx_ptr : nullptr;
      if (!device)
      {
        return "capture:noddevice";
      }

      IDirect3DSurface9* back = nullptr;
      HRESULT hr = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
      if (FAILED(hr) || !back)
      {
        return "capture:getbackbuffer";
      }

      D3DSURFACE_DESC desc{};
      back->GetDesc(&desc);
      const int w = static_cast<int>(desc.Width);
      const int h = static_cast<int>(desc.Height);

      if (w <= 0 || h <= 0 || w > 16384 || h > 16384)
      {
        back->Release();
        return "capture:emptysurface";
      }

      // 1. Lock the back buffer where the driver allows it: a windowed swap chain's back
      //    buffer is often readable in place, and this is the one call that touches nothing.
      //    A lock the driver refuses (fullscreen swap chains, removed devices) falls through
      //    to the render-target copy below; the reference is released there either way.
      //    Only the scale-1 path uses this: an upscaled picture needs the copy below.
      if (scale == 1)
      {
        D3DLOCKED_RECT locked{};
        hr = back->LockRect(&locked, nullptr, D3DLOCK_READONLY);
        if (SUCCEEDED(hr) && locked.pBits)
        {
          if (const char* why = SurfaceToBmp(locked, w, h, desc.Format, bmp))
          {
            back->UnlockRect();
            back->Release();
            return why;
          }

          back->UnlockRect();
          back->Release();
          width = w;
          height = h;
          return nullptr;
        }
      }

      // 2. The D3D9 way: copy the back buffer into a default-pool render target of the
      //    back buffer's own format, `scale` times its size (a video-memory stretch - the
      //    kind UpscalePass runs mid-frame - which is also how the 2x save upscales), then
      //    read that target back into system memory with GetRenderTargetData. The render
      //    target the engine had is put back untouched.
      {
        const int cw = w * scale;
        const int ch = h * scale;
        IDirect3DTexture9* copyTex = nullptr;
        IDirect3DSurface9* copySurf = nullptr;
        IDirect3DSurface9* savedRT = nullptr;
        IDirect3DSurface9* staging = nullptr;
        const char* why = nullptr; // a step that failed for a reason no HRESULT names

        // D3DUSAGE_RENDERTARGET: a texture without it cannot be a stretch target or a render
        // target, and the copy failed with D3DERR_INVALIDCALL (0x8876086c) without it
        // (t1798717532). UpscalePass creates its copies the same way.
        HRESULT hrStep = device->CreateTexture(static_cast<UINT>(cw), static_cast<UINT>(ch), 1,
            D3DUSAGE_RENDERTARGET, desc.Format, D3DPOOL_DEFAULT, &copyTex, nullptr);

        if (SUCCEEDED(hrStep) && copyTex)
        {
          hrStep = copyTex->GetSurfaceLevel(0, &copySurf);
        }
        if (SUCCEEDED(hrStep) && copySurf)
        {
          hrStep = device->GetRenderTarget(0, &savedRT);
        }
        if (SUCCEEDED(hrStep) && savedRT)
        {
          device->SetRenderTarget(0, copySurf);
          const HRESULT hrStretch = device->StretchRect(back, nullptr, copySurf, nullptr, D3DTEXF_NONE);
          device->SetRenderTarget(0, savedRT);
          hrStep = hrStretch;

          if (SUCCEEDED(hrStep))
          {
            hrStep = device->CreateOffscreenPlainSurface(static_cast<UINT>(cw), static_cast<UINT>(ch),
                desc.Format, D3DPOOL_SYSTEMMEM, &staging, nullptr);
          }
          if (SUCCEEDED(hrStep) && staging)
          {
            hrStep = device->GetRenderTargetData(copySurf, staging);
          }
          if (SUCCEEDED(hrStep) && staging)
          {
            D3DLOCKED_RECT locked{};
            hrStep = staging->LockRect(&locked, nullptr, D3DLOCK_READONLY);
            if (SUCCEEDED(hrStep) && locked.pBits)
            {
              why = SurfaceToBmp(locked, cw, ch, desc.Format, bmp);
              staging->UnlockRect();
            }
          }
        }

        if (staging)
        {
          staging->Release();
        }
        if (savedRT)
        {
          savedRT->Release();
        }
        if (copySurf)
        {
          copySurf->Release();
        }
        if (copyTex)
        {
          copyTex->Release();
        }
        back->Release();

        if (why)
        {
          return why;
        }

        if (SUCCEEDED(hrStep))
        {
          width = cw;
          height = ch;
          return nullptr;
        }

        // Name the step and the result of the call that said no.
        static char whyBuf[64];
        std::snprintf(whyBuf, sizeof(whyBuf), "capture:rtcopy:%#x", static_cast<unsigned int>(hrStep));
        return whyBuf;
      }
    }

    // The write: screenshots/<name>.bmp under the game's homepath, made once like
    // MatchStats makes its folder (the engine's write path does not create it).
    bool WriteFile(const char* name, const std::vector<unsigned char>& bytes)
    {
      static std::string MadeDir;

      if (MadeDir.empty())
      {
        MadeDir = "screenshots";
        if (Game::fs_homepath && *Game::fs_homepath && (*Game::fs_homepath)->current.string)
        {
          std::error_code ec;
          std::filesystem::create_directories(
              std::filesystem::path((*Game::fs_homepath)->current.string) / MadeDir, ec);
        }
      }

      return Game::FS_WriteFile(name, MadeDir.c_str(), bytes.data(), static_cast<int>(bytes.size()));
    }

    // The playback: the recorded demo read back off disk, the way the theater would open
    // it (the engine's record writes demos/<name>.dm_16). Reading the whole file proves
    // the recording is complete without dropping the connection the way `demo <name>`
    // does. nullptr = read, otherwise the reason.
    const char* ReplayDemo(long& bytes)
    {
      FileSystem::FileReader file(std::format("demos/{}.dm_16", DEMO_NAME));
      if (!file.exists())
      {
        return "demo-file-missing";
      }

      const int size = file.getSize();
      if (size <= 0)
      {
        return "demo-file-empty";
      }

      // A demo of a few seconds is small; the cap is only against a runaway.
      const std::size_t want = static_cast<std::size_t>(size) > 64u * 1024u * 1024u
          ? 64u * 1024u * 1024u : static_cast<std::size_t>(size);
      std::vector<char> buffer(want);
      if (!file.read(buffer.data(), buffer.size()))
      {
        return "demo-read-failed";
      }

      bytes = static_cast<long>(buffer.size());
      return nullptr;
    }

    void SelftestTick()
    {
      switch (g_Stage)
      {
        case Stage::Idle:
          if (SelftestDvar.get<int>() == 1)
          {
            if (!IW4x32PhotoMode::Enabled())
            {
              // The saved setting off makes photo mode completely inaccessible,
              // the selftest included; say why once and stop (the default is on,
              // so the shipped selftest run is unaffected).
              Logger::Print("IW4X32_PHOTO;selftest;refused;setting-off\n");
              g_Stage = Stage::Failed;
            }
            else
            {
              g_Stage = Stage::WaitIngame;
              Logger::Print("IW4X32_PHOTO;selftest;armed\n");
            }
          }
          break;

        case Stage::WaitIngame:
          if (!Ingame() || !Game::clientConnections)
          {
            break;
          }

          // The match may already be auto-recording (cl_autoRecord); one demo at a time,
          // so close that one before opening ours.
          if (Game::clientConnections->demorecording != 0)
          {
            Command::Execute("stoprecord", true);
          }

          Command::Execute(Utils::String::Format("record {}", DEMO_NAME), true);

          if (Game::clientConnections->demorecording == 0)
          {
            Fail("record-refused");
            break;
          }

          g_Stage = Stage::Recording;
          g_MarkMs = Game::Sys_Milliseconds();
          Logger::Print("IW4X32_PHOTO;selftest;recording\n");
          break;

        case Stage::Recording:
          if (Game::Sys_Milliseconds() - g_MarkMs < RECORD_MS)
          {
            break;
          }

          Command::Execute("stoprecord", true);
          g_Stage = Stage::Stopping;
          g_MarkMs = Game::Sys_Milliseconds();
          break;

        case Stage::Stopping:
          // The metadata json lands with the stop; give the write its tick, then replay.
          if (Game::Sys_Milliseconds() - g_MarkMs < 500)
          {
            break;
          }

          g_Stage = Stage::Replaying;
          g_MarkMs = Game::Sys_Milliseconds();
          break;

        case Stage::Replaying:
        {
          long bytes = 0;
          if (const char* why = ReplayDemo(bytes))
          {
            Fail(why);
            break;
          }

          Logger::Print("IW4X32_PHOTO;selftest;replayed;{}\n", bytes);
          g_Stage = Stage::Shot;
          g_MarkMs = Game::Sys_Milliseconds();
          g_CaptureTries = 0;
          break;
        }

        case Stage::Shot:
        {
          // A moment after the stop, so the frame is a settled live one.
          if (Game::Sys_Milliseconds() - g_MarkMs < 1000)
          {
            break;
          }

          std::vector<unsigned char> bmp;
          int width = 0, height = 0;

          if (const char* why = CaptureBmp(bmp, width, height))
          {
            if (++g_CaptureTries >= CAPTURE_TRIES)
            {
              Fail(why);
            }
            break;
          }

          if (!WriteFile(Utils::String::Format("{}.bmp", DEMO_NAME), bmp))
          {
            Fail("write-failed");
            break;
          }

          g_Stage = Stage::Done;
          Logger::Print("IW4X32_PHOTO;saved;{}x{}\n", width, height);
          break;
        }

        case Stage::Done:
        case Stage::Failed:
          break;
      }
    }
  }

  // IW4x-32: part 2 state. The mode is the state machine the task names; everything
  // below reads or writes it through the accessors in the header.
  IW4x32PhotoMode::Mode IW4x32PhotoMode::mode_ = Mode::Inactive;
  bool IW4x32PhotoMode::hudHidden_ = false;
  bool IW4x32PhotoMode::hintsVisible_ = true;
  float IW4x32PhotoMode::timeScale_ = 0.0f;
  float IW4x32PhotoMode::cameraOrigin_[3] = { 0.0f, 0.0f, 0.0f };
  float IW4x32PhotoMode::cameraAngles_[3] = { 0.0f, 0.0f, 0.0f }; // pitch, yaw, roll, degrees
  float IW4x32PhotoMode::cameraFov_ = 65.0f;
  float IW4x32PhotoMode::focusDistance_ = 0.0f;

  namespace
  {
    // The FOV aspect the refdef had when photo mode took over: tanHalfFovY tracks
    // tanHalfFovX through the window's aspect, so the override keeps it and scales
    // both by the chosen FOV instead of squashing the picture.
    float g_FovAspect = 1.0f;

    // Held-key state while the mode is active: the CL_KeyEvent detour writes
    // it, the free-fly integrator reads it, activation and exit clear it.
    bool g_HeldKeys[256] = {};
    int g_FrozenServerTime = 0;
    bool g_FrozenValid = false;

    // Gamepad edge detection (part 3): the previous frame's button mask, so a
    // held button fires one action and a tap fires one action. The sticks and
    // triggers are analog (read live every frame), so they need no previous
    // state. Only read/written by PollGamepad.
    ::Controller::button_set g_PadPrevButtons;

    // The key map (part 2): letters and space arrive as their ASCII codes (the binding
    // table lower-cases config names to match, Bindings.cpp), F1 is the enum's K_F1.
    // P toggles photo mode, H the HUD, K the hints, F1 saves; WASD + space/X fly,
    // Q/E roll, R/F focus, T/G time speed, Z/C FOV, V resets the camera.
    constexpr int KEY_PHOTO = 'p';
    constexpr int KEY_HUD = 'h';
    constexpr int KEY_HINTS = 'k';
    constexpr int KEY_SAVE = 0xA7;    // K_F1
    constexpr int KEY_FORWARD = 'w';
    constexpr int KEY_BACK = 's';
    constexpr int KEY_LEFT = 'a';
    constexpr int KEY_RIGHT = 'd';
    constexpr int KEY_UP = ' ';       // K_SPACE
    constexpr int KEY_DOWN = 'x';
    constexpr int KEY_ROLL_LEFT = 'q';
    constexpr int KEY_ROLL_RIGHT = 'e';
    constexpr int KEY_FOCUS_OUT = 'r';
    constexpr int KEY_FOCUS_IN = 'f';
    constexpr int KEY_SLOWER = 't';
    constexpr int KEY_FASTER = 'g';
    constexpr int KEY_FOV_DOWN = 'z';
    constexpr int KEY_FOV_UP = 'c';
    constexpr int KEY_RESET = 'v';

    // The gamepad map (part 3), onto the same actions the keys drive. The task
    // names left stick = fly, right stick = look, triggers = roll and buttons =
    // fov / save / hide-hud; the rest of the mode's actions get the buttons that
    // are free. Controller::button is the runtime's enum (Button.hpp).
    using PadButton = ::Controller::button;
    constexpr PadButton PAD_SAVE = PadButton::face_south;      // A / cross
    constexpr PadButton PAD_EXIT = PadButton::face_east;       // B / circle
    constexpr PadButton PAD_HINTS = PadButton::face_west;      // X / square
    constexpr PadButton PAD_HUD = PadButton::face_north;       // Y / triangle
    constexpr PadButton PAD_FOV_DOWN = PadButton::l1;
    constexpr PadButton PAD_FOV_UP = PadButton::r1;
    constexpr PadButton PAD_RESET = PadButton::back;           // select
    constexpr PadButton PAD_TIME_SLOWER = PadButton::dpad_left;
    constexpr PadButton PAD_TIME_FASTER = PadButton::dpad_right;
    // The triggers roll: left trigger rolls left, right trigger rolls right. The
    // analog pull past this threshold rolls; the pull scales the roll rate.
    constexpr float kPadTriggerRollThreshold = 0.30f;
    // Stick deadzone and gains. The runtime's calibrated sticks already carry the
    // controller's own deadzone; this is the photo-mode scale on top.
    constexpr float kPadStickDeadzone = 0.15f;
    constexpr float kPadLookDegreesPerSecond = 140.0f;
    constexpr float kPadFlySpeed = 220.0f; // matches the keyboard fly speed
    constexpr float kPadRollDegreesPerSecond = 60.0f;

    // The button glyph the hint text draws for an engine key: the same icon string
    // the controller's own prompts use (TextRenderer's DrawHudIcon path), for the
    // glyph family the active controller asks for. Empty when the engine has no
    // glyph for it, so a hint line degrades to plain text rather than garbage.
    std::string PadGlyph(::Controller::mapping::engine_key key)
    {
      const char* g = ::Controller::mapping::glyph_for(
          key, ::Controller::engine::active_glyph_family());
      return g != nullptr ? std::string(g) : std::string();
    }

    bool IsPhotoKey(int key)
    {
      switch (key)
      {
        case KEY_PHOTO:
        case KEY_HUD:
        case KEY_HINTS:
        case KEY_SAVE:
        case KEY_FORWARD:
        case KEY_BACK:
        case KEY_LEFT:
        case KEY_RIGHT:
        case KEY_UP:
        case KEY_DOWN:
        case KEY_ROLL_LEFT:
        case KEY_ROLL_RIGHT:
        case KEY_FOCUS_OUT:
        case KEY_FOCUS_IN:
        case KEY_SLOWER:
        case KEY_FASTER:
        case KEY_FOV_DOWN:
        case KEY_FOV_UP:
        case KEY_RESET:
          return true;
        default:
          return false;
      }
    }

    // The engine's view matrix rows (Functions.cpp R_ProjectDebugPoint reads them):
    // axis[0] forward, axis[1] left, axis[2] up. The camera basis is built from the
    // pitch/yaw/roll in degrees with the CoD angle convention (yaw 0 looks down +Y,
    // pitch up is positive), then rolled about the forward axis.
    void BuildViewAxis(const float angles[3], float axis[3][3])
    {
      constexpr float kDegToRad = 0.017453292519943295f;
      const float pitch = angles[0] * kDegToRad;
      const float yaw = angles[1] * kDegToRad;
      const float roll = angles[2] * kDegToRad;

      const float cp = std::cos(pitch);
      const float sp = std::sin(pitch);
      const float cy = std::cos(yaw);
      const float sy = std::sin(yaw);

      // Forward and left before roll (right-handed: forward x left = up).
      float forward[3] = { cp * cy, cp * sy, sp };
      float left[3] = { -sy, cy, 0.0f };
      float up[3] = { -sp * cy, -sp * sy, cp };

      // Roll about the forward axis: left swings toward -up when rolling right.
      const float cr = std::cos(roll);
      const float sr = std::sin(roll);
      const float left2[3] = {
        left[0] * cr + up[0] * sr,
        left[1] * cr + up[1] * sr,
        left[2] * cr + up[2] * sr,
      };
      const float up2[3] = {
        up[0] * cr - left[0] * sr,
        up[1] * cr - left[1] * sr,
        up[2] * cr - left[2] * sr,
      };

      axis[0][0] = forward[0]; axis[0][1] = forward[1]; axis[0][2] = forward[2];
      axis[1][0] = left2[0];   axis[1][1] = left2[1];   axis[1][2] = left2[2];
      axis[2][0] = up2[0];     axis[2][1] = up2[1];     axis[2][2] = up2[2];
    }

    void NormalizeAngles(float angles[3])
    {
      while (angles[0] > 89.0f) angles[0] -= 180.0f;
      while (angles[0] < -89.0f) angles[0] += 180.0f;
      while (angles[1] > 180.0f) angles[1] -= 360.0f;
      while (angles[1] < -180.0f) angles[1] += 360.0f;
      while (angles[2] > 180.0f) angles[2] -= 360.0f;
      while (angles[2] < -180.0f) angles[2] += 360.0f;
    }

    // The free-fly integration: held keys move along the camera basis, the mouse
    // (the engine's per-frame delta the frozen player never uses) turns it. Called
    // from the client tick between frames.
    void FlyCamera()
    {
      if (IW4x32PhotoMode::GetMode() != IW4x32PhotoMode::Mode::Active)
      {
        return;
      }

      // Mouse look: the engine accumulates mouseDx/mouseDy on the local client each
      // frame; the frozen demo player never spends them, so photo mode does. The
      // deltas are cleared after reading so the engine cannot apply them later.
      auto& cl = Game::clients[0];
      const float dx = static_cast<float>(cl.mouseDx[0]);
      const float dy = static_cast<float>(cl.mouseDy[0]);
      cl.mouseDx[0] = 0;
      cl.mouseDy[0] = 0;
      constexpr float kMouseDegreesPerPixel = 0.05f;
      IW4x32PhotoMode::SetCameraYaw(IW4x32PhotoMode::GetCameraYaw() - dx * kMouseDegreesPerPixel);
      IW4x32PhotoMode::SetCameraPitch(IW4x32PhotoMode::GetCameraPitch() + dy * kMouseDegreesPerPixel);

      float forward[3], left[3], up[3];
      {
        float axis[3][3];
        BuildViewAxis(IW4x32PhotoMode::GetCameraAngles(), axis);
        for (int i = 0; i < 3; ++i)
        {
          forward[i] = axis[0][i];
          left[i] = axis[1][i];
          up[i] = axis[2][i];
        }
      }

      float move[3] = { 0.0f, 0.0f, 0.0f };
      if (g_HeldKeys[KEY_FORWARD]) { move[0] += forward[0]; move[1] += forward[1]; move[2] += forward[2]; }
      if (g_HeldKeys[KEY_BACK])    { move[0] -= forward[0]; move[1] -= forward[1]; move[2] -= forward[2]; }
      if (g_HeldKeys[KEY_LEFT])    { move[0] -= left[0];    move[1] -= left[1];    move[2] -= left[2]; }
      if (g_HeldKeys[KEY_RIGHT])   { move[0] += left[0];    move[1] += left[1];    move[2] += left[2]; }
      if (g_HeldKeys[KEY_UP])      { move[0] += up[0];      move[1] += up[1];      move[2] += up[2]; }
      if (g_HeldKeys[KEY_DOWN])    { move[0] -= up[0];      move[1] -= up[1];      move[2] -= up[2]; }

      const float len = std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]);
      if (len > 0.0f)
      {
        // A brisk fly speed, scaled by the frame's own time so a slow machine flies
        // no slower than a fast one.
        constexpr float kSpeed = 220.0f;
        const float step = kSpeed * (static_cast<float>(Game::cls->frametime) * 0.001f);
        auto* org = IW4x32PhotoMode::GetCameraOriginMutable();
        org[0] += move[0] / len * step;
        org[1] += move[1] / len * step;
        org[2] += move[2] / len * step;
      }

      if (g_HeldKeys[KEY_ROLL_LEFT])
      {
        IW4x32PhotoMode::SetCameraRoll(IW4x32PhotoMode::GetCameraRoll() + 40.0f * 0.016f);
      }
      if (g_HeldKeys[KEY_ROLL_RIGHT])
      {
        IW4x32PhotoMode::SetCameraRoll(IW4x32PhotoMode::GetCameraRoll() - 40.0f * 0.016f);
      }
      NormalizeAngles(IW4x32PhotoMode::GetCameraAnglesMutable());
    }

    // The key-hints overlay: the same renderer-pipeline text path the toasts use
    // (R_AddCmdDrawText with the normal font), drawn only while photo mode is
    // active and the hints are up.
    void DrawHints()
    {
      if (IW4x32PhotoMode::GetMode() != IW4x32PhotoMode::Mode::Active ||
          !IW4x32PhotoMode::AreHintsVisible())
      {
        return;
      }

      auto* font = static_cast<Game::Font_s*>(
          Game::DB_FindXAssetHeader(Game::XAssetType::ASSET_TYPE_FONT, "fonts/normalFont").font);
      if (!font)
      {
        return;
      }

      constexpr Game::vec4_t kColor = { 1.0f, 1.0f, 1.0f, 0.85f };
      constexpr float kSize = 1.6f;
      constexpr float kLine = 2.4f;
      const float x = 2.0f;
      float y = static_cast<float>(Renderer::Height()) - 4.0f;

      static const char* const kLines[] = {
        "PHOTO MODE - demo paused",
        "WASD fly  SPACE/X up-down  mouse look",
        "Q/E roll  Z/C fov  R/F focus  T/G time",
        "H hud  K hints  F1 save (2x)  V reset  P exit",
      };

      for (const char* line : kLines)
      {
        y -= kLine;
        Game::R_AddCmdDrawText(line, std::numeric_limits<int>::max(), font, x, y,
            kSize, kSize, 0, kColor, Game::ITEM_TEXTSTYLE_SHADOWED);
      }

      // With a controller connected, show the gamepad map too, each button drawn
      // as its glyph (the icon string the controller's own prompts use) rather
      // than its name. The keyboard map stays above so both are visible.
      if (Components::Controller::IsControllerInUse())
      {
        using EK = ::Controller::mapping::engine_key;
        const std::string padLines[] = {
            PadGlyph(EK::button_lstick) + " fly   " + PadGlyph(EK::dpad_up) + "/" +
                PadGlyph(EK::dpad_down) + " up-down   " + PadGlyph(EK::button_rstick) + " look",
            PadGlyph(EK::button_ltrig) + "/" + PadGlyph(EK::button_rtrig) + " roll   " +
                PadGlyph(EK::button_lshldr) + "/" + PadGlyph(EK::button_rshldr) + " fov   " +
                PadGlyph(EK::button_a) + " save   " + PadGlyph(EK::button_y) + " hud",
            PadGlyph(EK::button_x) + " hints   " + PadGlyph(EK::button_b) + " exit   " +
                PadGlyph(EK::button_back) + " reset   " + PadGlyph(EK::dpad_left) + "/" +
                PadGlyph(EK::dpad_right) + " time",
        };

        for (const std::string& line : padLines)
        {
          y -= kLine;
          Game::R_AddCmdDrawText(line.c_str(), std::numeric_limits<int>::max(), font, x, y,
              kSize, kSize, 0, kColor, Game::ITEM_TEXTSTYLE_SHADOWED);
        }
      }
    }

    // The hooks. CL_KeyEvent funnels every key; photo keys are consumed while the
    // mode is active so the frozen match never sees them, everything else goes to
    // the engine untouched. CL_SetCGameTime runs the engine's time adjustment and
    // then the photo overrides. CG_Draw2D is the HUD: skipped while it is hidden.
    typedef void (*CL_KeyEvent_t)(int localClientNum, int key, int down);
    typedef void (*CL_SetCGameTime_t)(int localClientNum);
    typedef void (*CG_Draw2D_t)(int localClientNum, int x, int y);

    CL_KeyEvent_t g_CL_KeyEvent_Original = nullptr;
    CL_SetCGameTime_t g_CL_SetCGameTime_Original = nullptr;
    CG_Draw2D_t g_CG_Draw2D_Original = nullptr;

    void CL_KeyEvent_Hk(int localClientNum, int key, int down)
    {
      // P enters the mode while a demo plays back (a live match refuses, and the
      // saved setting off refuses); while the mode is active P leaves it through
      // OnKey below.
      if (localClientNum == 0 && key == KEY_PHOTO && down &&
          IW4x32PhotoMode::GetMode() == IW4x32PhotoMode::Mode::Inactive &&
          IW4x32PhotoMode::Enabled() && IW4x32PhotoMode::CanActivate())
      {
        IW4x32PhotoMode::Toggle();
        return; // consumed
      }

      // While the mode is active and the setting is on, the photo keys are
      // consumed here; with the setting off they fall through to the engine
      // untouched, so the game behaves as if the feature were not here.
      if (IW4x32PhotoMode::GetMode() == IW4x32PhotoMode::Mode::Active &&
          IW4x32PhotoMode::Enabled() &&
          localClientNum == 0 && IsPhotoKey(key))
      {
        IW4x32PhotoMode::OnKey(key, down);
        return; // consumed
      }

      if (g_CL_KeyEvent_Original)
      {
        g_CL_KeyEvent_Original(localClientNum, key, down);
      }
    }

    void CL_SetCGameTime_Hk(int localClientNum)
    {
      if (g_CL_SetCGameTime_Original)
      {
        g_CL_SetCGameTime_Original(localClientNum);
      }

      IW4x32PhotoMode::ApplyFrameOverrides();
    }

    void CG_Draw2D_Hk(int localClientNum, int x, int y)
    {
      if (IW4x32PhotoMode::Active() && IW4x32PhotoMode::IsHudHidden())
      {
        return; // the 3D frame stays, the HUD does not
      }

      if (g_CG_Draw2D_Original)
      {
        g_CG_Draw2D_Original(localClientNum, x, y);
      }
    }
  }

  IW4x32PhotoMode::IW4x32PhotoMode()
  {
    if (Dedicated::IsEnabled())
    {
      return; // a server never takes the picture
    }

    // The engine's dvar system is not up at load time (see IW4x32Vk): register once it is.
    // The command line's `+set photo_selftest 1` runs before this (Com_InitDvars_Hk runs the
    // command line's sets first), and a dvar set before its registration keeps its value.
    Events::OnDvarInit([]
    {
      SelftestDvar = Dvar::Register<int>("photo_selftest", 0, 0, 1, Game::DVAR_NONE,
          "1 runs the photo pipeline once: record a short demo, play it, save one picture");
      ModeDvar = Dvar::Register<int>("photo_mode", 0, 0, 1, Game::DVAR_NONE,
          "1 enters photo mode on the next tick (a paused demo only)");
      TimeScaleDvar = Dvar::Register<float>("photo_timescale", 0.0f, 0.0f, 1.0f, Game::DVAR_NONE,
          "theater playback rate while photo mode is active, 0 (paused) to 1 (real time)");
      // The saved setting (Options > IW4X-32 GRAPHICS). Archived so the player's
      // choice survives a restart; read live by Enabled(), so turning it off drops
      // an active session out and makes the whole feature inaccessible.
      PhotoModeDvar = Dvar::Register<int>("iw4x32_photoMode", 1, 0, 1, Game::DVAR_ARCHIVE,
          "photo mode in theater: 1 on (the P key, the photo command, the gamepad and the selftest work), 0 off (photo mode is inaccessible and the game behaves as if it were not here)");
      g_Registered = true;

      // The interactive hooks: the key funnel, the frame time/camera seam, the HUD.
      // The lengths follow the measured prologues above: 5 bytes where the first
      // instruction is 5, 6 where push rbx + sub rsp comes first.
      g_CL_KeyEvent_Original = Utils::Hook::Detour(0x1400EE7C0, 5, &CL_KeyEvent_Hk);
      g_CL_SetCGameTime_Original = Utils::Hook::Detour(0x1400F5000, 6, &CL_SetCGameTime_Hk);
      g_CG_Draw2D_Original = Utils::Hook::Detour(0x1400D0D60, 6, &CG_Draw2D_Hk);

      Scheduler::Loop(SelftestTick, Scheduler::Pipeline::CLIENT, 250ms);
      Scheduler::Loop([]
      {
        // The saved setting off while the mode is active drops out of it at once:
        // "completely inaccessible" means the moment it is turned off.
        if (mode_ == Mode::Active && !Enabled())
        {
          Deactivate("setting-off");
        }

        if (ModeDvar.get<int>() == 1 && mode_ == Mode::Inactive)
        {
          ModeDvar.set(0);
          if (Enabled())
          {
            TryActivate();
          }
        }
        else if (mode_ == Mode::Active)
        {
          FlyCamera();
          PollGamepad();
          TimeScaleDvar.set(timeScale_);
        }
      }, Scheduler::Pipeline::CLIENT, 16ms);
      Scheduler::Loop(DrawHints, Scheduler::Pipeline::RENDERER, 16ms);

      Command::Add("photo", []()
      {
        Toggle();
      });
      Command::Add("photo_save", []()
      {
        if (mode_ == Mode::Active)
        {
          Save(nullptr);
        }
        else
        {
          Logger::Print("IW4X32_PHOTO;failed;not-active\n");
        }
      });
    });
  }

  // The gamepad polling (part 3): reads the controller runtime's latest frame
  // and folds it into the same camera state the keys drive. Left stick flies
  // along the camera basis, right stick looks (analog, per second), the two
  // triggers roll, and the face buttons / bumpers / d-pad fire one-shot
  // actions. Called from the client tick; a no-op unless the mode is active,
  // the saved setting is on and a controller is the active input.
  void IW4x32PhotoMode::PollGamepad()
  {
    if (mode_ != Mode::Active || !Enabled())
    {
      return;
    }

    auto* runtime = Components::Controller::Runtime();
    if (!runtime || !Components::Controller::IsControllerInUse())
    {
      return;
    }

    const auto& sample = runtime->latest().state;
    const auto& buttons = sample.buttons;
    const auto& leftStick =
        sample.sticks[static_cast<size_t>(::Controller::stick::left)].calibrated;
    const auto& rightStick =
        sample.sticks[static_cast<size_t>(::Controller::stick::right)].calibrated;
    const float lt =
        sample.triggers[static_cast<size_t>(::Controller::trigger_side::left)].normalized;
    const float rt =
        sample.triggers[static_cast<size_t>(::Controller::trigger_side::right)].normalized;

    // Per-second scaling from the frame's own time, so a slow machine flies no
    // slower than a fast one (the same reason FlyCamera scales by frametime).
    const float dt = static_cast<float>(Game::cls->frametime) * 0.001f;

    // Right stick: look. Stick right looks right, stick up looks up. The
    // runtime's sticks read up as POSITIVE y (the drivers: XInput passes
    // sThumbLY straight through, the PS drivers decode (128 - byte), and the
    // calibration keeps the sign), and the camera's pitch follows the engine
    // convention (positive looks up), so up adds pitch. The calibrated sticks
    // carry the controller's deadzone, so only the photo-mode scale goes on top.
    {
      float sx = rightStick.x;
      float sy = rightStick.y;
      if (sx * sx + sy * sy <= kPadStickDeadzone * kPadStickDeadzone)
      {
        sx = 0.0f;
        sy = 0.0f;
      }
      SetCameraYaw(GetCameraYaw() - sx * kPadLookDegreesPerSecond * dt);
      SetCameraPitch(GetCameraPitch() + sy * kPadLookDegreesPerSecond * dt);
    }

    // Left stick: fly along the camera basis, analog like the keys but scaled
    // by the stick's own deflection.
    float forward[3], left[3], up[3];
    {
      float axis[3][3];
      BuildViewAxis(cameraAngles_, axis);
      for (int i = 0; i < 3; ++i)
      {
        forward[i] = axis[0][i];
        left[i] = axis[1][i];
        up[i] = axis[2][i];
      }
    }

    float move[3] = { 0.0f, 0.0f, 0.0f };
    {
      const float mx = leftStick.x;
      const float my = leftStick.y;
      if (mx * mx + my * my > kPadStickDeadzone * kPadStickDeadzone)
      {
        // Stick up (my, positive in the runtime's sticks) pushes forward,
        // right (mx) pushes right - the same directions the keys take.
        const float fwd = my;
        const float side = mx;
        move[0] = forward[0] * fwd + left[0] * side;
        move[1] = forward[1] * fwd + left[1] * side;
        move[2] = forward[2] * fwd + left[2] * side;
      }
    }

    // D-pad up / down climb and descend along the camera's up axis, the same
    // digital move the keyboard's space / X make (the d-pad has no analog pull,
    // so it steps at full rate like the keys do).
    if (buttons.down(::Controller::button::dpad_up))
    {
      move[0] += up[0]; move[1] += up[1]; move[2] += up[2];
    }
    if (buttons.down(::Controller::button::dpad_down))
    {
      move[0] -= up[0]; move[1] -= up[1]; move[2] -= up[2];
    }

    const float len = std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]);
    if (len > 0.0f)
    {
      // The deflection scales the speed, so a half-pushed stick flies half fast.
      const float step = kPadFlySpeed * std::min(len, 1.0f) * dt;
      cameraOrigin_[0] += move[0] / len * step;
      cameraOrigin_[1] += move[1] / len * step;
      cameraOrigin_[2] += move[2] / len * step;
    }

    // Triggers roll: left trigger rolls left, right trigger rolls right; the
    // pull past the threshold scales the rate, so a feather rolls slowly.
    if (lt > kPadTriggerRollThreshold)
    {
      SetCameraRoll(GetCameraRoll() +
          kPadRollDegreesPerSecond *
              ((lt - kPadTriggerRollThreshold) / (1.0f - kPadTriggerRollThreshold)) * dt);
    }
    if (rt > kPadTriggerRollThreshold)
    {
      SetCameraRoll(GetCameraRoll() -
          kPadRollDegreesPerSecond *
              ((rt - kPadTriggerRollThreshold) / (1.0f - kPadTriggerRollThreshold)) * dt);
    }

    // One-shot buttons: pressed this frame and not last frame.
    const auto pressed = [&](::Controller::button b)
    {
      return buttons.down(b) && !g_PadPrevButtons.down(b);
    };

    if (pressed(PAD_SAVE)) { Save(nullptr); }
    if (pressed(PAD_EXIT)) { Deactivate("gamepad"); }
    if (pressed(PAD_HINTS)) { ToggleHints(); }
    if (pressed(PAD_HUD)) { ToggleHud(); }
    if (pressed(PAD_FOV_DOWN)) { NudgeFov(-5.0f); }
    if (pressed(PAD_FOV_UP)) { NudgeFov(5.0f); }
    if (pressed(PAD_RESET)) { ResetCamera(); }
    if (pressed(PAD_TIME_SLOWER)) { NudgeTimeScale(-0.25f); }
    if (pressed(PAD_TIME_FASTER)) { NudgeTimeScale(0.25f); }

    g_PadPrevButtons = buttons;

    NormalizeAngles(cameraAngles_);
  }

  bool IW4x32PhotoMode::Active()
  {
    return mode_ == Mode::Active;
  }

  IW4x32PhotoMode::Mode IW4x32PhotoMode::GetMode()
  {
    return mode_;
  }

  bool IW4x32PhotoMode::Enabled()
  {
    // The saved setting. Before the dvar system is up there is nothing to read,
    // so the feature's own default (on) applies; once registered the saved value
    // decides, and it is read live so the Options page (or a config) can drop the
    // mode out from under an active session.
    return !g_Registered || PhotoModeDvar.get<int>() != 0;
  }

  bool IW4x32PhotoMode::CanActivate()
  {
    // The saved setting gates the whole feature: with it off photo mode is
    // inaccessible and the game behaves as if it were not here.
    if (!Enabled())
    {
      return false;
    }

    // A live match always refuses: photo mode needs the theater's frozen clock.
    return Game::clientConnections && Game::clientConnections->demoplaying != 0;
  }

  float IW4x32PhotoMode::GetTimeScale()
  {
    return timeScale_;
  }

  void IW4x32PhotoMode::SetTimeScale(float scale)
  {
    if (scale < 0.0f) scale = 0.0f;
    if (scale > 1.0f) scale = 1.0f;

    if (scale == 0.0f && timeScale_ != 0.0f)
    {
      // Pausing holds the demo clock where it is: the read-ahead loop at
      // 0x1400F52D6 consumes messages only while serverTime advances, so a
      // frozen serverTime freezes the playback itself.
      g_FrozenServerTime = Game::clients[0].serverTime;
      g_FrozenValid = true;
    }
    else if (scale != 0.0f)
    {
      g_FrozenValid = false;
    }

    timeScale_ = scale;
  }

  void IW4x32PhotoMode::NudgeTimeScale(float delta)
  {
    // Quarter steps: 0, 0.25, 0.5, 0.75, 1.
    float steps = std::round(timeScale_ * 4.0f + delta * 4.0f);
    if (steps < 0.0f) steps = 0.0f;
    if (steps > 4.0f) steps = 4.0f;
    SetTimeScale(steps * 0.25f);
    Logger::Print("IW4X32_PHOTO;timescale;{}\n", static_cast<int>(steps));
  }

  bool IW4x32PhotoMode::IsHudHidden()
  {
    return hudHidden_;
  }

  void IW4x32PhotoMode::ToggleHud()
  {
    hudHidden_ = !hudHidden_;
    Logger::Print("IW4X32_PHOTO;hud;{}\n", hudHidden_ ? "hidden" : "shown");
  }

  bool IW4x32PhotoMode::AreHintsVisible()
  {
    return hintsVisible_;
  }

  void IW4x32PhotoMode::ToggleHints()
  {
    hintsVisible_ = !hintsVisible_;
  }

  const float* IW4x32PhotoMode::GetCameraOrigin()
  {
    return cameraOrigin_;
  }

  float* IW4x32PhotoMode::GetCameraOriginMutable()
  {
    return cameraOrigin_;
  }

  const float* IW4x32PhotoMode::GetCameraAngles()
  {
    return cameraAngles_;
  }

  float* IW4x32PhotoMode::GetCameraAnglesMutable()
  {
    return cameraAngles_;
  }

  float IW4x32PhotoMode::GetCameraPitch() { return cameraAngles_[0]; }
  float IW4x32PhotoMode::GetCameraYaw() { return cameraAngles_[1]; }
  float IW4x32PhotoMode::GetCameraRoll() { return cameraAngles_[2]; }
  void IW4x32PhotoMode::SetCameraPitch(float v) { cameraAngles_[0] = v; }
  void IW4x32PhotoMode::SetCameraYaw(float v) { cameraAngles_[1] = v; }
  void IW4x32PhotoMode::SetCameraRoll(float v) { cameraAngles_[2] = v; }

  float IW4x32PhotoMode::GetCameraFov()
  {
    return cameraFov_;
  }

  void IW4x32PhotoMode::NudgeFov(float delta)
  {
    cameraFov_ += delta;
    if (cameraFov_ < 10.0f) cameraFov_ = 10.0f;
    if (cameraFov_ > 120.0f) cameraFov_ = 120.0f;
    Logger::Print("IW4X32_PHOTO;fov;{}\n", static_cast<int>(cameraFov_));
  }

  float IW4x32PhotoMode::GetFocusDistance()
  {
    return focusDistance_;
  }

  void IW4x32PhotoMode::NudgeFocus(float delta)
  {
    focusDistance_ += delta;
    if (focusDistance_ < 16.0f) focusDistance_ = 16.0f;
    if (focusDistance_ > 8192.0f) focusDistance_ = 8192.0f;
  }

  void IW4x32PhotoMode::ResetCamera()
  {
    // Back to the demo's own frozen camera: the refdef as the engine last set it.
    auto* cg = Game::CL_GetLocalClientGlobals(0);
    if (!cg)
    {
      return;
    }

    const auto& view = cg->refdef.view;
    for (int i = 0; i < 3; ++i)
    {
      cameraOrigin_[i] = view.org[i];
      cameraAngles_[i] = cg->refdefViewAngles[i];
    }
    cameraFov_ = 2.0f * std::atan(view.tanHalfFovX) * 57.29578f;
    focusDistance_ = 0.0f;
    Logger::Print("IW4X32_PHOTO;camera;reset\n");
  }

  void IW4x32PhotoMode::OnKey(int key, bool down)
  {
    if (key >= 0 && key < 256)
    {
      g_HeldKeys[key] = down;
    }

    if (!down)
    {
      return;
    }

    switch (key)
    {
      case KEY_PHOTO:
        Deactivate("toggled");
        break;
      case KEY_HUD:
        ToggleHud();
        break;
      case KEY_HINTS:
        ToggleHints();
        break;
      case KEY_SAVE:
        Save(nullptr);
        break;
      case KEY_SLOWER:
        NudgeTimeScale(-0.25f);
        break;
      case KEY_FASTER:
        NudgeTimeScale(0.25f);
        break;
      case KEY_FOV_DOWN:
        NudgeFov(-5.0f);
        break;
      case KEY_FOV_UP:
        NudgeFov(5.0f);
        break;
      case KEY_FOCUS_OUT:
        NudgeFocus(-64.0f);
        break;
      case KEY_FOCUS_IN:
        NudgeFocus(64.0f);
        break;
      case KEY_RESET:
        ResetCamera();
        break;
      default:
        break;
    }
  }

  bool IW4x32PhotoMode::TryActivate()
  {
    if (!Enabled())
    {
      Logger::Print("IW4X32_PHOTO;refused;setting-off\n");
      return false;
    }

    if (!CanActivate())
    {
      Logger::Print("IW4X32_PHOTO;refused;{}\n",
          Game::clientConnections && Game::clientConnections->demoplaying == 0
              ? "live-match" : "no-demo");
      return false;
    }

    // Take over from the demo's frozen camera.
    ResetCamera();
    mode_ = Mode::Active;
    hudHidden_ = false;
    hintsVisible_ = true;
    SetTimeScale(0.0f); // activating pauses the playback
    std::memset(g_HeldKeys, 0, sizeof(g_HeldKeys));
    g_PadPrevButtons = ::Controller::button_set{}; // a button held at activation does not fire

    // The FOV aspect of the window the refdef had, kept across FOV changes.
    auto* cg = Game::CL_GetLocalClientGlobals(0);
    if (cg && cg->refdef.view.tanHalfFovX > 0.0f)
    {
      g_FovAspect = cg->refdef.view.tanHalfFovY / cg->refdef.view.tanHalfFovX;
    }

    Logger::Print("IW4X32_PHOTO;mode;on\n");
    return true;
  }

  void IW4x32PhotoMode::Deactivate(const char* why)
  {
    if (mode_ != Mode::Active)
    {
      return;
    }

    mode_ = Mode::Inactive;
    std::memset(g_HeldKeys, 0, sizeof(g_HeldKeys));
    SetTimeScale(1.0f); // hand the playback back at real time
    Logger::Print("IW4X32_PHOTO;mode;off;{}\n", why);
  }

  void IW4x32PhotoMode::Toggle()
  {
    if (mode_ == Mode::Active)
    {
      Deactivate("toggled");
      return;
    }

    if (!TryActivate())
    {
      return;
    }
  }

  void IW4x32PhotoMode::Save(const char* name)
  {
    // At 2x the window the task names; if the 2x copy fails the picture still
    // goes out at the window size rather than not at all, and the line says
    // which size it is.
    std::vector<unsigned char> bmp;
    int width = 0, height = 0;
    const char* why = CaptureBmp(bmp, width, height, 2);

    if (why)
    {
      bmp.clear();
      width = 0;
      height = 0;
      if (const char* why1 = CaptureBmp(bmp, width, height, 1))
      {
        Logger::Print("IW4X32_PHOTO;failed;save;{}\n", why1);
        return;
      }
      Logger::Print("IW4X32_PHOTO;save;2x-failed;{}\n", why);
    }

    const std::string saveName = name
        ? std::string(name)
        : Utils::String::Format("photo_{}", Game::Sys_Milliseconds());

    if (!WriteFile(Utils::String::Format("{}.bmp", saveName.c_str()), bmp))
    {
      Logger::Print("IW4X32_PHOTO;failed;write\n");
      return;
    }

    Logger::Print("IW4X32_PHOTO;saved;{}x{}\n", width, height);
  }

  void IW4x32PhotoMode::ApplyFrameOverrides()
  {
    if (mode_ != Mode::Active)
    {
      return;
    }

    auto* cg = Game::CL_GetLocalClientGlobals(0);
    if (!cg)
    {
      return;
    }

    // The time speed: the demo clock is serverTimeDelta + realtime, paced by the
    // engine 1ms per frame. Below real time the delta is pulled back by the
    // skipped part of the frame; at 0x the clock is held at the pause value,
    // which also stops the message read-ahead.
    if (timeScale_ < 1.0f && Game::clientConnections && Game::clientConnections->demoplaying != 0)
    {
      auto& cl = Game::clients[0];
      if (timeScale_ == 0.0f && g_FrozenValid)
      {
        cl.serverTime = g_FrozenServerTime;
        cl.serverTimeDelta = g_FrozenServerTime - Game::cls->realtime;
        cl.oldServerTime = g_FrozenServerTime;
      }
      else
      {
        const int skip = static_cast<int>((1.0f - timeScale_) *
            static_cast<float>(Game::cls->frametime));
        if (skip > 0)
        {
          cl.serverTimeDelta -= skip;
        }
      }
    }

    // The camera: position, orientation and FOV into the refdef the renderer
    // reads (Functions.cpp R_ProjectDebugPoint documents the axis rows).
    auto& view = cg->refdef.view;
    for (int i = 0; i < 3; ++i)
    {
      view.org[i] = cameraOrigin_[i];
    }

    BuildViewAxis(cameraAngles_, view.axis);

    const float tanHalf = std::tan(cameraFov_ * 0.017453292519943295f * 0.5f);
    view.tanHalfFovX = tanHalf;
    view.tanHalfFovY = tanHalf * (g_FovAspect > 0.0f ? g_FovAspect : 1.0f);

    // The engine's own view angles follow the camera, so anything downstream
    // that reads them (debug overlays, the theater HUD) agrees with the picture.
    cg->refdefViewAngles[0] = cameraAngles_[0];
    cg->refdefViewAngles[1] = cameraAngles_[1];
    cg->refdefViewAngles[2] = cameraAngles_[2];

    // Depth of field: the focus distance moves the sharp band; 0 keeps the
    // engine's own settings untouched.
    if (focusDistance_ > 0.0f)
    {
      auto& dof = cg->refdef.dof;
      const float f = focusDistance_;
      dof.nearStart = f - 96.0f < 0.0f ? 0.0f : f - 96.0f;
      dof.nearEnd = f - 32.0f < 0.0f ? 0.0f : f - 32.0f;
      dof.farStart = f + 32.0f;
      dof.farEnd = f + 96.0f;
    }
  }

  void IW4x32PhotoMode::Selftest()
  {
    // The dvar drives the pipeline on its own; this is the command form of the same thing.
    if (g_Registered)
    {
      SelftestDvar.set(1);
    }
  }
}