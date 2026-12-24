#include <STDInclude.hpp>

#include "IW4x32SunShadow.hpp"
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

    using ShadowMapCreate_t = void (*)(int index, short edge, short count, void* out);

    // The exe this was read off (iw4x_x64.exe): refuse to patch anything else.
    bool PatchSitesLookStock()
    {
      const auto* setup = reinterpret_cast<const std::uint8_t*>(SUN_SETUP_EDGE);
      const auto* call = reinterpret_cast<const std::uint8_t*>(SUN_CREATE_CALL);
      return setup[0] == 0x41 && setup[1] == 0xBD && *reinterpret_cast<const std::uint32_t*>(setup + 2) == 0x400 &&
             call[0] == 0xE8;
    }

    int Level()
    {
      const auto* dvar = Game::Dvar_FindVar("r_shadowQuality");
      if (!dvar)
        return 0;

      return std::clamp(dvar->current.integer, 0, 3);
    }
  }

  int IW4x32SunShadow::EdgeFor(const int level)
  {
    const auto edge = IW4x32Lighting::ShadowEdgeFor(level);
    return edge > 0 ? edge : STOCK_EDGE;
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

    Logger::Print("IW4X32_SHADOW;level={};sun_map={}x{};{}\n", level, want, want * count,
                  level >= 3 ? "pcss=not-dispatched (4096 map, the game's own filter)"
                             : (level > 0 ? "filter=game" : "stock"));

    reinterpret_cast<ShadowMapCreate_t>(SHADOW_MAP_CREATE)(index, edge, count, out);
  }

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
  }
}
