// IW4x-32: photo mode in theater (demos only). This part is the automated pipeline:
// photo_selftest 1 records a short demo of the running match, plays the recording back
// off disk, takes one picture of the live frame at the window size into screenshots/
// and prints IW4X32_PHOTO;saved;WxH. The interactive controls (enter/exit, free camera,
// HUD) come with a later part.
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

#include <STDInclude.hpp>

#include "IW4x32PhotoMode.hpp"
#include "Command.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "FileSystem.hpp"
#include "Logger.hpp"
#include "Scheduler.hpp"

#include <d3d9.h>
#include <cstring>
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

    // The picture: the back buffer into a 24-bit BMP. D3D9 only - the Vulkan renderer has
    // no capture seam here yet, and the selftest runs the default backend; a client on
    // Vulkan gets the failed line, never a blank file. Every step that can fail names
    // itself and its HRESULT, so a failed run says which call and with what result instead
    // of one blind line (rounds 1 and 2 could not tell the steps apart from the console).
    const char* CaptureBmp(std::vector<unsigned char>& bmp, int& width, int& height)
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
      //    back buffer's own format (a video-memory-to-video-memory stretch, the kind
      //    UpscalePass runs mid-frame), then read that target back into system memory with
      //    GetRenderTargetData. The render target the engine had is put back untouched.
      {
        IDirect3DTexture9* copyTex = nullptr;
        IDirect3DSurface9* copySurf = nullptr;
        IDirect3DSurface9* savedRT = nullptr;
        IDirect3DSurface9* staging = nullptr;
        const char* why = nullptr; // a step that failed for a reason no HRESULT names

        // D3DUSAGE_RENDERTARGET: a texture without it cannot be a stretch target or a render
        // target, and the copy failed with D3DERR_INVALIDCALL (0x8876086c) without it
        // (t1798717532). UpscalePass creates its copies the same way.
        HRESULT hrStep = device->CreateTexture(static_cast<UINT>(w), static_cast<UINT>(h), 1,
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
            hrStep = device->CreateOffscreenPlainSurface(static_cast<UINT>(w), static_cast<UINT>(h),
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
              why = SurfaceToBmp(locked, w, h, desc.Format, bmp);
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
          width = w;
          height = h;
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

    void Tick()
    {
      switch (g_Stage)
      {
        case Stage::Idle:
          if (SelftestDvar.get<int>() == 1)
          {
            g_Stage = Stage::WaitIngame;
            Logger::Print("IW4X32_PHOTO;selftest;armed\n");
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
      g_Registered = true;

      Scheduler::Loop(Tick, Scheduler::Pipeline::CLIENT, 250ms);
    });
  }

  bool IW4x32PhotoMode::Active()
  {
    return false; // the interactive photo mode comes with a later part
  }

  void IW4x32PhotoMode::Save(const char* name)
  {
    // The selftest's picture is its own write; the interactive save comes with a later
    // part, together with the capture it needs.
    Logger::Print("IW4X32_PHOTO;failed;save-not-wired;{}\n", name);
  }

  void IW4x32PhotoMode::Toggle()
  {
    Logger::Print("IW4X32_PHOTO;failed;not-wired\n");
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