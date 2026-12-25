#include "UpscalePass.hpp"
#include "Upscale.hpp"
#include "IW4x32Vk.hpp"
#include "Dedicated.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Command.hpp"
#include "Logger.hpp"
#include "Renderer.hpp"
#include "Scheduler.hpp"

#include "UpscaleShaders/Fsr1Shaders.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <intrin.h>
#include <cstring>
#include <limits>

extern "C" void UpscalePass_PresentStub();
extern "C" int vkrender_answered(void); // 1: our Vulkan renderer draws the game

// The Vulkan renderer's own FSR 1 (iw4x32/vkrender/src/backend/vk_target.h), declared as the C it is.
struct iw4x32_fsr1_con
{
  unsigned int easu[16];
  unsigned int rcas[4];
};
extern "C" void vk_target_set_fsr1_policy(int (*policy)(iw4x32_fsr1_con*, unsigned int, unsigned int, unsigned int, unsigned int));

namespace Components
{
  namespace
  {
    // The engine's own addresses (iw4x_x64.exe r5510 layout, the one Game/Functions.cpp names).
    //   R_Set2D: `cmp [rcx+0x16E0], 2` is its first test - 2 is the 2D view mode it switches to.
    //   r_scaleViewport: the dvar_t* written by its Dvar_RegisterFloat at 0x14002EB7D. The backend
    //   copies dvar->current (+0x10, the same offset the engine reads) into its per-frame scale at
    //   0x14004FA6F, so a value written here is the one the next frame draws with.
    constexpr uintptr_t R_SET_2D = 0x1400670A0;
    constexpr size_t R_SET_2D_PROLOGUE = 10; // mov rax, rsp (3) + sub rsp, 0xB8 (7): no rip-relative byte
    constexpr uintptr_t R_SCALE_VIEWPORT_DVAR = 0x148CC4890;
    constexpr size_t DVAR_CURRENT = 0x10;
    constexpr size_t SOURCE_VIEW_MODE = 0x16E0; // GfxCmdBufSourceState: 2 = 2D
    constexpr int VIEW_MODE_2D = 2;

    // On our Vulkan renderer both directions of r_renderScale are the same thing: the engine renders its
    // whole frame at that size and the renderer scales it onto the window (FSR 1 or linear). None of the
    // Direct3D 9 passes below run there.
    bool OnVulkan() { return vkrender_answered() == 1; }

    bool Enlarges(const Upscale::Mode mode) { return mode == Upscale::MODE_BILINEAR || mode == Upscale::MODE_FSR1; }

    int Fsr1Policy(iw4x32_fsr1_con* con, unsigned int inW, unsigned int inH, unsigned int outW, unsigned int outH)
    {
      if (Upscale::SceneMode() != Upscale::MODE_FSR1) return 0;
      float easu[4][4];
      const auto iw = static_cast<float>(inW), ih = static_cast<float>(inH);
      Upscale::EasuCon(easu, iw, ih, iw, ih, static_cast<float>(outW), static_cast<float>(outH));
      std::memcpy(con->easu, easu, sizeof(con->easu));
      Upscale::RcasCon(con->rcas, Upscale::RcasSharpness());
      return 1;
    }

    using R_Set2D_t = void(void* source);
    R_Set2D_t* R_Set2D_Original = nullptr;

    // What the render thread hands the main thread for the marker line. Counted where the pass ran.
    std::atomic<int> passes{0};
    std::atomic<int> lastMode{Upscale::MODE_OFF};
    std::atomic<int> sceneW{0}, sceneH{0}, outW{0}, outH{0};
    std::atomic<int> refused{0}; // a transition we saw but could not upscale (the log says why, once)
    std::atomic<int> backendFrame{0};
    D3DVIEWPORT9 pendingVp{}; // render thread only
    bool pending = false;

    // GPU objects. D3DPOOL_DEFAULT: released before a device reset, made again on the next pass.
    struct Gpu
    {
      IDirect3DDevice9* device = nullptr;
      IDirect3DVertexShader9* vs = nullptr;
      IDirect3DPixelShader9* easu = nullptr;
      IDirect3DPixelShader9* rcas = nullptr;
      IDirect3DPixelShader9* bilinear = nullptr;
      IDirect3DStateBlock9* saved = nullptr;
      IDirect3DTexture9* scene = nullptr; // the scaled view, copied out of the frame
      IDirect3DTexture9* full = nullptr;  // EASU's output, RCAS' input
      IDirect3DTexture9* ssaaFrame = nullptr; // supersampling: the resolved big frame, the downsample's source
      UINT sceneW = 0, sceneH = 0, fullW = 0, fullH = 0, ssaaW = 0, ssaaH = 0;
      D3DFORMAT format = D3DFMT_UNKNOWN;
      bool broken = false; // a creation failed: stop trying until the device changes
    } gpu;

    template <typename T> void Drop(T*& p)
    {
      if (p)
      {
        p->Release();
        p = nullptr;
      }
    }

    void ReleaseAll()
    {
      Drop(gpu.vs);
      Drop(gpu.easu);
      Drop(gpu.rcas);
      Drop(gpu.bilinear);
      Drop(gpu.saved);
      Drop(gpu.scene);
      Drop(gpu.full);
      Drop(gpu.ssaaFrame);
      gpu.sceneW = gpu.sceneH = gpu.fullW = gpu.fullH = gpu.ssaaW = gpu.ssaaH = 0;
      gpu.format = D3DFMT_UNKNOWN;
      gpu.device = nullptr;
      gpu.broken = false;
    }

    void Refuse(const char* why)
    {
      // The render thread does not print (Com_Printf is the main thread's); one reason is kept and the
      // main thread's loop says it once.
      static std::atomic<const char*> reason{nullptr};
      if (refused.fetch_add(1) == 0)
      {
        reason = why;
        Scheduler::Once([]
        {
          Logger::Print("IW4X32_UPSCALE;refused;{}\n", reason.load() ? reason.load() : "?");
        }, Scheduler::Pipeline::MAIN);
      }
    }

    bool EnsureTexture(IDirect3DDevice9* device, IDirect3DTexture9*& tex, UINT& w, UINT& h, UINT wantW, UINT wantH, D3DFORMAT format)
    {
      if (tex && w == wantW && h == wantH && gpu.format == format) return true;
      Drop(tex);
      if (FAILED(device->CreateTexture(wantW, wantH, 1, D3DUSAGE_RENDERTARGET, format, D3DPOOL_DEFAULT, &tex, nullptr)))
      {
        tex = nullptr;
        return false;
      }
      w = wantW;
      h = wantH;
      return true;
    }

    bool EnsureShaders(IDirect3DDevice9* device)
    {
      if (gpu.vs && gpu.easu && gpu.rcas && gpu.bilinear && gpu.saved) return true;
      return SUCCEEDED(device->CreateVertexShader(Fsr1Shaders::Fsr1FullscreenVS, &gpu.vs))
          && SUCCEEDED(device->CreatePixelShader(Fsr1Shaders::Fsr1EasuPS, &gpu.easu))
          && SUCCEEDED(device->CreatePixelShader(Fsr1Shaders::Fsr1RcasPS, &gpu.rcas))
          && SUCCEEDED(device->CreatePixelShader(Fsr1Shaders::Fsr1BilinearPS, &gpu.bilinear))
          && SUCCEEDED(device->CreateStateBlock(D3DSBT_ALL, &gpu.saved));
    }

    // One full-screen quad over the current viewport: clip-space position + the destination's uv.
    void DrawQuad(IDirect3DDevice9* device, float vpW, float vpH)
    {
      struct V { float x, y, z, u, v; };
      const V quad[4] = {{-1.f, 1.f, 0.f, 0.f, 0.f}, {1.f, 1.f, 0.f, 1.f, 0.f}, {-1.f, -1.f, 0.f, 0.f, 1.f}, {1.f, -1.f, 0.f, 1.f, 1.f}};
      const float half[4] = {-1.f / vpW, 1.f / vpH, 0.f, 0.f};
      device->SetVertexShaderConstantF(0, half, 1);
      device->SetFVF(D3DFVF_XYZ | D3DFVF_TEX1);
      device->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, quad, sizeof(V));
    }

    void PassStates(IDirect3DDevice9* device)
    {
      device->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
      device->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_STENCILENABLE, FALSE);
      device->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
      device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
      device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
      device->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
      device->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
      device->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
      device->SetRenderState(D3DRS_FOGENABLE, FALSE);
      for (DWORD s = 0; s < 2; ++s)
      {
        device->SetSamplerState(s, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        device->SetSamplerState(s, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        device->SetSamplerState(s, D3DSAMP_MINFILTER, s == 0 ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        device->SetSamplerState(s, D3DSAMP_MAGFILTER, s == 0 ? D3DTEXF_POINT : D3DTEXF_LINEAR);
        device->SetSamplerState(s, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        device->SetSamplerState(s, D3DSAMP_SRGBTEXTURE, FALSE);
      }
    }

    // The scaled view in `vp` goes back to the rect it was scaled from (the engine shrinks a view about
    // its centre, so the rect is vp grown by 1/scale about vp's centre), clamped to the target.
    bool RunPass(IDirect3DDevice9* device, const D3DVIEWPORT9& vp, float scale, Upscale::Mode mode)
    {
      IDirect3DSurface9* target = nullptr;
      if (FAILED(device->GetRenderTarget(0, &target)) || !target) return false;

      D3DSURFACE_DESC desc{};
      target->GetDesc(&desc);

      const float cx = vp.X + vp.Width * 0.5f, cy = vp.Y + vp.Height * 0.5f;
      const float fw = vp.Width / scale, fh = vp.Height / scale;
      RECT out{static_cast<LONG>(cx - fw * 0.5f + 0.5f), static_cast<LONG>(cy - fh * 0.5f + 0.5f),
               static_cast<LONG>(cx + fw * 0.5f + 0.5f), static_cast<LONG>(cy + fh * 0.5f + 0.5f)};
      // The scaled size is a rounded int, so 1/scale can land a pixel short of the edge (857/0.67 =
      // 1279.1 on a 1280 target): within 2 pixels of the target's edge counts as the edge.
      if (out.left <= 2) out.left = 0;
      if (out.top <= 2) out.top = 0;
      if (out.right >= static_cast<LONG>(desc.Width) - 2) out.right = static_cast<LONG>(desc.Width);
      if (out.bottom >= static_cast<LONG>(desc.Height) - 2) out.bottom = static_cast<LONG>(desc.Height);
      out.left = std::max<LONG>(out.left, 0);
      out.top = std::max<LONG>(out.top, 0);
      out.right = std::min<LONG>(out.right, static_cast<LONG>(desc.Width));
      out.bottom = std::min<LONG>(out.bottom, static_cast<LONG>(desc.Height));
      const RECT in{static_cast<LONG>(vp.X), static_cast<LONG>(vp.Y), static_cast<LONG>(vp.X + vp.Width), static_cast<LONG>(vp.Y + vp.Height)};
      const UINT ow = static_cast<UINT>(out.right - out.left), oh = static_cast<UINT>(out.bottom - out.top);

      bool ok = false;
      if (ow > vp.Width && oh > vp.Height)
      {
        if (gpu.format != desc.Format)
        {
          Drop(gpu.scene);
          Drop(gpu.full);
        }

        if (!EnsureTexture(device, gpu.scene, gpu.sceneW, gpu.sceneH, vp.Width, vp.Height, desc.Format))
        {
          Refuse("could not create the scene texture");
        }
        else
        {
          gpu.format = desc.Format;
          IDirect3DSurface9* sceneSurf = nullptr;
          gpu.scene->GetSurfaceLevel(0, &sceneSurf);
          ok = SUCCEEDED(device->StretchRect(target, &in, sceneSurf, nullptr, D3DTEXF_NONE));

          if (ok && mode == Upscale::MODE_FSR1)
          {
            ok = EnsureShaders(device) && EnsureTexture(device, gpu.full, gpu.fullW, gpu.fullH, ow, oh, desc.Format);
            if (!ok)
            {
              gpu.broken = true;
              Refuse("could not create the FSR 1 shaders or textures");
            }
            else
            {
              gpu.saved->Capture();
              PassStates(device);
              device->SetVertexShader(gpu.vs);

              // EASU: scene (vp size) -> full (ow x oh).
              float easu[4][4];
              Upscale::EasuCon(easu, static_cast<float>(vp.Width), static_cast<float>(vp.Height),
                               static_cast<float>(gpu.sceneW), static_cast<float>(gpu.sceneH), static_cast<float>(ow), static_cast<float>(oh));
              const float c0[4] = {1.f / gpu.sceneW, 1.f / gpu.sceneH, 0.f, 0.f};
              const float c1[4] = {static_cast<float>(gpu.sceneW), static_cast<float>(gpu.sceneH), 0.f, 0.f};
              const float c2[4] = {static_cast<float>(ow), static_cast<float>(oh), 0.f, 0.f};
              IDirect3DSurface9* fullSurf = nullptr;
              gpu.full->GetSurfaceLevel(0, &fullSurf);
              device->SetRenderTarget(0, fullSurf);
              const D3DVIEWPORT9 fullVp{0, 0, ow, oh, 0.f, 1.f};
              device->SetViewport(&fullVp);
              device->SetPixelShader(gpu.easu);
              device->SetTexture(0, gpu.scene);
              device->SetPixelShaderConstantF(0, c0, 1);
              device->SetPixelShaderConstantF(1, c1, 1);
              device->SetPixelShaderConstantF(2, c2, 1);
              device->SetPixelShaderConstantF(4, &easu[0][0], 4);
              DrawQuad(device, static_cast<float>(ow), static_cast<float>(oh));

              // RCAS: full -> the frame, in the rect the view would have had.
              unsigned int rcasBits[4];
              Upscale::RcasCon(rcasBits, Upscale::RcasSharpness());
              float rcas[4];
              std::memcpy(rcas, rcasBits, sizeof(rcas)); // .x is exp2(-sharpness) as a float's bits
              const float r0[4] = {1.f / ow, 1.f / oh, 0.f, 0.f};
              device->SetRenderTarget(0, target);
              const D3DVIEWPORT9 outVp{static_cast<DWORD>(out.left), static_cast<DWORD>(out.top), ow, oh, 0.f, 1.f};
              device->SetViewport(&outVp);
              device->SetPixelShader(gpu.rcas);
              device->SetTexture(0, gpu.full);
              device->SetPixelShaderConstantF(0, r0, 1);
              device->SetPixelShaderConstantF(1, c2, 1);
              device->SetPixelShaderConstantF(2, c2, 1);
              device->SetPixelShaderConstantF(3, rcas, 1);
              DrawQuad(device, static_cast<float>(ow), static_cast<float>(oh));

              Drop(fullSurf);
              gpu.saved->Apply(); // the engine's state cache is true again (render target set back above)
            }
          }
          else if (ok)
          {
            // Bilinear is a draw, not a StretchRect: the frame may be multisampled, and D3D9 refuses a
            // stretch into a multisampled surface.
            ok = EnsureShaders(device);
            if (!ok)
            {
              gpu.broken = true;
              Refuse("could not create the bilinear shaders");
            }
            else
            {
              gpu.saved->Capture();
              PassStates(device);
              device->SetVertexShader(gpu.vs);
              const D3DVIEWPORT9 outVp{static_cast<DWORD>(out.left), static_cast<DWORD>(out.top), ow, oh, 0.f, 1.f};
              device->SetViewport(&outVp);
              device->SetPixelShader(gpu.bilinear);
              device->SetTexture(1, gpu.scene);
              DrawQuad(device, static_cast<float>(ow), static_cast<float>(oh));
              gpu.saved->Apply();
            }
          }
          Drop(sceneSurf);
        }
      }

      static std::atomic<bool> told{false};
      if (!told.exchange(true))
      {
        IDirect3DSurface9* back = nullptr;
        device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
        static char line[256];
        std::snprintf(line, sizeof(line), "IW4X32_UPSCALE;first;vp %lux%lu+%lu+%lu;target %ux%u fmt %d ms %d%s;out %ux%u+%ld+%ld;%s",
                      vp.Width, vp.Height, vp.X, vp.Y, desc.Width, desc.Height, static_cast<int>(desc.Format), static_cast<int>(desc.MultiSampleType),
                      back == target ? " (backbuffer)" : " (not the backbuffer)", ow, oh, out.left, out.top, ok ? "ok" : "failed");
        Drop(back);
        Scheduler::Once([] { Logger::Print("{}\n", line); }, Scheduler::Pipeline::MAIN);
      }

      if (ok)
      {
        sceneW = static_cast<int>(vp.Width);
        sceneH = static_cast<int>(vp.Height);
        outW = static_cast<int>(ow);
        outH = static_cast<int>(oh);
        ++passes;
      }

      Drop(target);
      return ok;
    }

    // The backend's own order in a frame (RX 9070 trace, 2026-12-10, mp_rust): the 3D view is drawn at
    // the scaled, centred rect; its first switch to 2D comes from 0x140054F93 with that rect still the
    // viewport (on the float depth target); the post effects (bloom: 320x180 downsamples, then full-frame
    // composites from 0x1400487CE) follow; the HUD and menus begin with the switch from 0x14004F971 on
    // the backbuffer. So the scaled rect is remembered when it is seen, and upscaled ONCE, at that last
    // switch - after the post effects (which already follow the scaled rect) and before any 2D.
    constexpr uintptr_t HUD_BEGINS = 0x14004F971;

    void R_Set2D_Hk(void* source)
    {
      const int viewMode = *reinterpret_cast<int*>(static_cast<char*>(source) + SOURCE_VIEW_MODE);
      const auto mode = Upscale::SceneMode();
      const float scale = Upscale::SceneScale();
      IDirect3DDevice9* device = *Game::dx_ptr;

      if (device && scale < 1.0f && mode != Upscale::MODE_OFF && !OnVulkan())
      {
        if (gpu.device != device)
        {
          ReleaseAll();
          gpu.device = device;
        }

        D3DVIEWPORT9 vp{};
        device->GetViewport(&vp);
        IDirect3DSurface9* t = nullptr;
        D3DSURFACE_DESC d{};
        if (SUCCEEDED(device->GetRenderTarget(0, &t)) && t)
        {
          t->GetDesc(&d);
          t->Release();
        }

        if (viewMode != VIEW_MODE_2D && vp.Width < d.Width && vp.Height < d.Height)
        {
          pendingVp = vp; // a 3D view drawn small: what the HUD switch below brings back to size
          pending = true;
        }
        else if (pending && reinterpret_cast<uintptr_t>(_ReturnAddress()) == HUD_BEGINS)
        {
          pending = false;
          if (mode != Upscale::MODE_BILINEAR && mode != Upscale::MODE_FSR1)
          {
            Refuse("this mode has no D3D9 pass (bilinear and fsr1 do)");
          }
          else if (!gpu.broken)
          {
            RunPass(device, pendingVp, scale, mode);
          }
        }
      }

      R_Set2D_Original(source);
    }

    float* ScaleViewport()
    {
      auto* dvar = *reinterpret_cast<char**>(R_SCALE_VIEWPORT_DVAR);
      return dvar ? reinterpret_cast<float*>(dvar + DVAR_CURRENT) : nullptr;
    }

    // ---- Supersampling (r_renderScale above 1) -------------------------------------------------------
    //   R_SetWndParms 0x1400322B0: fills GfxWindowParms from r_displayMode / r_mode / the monitor; its one
    //   call is in Vid_CreateWindow (0x140032795). R_CreateDevice (0x140031D70) builds the backbuffer from
    //   displayWidth/Height and copies the sizes into vidConfig; the device reset (0x140033520) rebuilds
    //   its parameters from the sizes stored at creation, so one scaled answer here holds through resets.
    //   RB_SwapBuffers presents with `call [rax+0x18]` (IDirect3DSwapChain9::Present, all arguments 0) on
    //   the window's swap chain at 0x148CC7FD8 + 0x18 * window; 0x14004FD2F..0x14004FD41 is that load and
    //   call, replaced by UpscalePass_PresentStub (UpscalePass.asm).
    constexpr uintptr_t R_SET_WND_PARMS = 0x1400322B0;
    constexpr uintptr_t R_SET_WND_PARMS_CALL = 0x140032795;
    constexpr uintptr_t SWAP_PRESENT = 0x14004FD2F;
    constexpr int SSAA_MAX_SIDE = 16384; // D3D9 / Vulkan 2D image limit on every GPU this runs on

    struct Ssaa
    {
      bool on = false;            // decided at window creation (latched until the next vid_restart)
      float scale = 1.0f;
      int outW = 0, outH = 0;     // the window's client size: what the player sees
      int bigW = 0, bigH = 0;     // what the engine renders
      std::atomic<bool> drawn{false};     // this frame's downsample ran: Present shows only its rect
      std::atomic<bool> rectRefused{false};
    } ssaa;
    std::atomic<int> ssaaPasses{0};

    // r_windowSize "WxH": the borderless window's size instead of the whole monitor. Wine's Wayland driver
    // reports a monitor in its pixels (3840x2160) but places windows in the desktop's scaled layout (GNOME
    // 125% = 3072x1728), so the monitor-sized borderless window spilled onto the next monitors, and r_mode
    // cannot ask for 3072x1728 because the adapter lists no such mode (RX 9070 PC, 2026-12-11).
    Dvar::Var WindowSizeDvar;
    const char* ssaaRefusal = nullptr;    // why it is off although r_renderScale asked for it (said once)

    void R_SetWndParms_Hk(Game::GfxWindowParms* parms)
    {
      Utils::Hook::Call<void(Game::GfxWindowParms*)>(R_SET_WND_PARMS)(parms);

      if (parms->displayMode == 1 && WindowSizeDvar.get<Game::dvar_t*>())
      {
        int w = 0, h = 0;
        const char* size = WindowSizeDvar.get<const char*>();
        if (size && std::sscanf(size, "%dx%d", &w, &h) == 2 && w >= 640 && h >= 480 && w <= SSAA_MAX_SIDE && h <= SSAA_MAX_SIDE)
        {
          parms->sceneWidth = parms->displayWidth = w;
          parms->sceneHeight = parms->displayHeight = h;
        }
      }

      ssaa.on = false;
      ssaa.scale = 1.0f;
      if (!Upscale::RenderScale.get<Game::dvar_t*>()) return;
      float scale = Upscale::SceneScale();
      const bool smaller = scale < 1.0f - 1e-3f && IW4x32Vk::Vulkan() && Enlarges(Upscale::SceneMode());
      if (scale <= 1.0f + 1e-3f && !smaller) return;
      if (parms->displayMode == 0)
      {
        ssaaRefusal = "exclusive fullscreen (r_displayMode 0) has no backbuffer bigger than its mode - use 1 or 2";
        return;
      }

      const int dispW = parms->displayWidth, dispH = parms->displayHeight;
      if (dispW <= 0 || dispH <= 0) return;
      scale = std::min({scale, static_cast<float>(SSAA_MAX_SIDE) / dispW, static_cast<float>(SSAA_MAX_SIDE) / dispH});
      const int bigW = static_cast<int>(dispW * scale + 0.5f), bigH = static_cast<int>(dispH * scale + 0.5f);
      if (smaller ? (bigW < 320 || bigH < 200) : (bigW <= dispW || bigH <= dispH)) return;

      ssaa.outW = dispW;
      ssaa.outH = dispH;
      ssaa.bigW = bigW;
      ssaa.bigH = bigH;
      ssaa.scale = scale;
      ssaa.on = true;
      ssaaRefusal = nullptr;
      parms->sceneWidth = parms->displayWidth = bigW;
      parms->sceneHeight = parms->displayHeight = bigH;
    }

    // Render thread, RB_SwapBuffers, before Present: the big frame (multisampled or not) is resolved into
    // a texture, then drawn down into the backbuffer's top-left output rect.
    void SsaaDownsample(IDirect3DDevice9* device)
    {
      ssaa.drawn = false;
      if (!ssaa.on || ssaa.rectRefused) return;
      if (OnVulkan())
      {
        ++ssaaPasses; // Present takes the whole frame, whatever its size, onto the window
        return;
      }
      if (gpu.device != device)
      {
        ReleaseAll();
        gpu.device = device;
      }
      if (gpu.broken) return;

      IDirect3DSurface9* back = nullptr;
      if (FAILED(device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back)) || !back) return;
      D3DSURFACE_DESC desc{};
      back->GetDesc(&desc);
      if (static_cast<int>(desc.Width) != ssaa.bigW || static_cast<int>(desc.Height) != ssaa.bigH)
      {
        Drop(back); // a device that is not the supersampled one (mid vid_restart): present as it is
        return;
      }

      if (gpu.format != desc.Format)
      {
        Drop(gpu.scene);
        Drop(gpu.full);
        Drop(gpu.ssaaFrame);
      }
      if (!EnsureShaders(device) || !EnsureTexture(device, gpu.ssaaFrame, gpu.ssaaW, gpu.ssaaH, desc.Width, desc.Height, desc.Format))
      {
        gpu.broken = true;
        Refuse("could not create the supersampling shaders or texture");
        Drop(back);
        return;
      }
      gpu.format = desc.Format;

      IDirect3DSurface9* frameSurf = nullptr;
      gpu.ssaaFrame->GetSurfaceLevel(0, &frameSurf);
      bool ok = SUCCEEDED(device->StretchRect(back, nullptr, frameSurf, nullptr, D3DTEXF_NONE)); // MSAA resolve
      Drop(frameSurf);

      if (ok)
      {
        // A state block keeps neither render targets nor the depth surface: those are put back by hand.
        IDirect3DSurface9* oldTarget = nullptr;
        IDirect3DSurface9* oldDepth = nullptr;
        device->GetRenderTarget(0, &oldTarget);
        device->GetDepthStencilSurface(&oldDepth);
        const HRESULT began = device->BeginScene(); // RB_SwapBuffers runs after the frame's EndScene
        gpu.saved->Capture();
        PassStates(device);
        device->SetRenderTarget(0, back);
        device->SetDepthStencilSurface(nullptr);
        const D3DVIEWPORT9 outVp{0, 0, static_cast<DWORD>(ssaa.outW), static_cast<DWORD>(ssaa.outH), 0.f, 1.f};
        device->SetViewport(&outVp);
        device->SetVertexShader(gpu.vs);
        device->SetPixelShader(gpu.bilinear);
        device->SetTexture(1, gpu.ssaaFrame);
        DrawQuad(device, static_cast<float>(ssaa.outW), static_cast<float>(ssaa.outH));
        device->SetTexture(1, nullptr);
        if (SUCCEEDED(began)) device->EndScene();
        if (oldTarget) device->SetRenderTarget(0, oldTarget);
        device->SetDepthStencilSurface(oldDepth);
        gpu.saved->Apply(); // after the targets: SetRenderTarget resets the viewport, Apply puts it back
        Drop(oldTarget);
        Drop(oldDepth);
        ssaa.drawn = true;
        ++ssaaPasses;
      }
      Drop(back);
    }
  }

  // RB_SwapBuffers' Present, from UpscalePass_PresentStub: the downsampled rect when this frame drew one.
  extern "C" HRESULT UpscalePass_SwapChainPresent(IDirect3DSwapChain9* chain)
  {
    if (ssaa.drawn.exchange(false))
    {
      const RECT src{0, 0, ssaa.outW, ssaa.outH};
      const HRESULT hr = chain->Present(&src, nullptr, nullptr, nullptr, 0);
      if (hr != D3DERR_INVALIDCALL) return hr;
      // A runtime that refuses a source rect on this swap effect: say so once, stop supersampling's pass
      // and let the runtime stretch the whole frame from here on.
      ssaa.rectRefused = true;
      Refuse("the D3D9 runtime refused Present with a source rect: the runtime now scales the frame itself");
    }
    return chain->Present(nullptr, nullptr, nullptr, nullptr, 0);
  }

  void UpscalePass::WindowSize(int& width, int& height)
  {
    if (!ssaa.on) return;
    width -= ssaa.bigW - ssaa.outW;   // the border AdjustWindowRectEx added stays as it was
    height -= ssaa.bigH - ssaa.outH;
  }

  void UpscalePass::MousePos(int& x, int& y)
  {
    if (!ssaa.on) return;
    // The engine divides the cursor point by (displayWidth / its virtual UI width), the display
    // being the size R_SetWndParms handed it - the supersampled one. The window is the output
    // size, so the point goes up by big/out to land on the same fraction of the screen.
    x = static_cast<int>(static_cast<float>(x) * ssaa.bigW / ssaa.outW + (x < 0 ? -0.5f : 0.5f));
    y = static_cast<int>(static_cast<float>(y) * ssaa.bigH / ssaa.outH + (y < 0 ? -0.5f : 0.5f));
  }

  // Which renderer the game is really on, for the main menu: our IDirect3D9 or the runtime's D3D9, and
  // under Wine whether that D3D9 is DXVK (a d3d9.dll beside the game) or Wine's own.

  namespace
  {
    const char* RendererLabel()
    {
      static char label[128];
      const char* backend = "Renderer: starting";
      switch (vkrender_answered())
      {
      case 1:
        backend = "Renderer: Vulkan (IW4x-32)";
        break;
      case 0:
      {
        backend = "Renderer: DX9";
        if (Utils::IsWineEnvironment())
        {
          char path[MAX_PATH]{};
          if (HMODULE d3d9 = GetModuleHandleA("d3d9.dll"); d3d9 && GetModuleFileNameA(d3d9, path, MAX_PATH))
          {
            backend = (std::strstr(path, "system32") || std::strstr(path, "System32")) ? "Renderer: DX9 (Wine)" : "Renderer: DX9 (DXVK)";
          }
        }
        break;
      }
      default:
        break;
      }

      const auto mode = Upscale::SceneMode();
      const float scale = Upscale::SceneScale();
      if (ssaa.on)
      {
        const char* what = ssaa.scale > 1.0f ? "SSAA" : mode == Upscale::MODE_FSR1 ? "FSR 1" : "Bilinear";
        std::snprintf(label, sizeof(label), "%s  |  %s %d%%", backend, what, static_cast<int>(ssaa.scale * 100.0f + 0.5f));
      }
      else if (scale < 1.0f && Enlarges(mode) && !OnVulkan())
      {
        std::snprintf(label, sizeof(label), "%s  |  %s %d%%", backend, mode == Upscale::MODE_FSR1 ? "FSR 1" : "Bilinear", static_cast<int>(scale * 100.0f + 0.5f));
      }
      else
      {
        std::snprintf(label, sizeof(label), "%s", backend);
      }
      return label;
    }
  }

  UpscalePass::UpscalePass()
  {
    if (Dedicated::IsEnabled()) return;

    R_Set2D_Original = Utils::Hook::Detour(R_SET_2D, R_SET_2D_PROLOGUE, &R_Set2D_Hk);
    Utils::Hook(R_SET_WND_PARMS_CALL, R_SetWndParms_Hk, HOOK_CALL).install()->quick();
    Events::OnDvarInit([]
    {
      WindowSizeDvar = Dvar::Register<const char*>("r_windowSize", "", Game::DVAR_ARCHIVE,
                                                   "Borderless window size, WxH (empty: the whole monitor) - for scaled desktops (r_displayMode 1, vid_restart)");
    });
    Utils::Hook(SWAP_PRESENT, UpscalePass_PresentStub, HOOK_JUMP).install()->quick();
    vk_target_set_fsr1_policy(Fsr1Policy);

    Renderer::OnDeviceRecoveryBegin([] { ReleaseAll(); });
    Renderer::OnBackendFrame([](IDirect3DDevice9* device)
    {
      SsaaDownsample(device);
      ++backendFrame;
      pending = false; // a scaled view left unfinished does not carry into the next frame
    });

    // Every frame on the main thread: r_scaleViewport follows the settings (the engine resets a cheat
    // dvar when a server says so; this writes it back), and once a second the marker line.
    Scheduler::Loop([]
    {
      float* sv = ScaleViewport();
      if (!sv || !Upscale::RenderScale.get<Game::dvar_t*>()) return;

      const auto mode = Upscale::SceneMode();
      const float scale = Upscale::SceneScale();
      const bool active = scale < 1.0f && Enlarges(mode) && !OnVulkan();
      const float want = active ? scale : 1.0f;
      if (*sv != want) *sv = want;
      lastMode = mode;
    }, Scheduler::Pipeline::MAIN);

    // The main menu (not in a match) says which renderer is drawing it, bottom left above the version.
    Scheduler::Loop([]
    {
      if (Game::CL_IsCgameInitialized()) return;
      auto* const font = Game::R_RegisterFont("fonts/smallFont", 0);
      if (!font) return;
      float color[4] = {1.0f, 1.0f, 1.0f, 0.85f};
      Game::R_AddCmdDrawText(RendererLabel(), std::numeric_limits<int>::max(), font, 12.0f,
                             static_cast<float>(Renderer::Height()) - 40.0f, 1.0f, 1.0f, 0.0f, color, Game::ITEM_TEXTSTYLE_SHADOWED);
    }, Scheduler::Pipeline::RENDERER);

    // Once on the main thread, the same answer in the console (the CHECK and the logs read it there).
    Scheduler::OnGameInitialized([]
    {
      Logger::Print("IW4X32_RENDERER;{}\n", RendererLabel());
    }, Scheduler::Pipeline::MAIN, 5s);

    Scheduler::Loop([]
    {
      static bool saidOff = false;
      if (!Upscale::RenderScale.get<Game::dvar_t*>()) return;

      if (ssaa.on)
      {
        const int sn = ssaaPasses.exchange(0);
        if (sn > 0)
        {
          Logger::Print("{};{}x{};{}x{};{}\n", ssaa.scale > 1.0f ? std::string("IW4X32_SSAA") : std::string("IW4X32_UPSCALE;") + Upscale::Upscalers[Upscale::SceneMode()],
                        ssaa.bigW, ssaa.bigH, ssaa.outW, ssaa.outH, sn);
        }
      }
      else if (ssaaRefusal)
      {
        Logger::Print("IW4X32_SSAA;refused;{}\n", ssaaRefusal);
        ssaaRefusal = nullptr;
      }

      const int n = passes.exchange(0);
      static int lastFrame = 0;
      const int nowFrame = backendFrame.load();
      const int frames = nowFrame - lastFrame;
      lastFrame = nowFrame;
      const auto mode = static_cast<Upscale::Mode>(lastMode.load());
      const bool active = Upscale::SceneScale() < 1.0f && mode != Upscale::MODE_OFF;
      if (ssaa.on && ssaa.scale < 1.0f) return; // the Vulkan frame's line is the one above
      if (!active)
      {
        if (!saidOff) Logger::Print("IW4X32_UPSCALE;off\n");
        saidOff = true;
        return;
      }
      saidOff = false;
      if (n > 0)
      {
        Logger::Print("IW4X32_UPSCALE;{};{}x{};{}x{};{};frames {}\n", Upscale::Upscalers[mode], sceneW.load(), sceneH.load(), outW.load(), outH.load(), n, frames);
      }
    }, Scheduler::Pipeline::MAIN, 1s);
  }
}
