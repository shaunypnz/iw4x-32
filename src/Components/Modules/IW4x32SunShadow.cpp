#include <STDInclude.hpp>

#include "Events.hpp"
#include "IW4x32SunShadow.hpp"
#include "IW4x32Vk.hpp"
#include "LightingShaders/lighting_math.h"

namespace Components
{
  namespace
  {
    // R_InitRenderTargets' call of the shadow-map creator for the sun: `mov edx, 0x400` at 0x1400528E8,
    // then `call 0x140052510` (index 0 = $shadowmap_large, edge, cascades 2, &the render target).
    constexpr std::uintptr_t SUN_CREATE_CALL = 0x140052908;
    constexpr std::uintptr_t SHADOW_MAP_CREATE = 0x140052510;

    // The per-frame sun setup (0x140021680) starts with `mov r13d, 0x400` (41 BD 00 04 00 00): the edge
    // every texel constant and the sample size are divided by. Its imm32 is at +2.
    constexpr std::uintptr_t SUN_SETUP_EDGE = 0x1400216B8;

    constexpr int STOCK_EDGE = 1024;

    // The scene's draw call (in 0x140024730): its second argument is the frame's own copy of the scene, made
    // new for every frame, with the map's lights in it. The shading and the ray tracing take the sun's
    // direction from there. The shadow map does not: the game has copied it to the frame's data just before.
    constexpr std::uintptr_t DRAW_SCENE_CALL = 0x140024FAE;
    constexpr std::uintptr_t DRAW_SCENE = 0x140021680;
    constexpr std::uintptr_t WORLD = 0x148CCA620;    // GfxWorld*
    constexpr std::size_t WORLD_LIGHT_COUNT = 0x2C;
    constexpr std::size_t SCENE_LIGHTS = 0x148;      // GfxLight[]
    constexpr std::size_t SCENE_SUN_LIGHT = 0x9E;    // byte: the sun's index among them, 0 = the map has none
    constexpr std::uintptr_t FRAME_DATA = 0x148C26380;       // the frame's data, a pointer
    constexpr std::size_t FRAME_SUN_DIRECTION = 0x41A48;     // float[3]: what the sun's shadow map is made from
    constexpr std::size_t FRAME_SUN_MOVED = 0x41A54;         // int: not the map's own sun, so find what casts anew
    constexpr char LIGHT_DIRECTIONAL = 1;

    // How far to each side the sun swings, and how long one swing there and back takes. The far shadows are
    // painted into the map and stay, so the sun may not wander far from them.
    constexpr float SWING_DEGREES = 25.0f;
    constexpr double SWING_SECONDS = 180.0;

    using DrawScene_t = void (*)(int client, int* scene, void* viewParms, void* lodParms);

    Dvar::Var MovingShadows;

    using ShadowMapCreate_t = void (*)(int index, short edge, short count, void* out);

    // What the game last CREATED (the stub below runs at renderer start and at every vid_restart). -1 until
    // the first map exists, so the beat says nothing about a renderer that made no sun map; a dvar the page
    // changed but Apply has not restarted yet must not make the line claim a bigger map than the one live.
    int CreatedLevel = -1;
    int CreatedEdge = 0;
    int CreatedCount = 0;

    // The exe this was read off (iw4x_x64.exe): refuse to patch anything else.
    bool PatchSitesLookStock()
    {
      const auto* setup = reinterpret_cast<const std::uint8_t*>(SUN_SETUP_EDGE);
      const auto* call = reinterpret_cast<const std::uint8_t*>(SUN_CREATE_CALL);
      return setup[0] == 0x41 && setup[1] == 0xBD && *reinterpret_cast<const std::uint32_t*>(setup + 2) == 0x400 &&
             call[0] == 0xE8;
    }

    // Retrieves and clamps the integer value of the "r_shadowQuality" game variable between 0 and 3.
    int Level()
    {
      const auto* dvar = Game::Dvar_FindVar("r_shadowQuality");
      if (!dvar)
        return 0;

      return std::clamp(dvar->current.integer, 0, 3);
    }
  }

  // Returns the sun shadow map size for a quality level, or the stock size.
  int IW4x32SunShadow::EdgeFor(const int level)
  {
    const auto edge = IW4x32Lighting::ShadowEdgeFor(level);
    return edge > 0 ? edge : STOCK_EDGE;
  }

  namespace
  {
    // The one line about the sun map that is live right now. Level 3's map is real; its PCSS pass is not
    // dispatched yet, and the line says so rather than promising a softer shadow the player will not see.
    void PrintMarker()
    {
      Logger::Print("IW4X32_SHADOW;level={};sun_map={}x{};{}\n", CreatedLevel, CreatedEdge,
                    CreatedEdge * CreatedCount,
                    CreatedLevel >= 3 ? "pcss=not-dispatched (4096 map, the game's own filter)"
                                      : (CreatedLevel > 0 ? "filter=game" : "stock"));
    }
  }

  // Runs where the game creates the sun map, so the level is read when the renderer starts (after the
  // command line and the config were applied) and again at every vid_restart: the map and the per-frame
  // edge always agree, because both are set here, together, before the map exists.
  void IW4x32SunShadow::CreateSunShadowMapStub(const int index, short edge, const short count, void* out)
  {
    const auto level = Level();
    const auto want = EdgeFor(level);

    Utils::Hook::Set<std::uint32_t>(SUN_SETUP_EDGE + 2, static_cast<std::uint32_t>(want));
    edge = static_cast<short>(want);

    CreatedLevel = level;
    CreatedEdge = want;
    CreatedCount = count;
    PrintMarker();

    reinterpret_cast<ShadowMapCreate_t>(SHADOW_MAP_CREATE)(index, edge, count, out);
  }

  void IW4x32SunShadow::DrawSceneStub(const int client, int* scene, void* viewParms, void* lodParms)
  {
    // Beat the marker again every 30 s. The live test harness judges the client console from its LAST 400 KB
    // (fetch_console_raw tails it), and the Vulkan renderer's own start-up log runs past that before the first
    // map finishes loading: measured 2026-12-26 (t1798261396), a level-3 marker printed at byte 9.5 K of a
    // 1.9 MB log read as "no line matches" for a run whose map was really 4096x8192. A line nobody can read
    // is a line that did not print - the same cure IW4x32GraphicsMenu.cpp documents for the same window. This
    // stub runs once per frame whether r_movingShadows is on or off, so it is the beat's clock; it repeats
    // what was CREATED, not what the dvar now says, so an un-applied change cannot fake the line.
    if (CreatedEdge > 0)
    {
      static auto lastBeat = std::chrono::steady_clock::time_point{};
      const auto now = std::chrono::steady_clock::now();
      if (now - lastBeat >= std::chrono::seconds(30))
      {
        lastBeat = now;
        PrintMarker();
      }
    }

    const auto* world = *reinterpret_cast<const char* const*>(WORLD);
    auto* const frame = *reinterpret_cast<char* const*>(FRAME_DATA);
    if (world && frame && MovingShadows.get<int>() && IW4x32Vk::Vulkan()) // an upgrade: Vulkan only
    {
      const std::uint32_t sun = reinterpret_cast<const std::uint8_t*>(scene)[SCENE_SUN_LIGHT];
      const auto count = *reinterpret_cast<const std::uint32_t*>(world + WORLD_LIGHT_COUNT);
      auto* const light = reinterpret_cast<Game::GfxLight*>(reinterpret_cast<char*>(scene) + SCENE_LIGHTS) + sun;

      if (sun && sun < count && light->type == LIGHT_DIRECTIONAL)
      {
        constexpr double PI = 3.14159265358979323846;
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const auto angle = static_cast<float>(std::sin(std::fmod(seconds, SWING_SECONDS) / SWING_SECONDS * 2.0 * PI) *
                                              SWING_DEGREES * PI / 180.0);
        const float x = light->dir[0], y = light->dir[1];
        light->dir[0] = x * std::cos(angle) - y * std::sin(angle);
        light->dir[1] = x * std::sin(angle) + y * std::cos(angle);

        std::memcpy(frame + FRAME_SUN_DIRECTION, light->dir, sizeof(light->dir));
        *reinterpret_cast<int*>(frame + FRAME_SUN_MOVED) = 1;
      }
    }

    reinterpret_cast<DrawScene_t>(DRAW_SCENE)(client, scene, viewParms, lodParms);
  }

  // Hooks sun shadow map creation and scene drawing to enable dynamic sun shadows.
  IW4x32SunShadow::IW4x32SunShadow()
  {
    if (Dedicated::IsEnabled())
      return; // no renderer, no shadow map

    if (!PatchSitesLookStock())
    {
      Logger::Print("IW4X32_SHADOW;disabled - the sun-shadow sites do not hold the code this was written for\n");
      return;
    }

    Utils::Hook(SUN_CREATE_CALL, CreateSunShadowMapStub, HOOK_CALL).install()->quick();

    const auto* call = reinterpret_cast<const std::uint8_t*>(DRAW_SCENE_CALL);
    if (call[0] == 0xE8 && DRAW_SCENE_CALL + 5 + *reinterpret_cast<const std::int32_t*>(call + 1) == DRAW_SCENE)
    {
      Events::OnDvarInit([]
      {
        MovingShadows = Dvar::Register<int>("r_movingShadows", 0, 0, 1, Game::DVAR_ARCHIVE,
                                             "The sun drifts slowly and the shadows near the player move with it");
      });
      Utils::Hook(DRAW_SCENE_CALL, DrawSceneStub, HOOK_CALL).install()->quick();
    }
  }
}
