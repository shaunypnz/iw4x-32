#include "Wide.hpp"
#include "Dvar.hpp"
#include "Events.hpp"
#include "Scheduler.hpp"

namespace Components
{
  Dvar::Var Wide::HudSafeArea;
  Dvar::Var Wide::RenderMode;

  namespace
  {
    // The ratio the HUD and the menus were laid out for. iw4x_wideHud 1 keeps
    // that layout on a wider screen, in a box of the panel's own height, instead
    // of letting every X stretch to the panel's width.
    //
    constexpr float SAFE_ASPECT = 16.0f / 9.0f;

    // The one plane the HUD and the menus are drawn through. The 3D view and the
    // plane the overlays that must cover the panel use are left to the renderer:
    // an overlay that stops at the safe area would show the game past its edge.
    //
    struct HudPlane
    {
      Game::ScreenPlacement* place;

      // What the renderer itself wrote, taken again whenever the plane we own
      // stops matching what we last handed it (see FrameTick). Every pass starts
      // from this copy, so the safe area is applied to the game's own numbers
      // rather than to its own result.
      //
      Game::ScreenPlacement stock;

      // The plane as we left it at the end of the last pass. Comparing the live
      // plane against this - not against stock, which we wrote over it ourselves -
      // is what says the renderer has been through.
      //
      Game::ScreenPlacement written;
    };

    HudPlane g_plane =
    {
      Game::scrPlaceFull,
      {},
      {},
    };

    // The panel, as the renderer settled on it - the same vidConfig QuickPatch's
    // auto aspect writes, and the numbers a screenshot is measured in. A dedicated
    // server never gets one, which is what makes the size read 0 there.
    //
    constexpr uintptr_t VID_CONFIG = 0x148CCA780;

    void PanelSize(float& width, float& height)
    {
      const auto* vid = reinterpret_cast<const Game::vidConfig_t*>(VID_CONFIG);
      width = static_cast<float>(vid->displayWidth);
      height = static_cast<float>(vid->displayHeight);
    }

    // The X factor a HUD coordinate keeps with the safe area on: the width of a
    // 16:9 box at the panel's height, over the panel's width. 1.0 on 16:10, 16:9
    // or anything narrower, which is where 4:3 and a windowed 1280x720 sit - and
    // where a 21:9 (2.37) gets 0.75 and a 32:9 (3.56) gets 0.50.
    //
    float SafeScale(const float width, const float height)
    {
      if (width <= 0.0f || height <= 0.0f)
      {
        return 1.0f;
      }

      const float aspect = width / height;
      return aspect > SAFE_ASPECT ? SAFE_ASPECT / aspect : 1.0f;
    }

    // The centred 16:9 box, and the plane mapped into it. The virtual numbers the
    // HUD is written in come out unchanged (a real fraction of the box times the
    // new real-to-virtual scale is the fraction of the viewport it was), which is
    // the point: the layout does not move, the pixels under it get narrower.
    //
    void ApplySafeArea(Game::ScreenPlacement* p, const float scale)
    {
      const float viewportLeft = p->realViewportPosition[0];
      const float viewportWidth = p->realViewportSize[0];

      if (viewportWidth <= 0.0f)
      {
        return;
      }

      const float boxWidth = viewportWidth * scale;
      const float boxLeft = viewportLeft + 0.5f * (viewportWidth - boxWidth);
      const float toBox = boxWidth / viewportWidth;

      // Same place inside the box as the value had inside the viewport.
      //
      auto remap = [viewportLeft, boxLeft, toBox](const float value)
      {
        return boxLeft + (value - viewportLeft) * toBox;
      };

      p->realViewableMin[0] = remap(p->realViewableMin[0]);
      p->realViewableMax[0] = remap(p->realViewableMax[0]);
      p->realAdjustableMin[0] = remap(p->realAdjustableMin[0]);
      p->realAdjustableMax[0] = remap(p->realAdjustableMax[0]);

      p->realViewportPosition[0] = boxLeft;
      p->realViewportSize[0] = boxWidth;
      p->scaleVirtualToReal[0] *= scale;
      p->scaleRealToVirtual[0] /= scale;

      p->virtualViewableMin[0] = (p->realViewableMin[0] - boxLeft) * p->scaleRealToVirtual[0];
      p->virtualViewableMax[0] = (p->realViewableMax[0] - boxLeft) * p->scaleRealToVirtual[0];
      p->virtualAdjustableMin[0] = (p->realAdjustableMin[0] - boxLeft) * p->scaleRealToVirtual[0];
      p->virtualAdjustableMax[0] = (p->realAdjustableMax[0] - boxLeft) * p->scaleRealToVirtual[0];
    }

    // The 2D draws of a frame. Every HUD picture and every menu panel comes through
    // R_AddCmdDrawStretchPic, whose rectangle is in device pixels - the same numbers a
    // screenshot is measured in, which is what makes them evidence. The harness reads
    // one line per element off the client console:
    //
    //   iw4x32: rect <name> <x> <y> <w> <h>
    //
    // and a build that logs none leaves it judging the picture's pixels alone. The name
    // is the material's own, because that is what the element asked to be drawn with.
    //
    // The log is a slice of a level and then it stops, and that is not shyness: the harness reads
    // the LAST 400 KB of the client's console, so a log that runs the whole match pushes the
    // client's own lines out of what the run judges (measured on the box: 16,266 rect lines in a
    // 4-minute run, and the connect-time "server is stock 18-slot" line - which is on disk, in the
    // file - no longer inside the window a gate of its own reads). Every rectangle the frame draws
    // is logged into a set, one flush writes the set and is one frame in RECT_LOG_FRAMES, and
    // RECT_LOG_FLUSHES of them are written per level.
    //
    constexpr int RECT_LOG_MAX = 32;      // materials per logged frame
    constexpr int RECT_LOG_FRAMES = 30;   // ~ twice a second at 60 fps
    constexpr int RECT_LOG_FLUSHES = 4;   // ~2 s of one level, ~128 lines: the gate's evidence,
                                          // not the client's console

    struct RectLog
    {
      const char* name;
      float x, y, w, h;
    };

    RectLog rectLog[RECT_LOG_MAX];
    int rectLogCount;
    int rectLogFrame;
    int rectLogFlushes;
    bool rectLogArmed;

    // The last rectangle of a material in the frame is the one that was seen: the
    // harness takes the last line of each name too.
    //
    void RectLogRecord(const Game::Material* material, const float x, const float y, const float w,
      const float h)
    {
      const char* name = (material && material->info.name) ? material->info.name : "unnamed";

      for (auto& entry : std::span(rectLog, rectLogCount))
      {
        if (std::strcmp(entry.name, name) == 0)
        {
          entry.x = x;
          entry.y = y;
          entry.w = w;
          entry.h = h;
          return;
        }
      }

      if (rectLogCount < RECT_LOG_MAX)
      {
        rectLog[rectLogCount++] = {name, x, y, w, h};
      }
    }

    void RectLogFlush()
    {
      for (const auto& entry : std::span(rectLog, rectLogCount))
      {
        Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "iw4x32: rect %s %d %d %d %d\n", entry.name,
          static_cast<int>(entry.x + 0.5f), static_cast<int>(entry.y + 0.5f),
          static_cast<int>(entry.w + 0.5f), static_cast<int>(entry.h + 0.5f));
      }

      rectLogCount = 0;
    }

    decltype(Game::R_AddCmdDrawStretchPic) R_AddCmdDrawStretchPic_Original;

    // IW4x-32: the draw filters, in the order they registered (see Wide.hpp). Written by component
    // constructors and read by every 2D draw, so it is a fixed array and a count, not a container.
    //
    struct DrawFilterEntry
    {
      Wide::DrawFilter filter;
      void* context;
    };

    DrawFilterEntry drawFilters[Wide::DRAW_FILTER_MAX];
    int drawFilterCount;

    // Once a frame, on the main pipeline (Com_Frame calls it exactly once, and
    // the renderer lays the screen out before it). Off is off: the plane goes
    // back to the renderer's own numbers, which is what costs nothing.
    //
    void FrameTick()
    {
      // The one-time mode a test run asked for, before anything else so the
      // frame that carries it is the last one drawn in the old mode.
      //
      const std::string mode = Wide::RenderMode.get<std::string>();

      if (!mode.empty())
      {
        Wide::RenderMode.set("");

        int width = 0, height = 0;
        if (sscanf(mode.c_str(), "%dx%d", &width, &height) == 2 && width >= 320 && height >= 200)
        {
          Game::Cbuf_AddText(0, Utils::String::VA("r_mode %dx%d\n", width, height));
        }
      }

      float panelWidth = 0.0f, panelHeight = 0.0f;
      PanelSize(panelWidth, panelHeight);

      if (panelWidth <= 0.0f || panelHeight <= 0.0f)
      {
        return;    // no screen: a dedicated server, or a frame before the mode
      }

      auto* p = g_plane.place;

      if (p->realViewportSize[0] <= 0.0f || p->realViewportSize[1] <= 0.0f)
      {
        return;    // a plane the renderer has not laid out yet: never save it, never write it
      }

      // Take the renderer's numbers again. We write this plane ourselves every
      // pass, so a live plane that is not what we last wrote is a plane the
      // renderer laid out again. Watching the plane rather than the screen height
      // is what catches a mode change that keeps the height (2560x1080 to
      // 3840x1080) - and writing our own copy back would otherwise squeeze that
      // second mode a second time, on top of the first mode's safe area.
      //
      if (std::memcmp(p, &g_plane.written, sizeof(Game::ScreenPlacement)) != 0)
      {
        g_plane.stock = *p;
      }

      *p = g_plane.stock;

      if (Wide::HudSafeArea.get<bool>())
      {
        const float scale = SafeScale(panelWidth, panelHeight);

        if (scale < 1.0f)
        {
          ApplySafeArea(p, scale);
        }
      }

      g_plane.written = *p;
    }
  }

  void Wide::DrawStretchPic_Hk(const float x, const float y, const float w, const float h,
    const float xScale, const float yScale, const float xay, const float yay, const float* color,
    Game::Material* material)
  {
    if (rectLogArmed)
    {
      RectLogRecord(material, x, y, w, h);
    }

    // IW4x-32: the features' say, after the log (which records what the game asked for, which is
    // what the harness wants) and before the draw (which is what the player sees). An off feature
    // returns true without touching a number, so a stock build draws what a stock build drew.
    //
    if (drawFilterCount > 0)
    {
      float left = x, top = y, width = w, height = h;

      for (auto& entry : std::span(drawFilters, drawFilterCount))
      {
        if (!entry.filter(&left, &top, &width, &height, material, entry.context))
        {
          return;
        }
      }

      R_AddCmdDrawStretchPic_Original(left, top, width, height, xScale, yScale, xay, yay, color,
        material);
      return;
    }

    R_AddCmdDrawStretchPic_Original(x, y, w, h, xScale, yScale, xay, yay, color, material);
  }

  // IW4x-32: see Wide.hpp. Past DRAW_FILTER_MAX the filter is refused and said out loud: a feature
  // that quietly stopped being asked is a feature whose cvar does nothing, and a run would chase the
  // cvar.
  //
  void Wide::AddDrawFilter(const DrawFilter filter, void* context)
  {
    if (drawFilterCount >= DRAW_FILTER_MAX)
    {
      Game::Com_Printf(Game::CON_CHANNEL_SYSTEM, "iw4x32: no draw-filter slot left for a 2D filter "
        "(max %d) - this feature does nothing\n", DRAW_FILTER_MAX);
      return;
    }

    drawFilters[drawFilterCount++] = {filter, context};
  }

  int Wide::ViewWidth()
  {
    float width = 0.0f, height = 0.0f;
    PanelSize(width, height);
    return static_cast<int>(width);
  }

  int Wide::ViewHeight()
  {
    float width = 0.0f, height = 0.0f;
    PanelSize(width, height);
    return static_cast<int>(height);
  }

  float Wide::HudScaleX()
  {
    if (!HudSafeArea.get<bool>())
    {
      return 1.0f;
    }

    float width = 0.0f, height = 0.0f;
    PanelSize(width, height);
    return SafeScale(width, height);
  }

  void Wide::ReportGeometry()
  {
    float panelWidth = 0.0f, panelHeight = 0.0f;
    PanelSize(panelWidth, panelHeight);

    const auto* vid = reinterpret_cast<const Game::vidConfig_t*>(VID_CONFIG);

    Game::Com_Printf(Game::CON_CHANNEL_SYSTEM,
      "iw4x32: screen %ux%u ratio %.4f (r_aspectRatio %i), scene %.4f, display %.4f, wideHud %i -> hud x %.4f\n",
      vid->displayWidth, vid->displayHeight, vid->aspectRatioWindow, Dvar::Var("r_aspectRatio").get<int>(),
      vid->aspectRatioScenePixel, vid->aspectRatioDisplayPixel, HudSafeArea.get<bool>() ? 1 : 0, HudScaleX());

    // The plane as it stands and as the renderer wrote it: a run can see the safe
    // area in the first numbers and the stock one in the second pair.
    //
    const auto* p = g_plane.place;

    Game::Com_Printf(Game::CON_CHANNEL_SYSTEM,
      "iw4x32: hud plane real %.1f..%.1f (vp %.1f w %.1f h %.1f) scale %.4f/%.4f, stock vp %.1f w %.1f\n",
      p->realViewableMin[0], p->realViewableMax[0], p->realViewportPosition[0], p->realViewportSize[0],
      p->realViewportSize[1], p->scaleVirtualToReal[0], p->scaleVirtualToReal[1],
      g_plane.stock.realViewportPosition[0], g_plane.stock.realViewportSize[0]);
  }

  // The two settings, once the engine's dvar system is up. Registering them while the DLL loads
  // is not an option: Dvar_RegisterNew copies the name with CopyString, whose allocator lock the
  // engine has not initialised yet then, and the x64 game waits on that lock forever with no
  // console output at all - the same note as in SceneUpscale.cpp, and the shape of every live run of
  // the build that registered these here: no console file, no window, no join, no dump.
  //
  void Wide::RegisterDvars()
  {
    HudSafeArea = Dvar::Register<bool>("iw4x_wideHud", false, Game::DVAR_NONE,
      "On a screen wider than 16:9, keep the HUD and the menus inside a centred 16:9 safe "
      "area instead of stretching them over the whole panel");

    // A test run may not set r_mode itself (the harness owns the window), so it
    // can ask for a mode here instead. Empty (the default) never touches one.
    //
    RenderMode = Dvar::Register<const char*>("iw4x32_wide_mode", "", Game::DVAR_NONE,
      "Width x height to switch the render mode to on the first frame (\"2560x1080\"); empty leaves it alone");
  }

  Wide::Wide()
  {
    // Both dvars read as unset until this fires - a stock look and no mode change, which is
    // what the frame passes before dvar init want.
    //
    Events::OnDvarInit(RegisterDvars);

    Command::Add("iw4x32_wide_report", [](const Command::Params*)
    {
      Wide::ReportGeometry();
    });

    // The rectangle log, off the 2D path: the first five bytes at the address are a
    // whole, position-independent instruction (mov rax, [rsp+0x50]), which is what a
    // trampoline may run elsewhere.
    //
    R_AddCmdDrawStretchPic_Original = Utils::Hook::Detour(0x14001BE70, 5, &Wide::DrawStretchPic_Hk);

    Scheduler::Loop([]
    {
      FrameTick();

      // One frame in RECT_LOG_FRAMES is recorded, and written out at the end of it - a
      // line per HUD material 60 times a second is not evidence, it is a flood. The slice
      // is the client's own: the run photographs the level, and it stops at RECT_LOG_FLUSHES
      // so the client's console stays inside the window the run reads (see RECT_LOG_FLUSHES);
      // leaving the level - a map change, a disconnect - hands the next one its own slice.
      //
      const bool inLevel = Game::CL_GetLocalClientConnectionState(0) == Game::CA_ACTIVE;

      if (!inLevel)
      {
        rectLogFlushes = 0;
      }

      if (rectLogArmed)
      {
        RectLogFlush();
        ++rectLogFlushes;
      }

      rectLogArmed = inLevel && rectLogFlushes < RECT_LOG_FLUSHES &&
        (++rectLogFrame % RECT_LOG_FRAMES) == 0;
    }, Scheduler::Pipeline::MAIN);
  }
}
