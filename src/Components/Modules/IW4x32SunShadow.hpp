#pragma once

namespace Components
{
  // IW4x-32: r_shadowQuality's bigger sun shadow map, made by the game itself. The x64 exe already sizes
  // every part of its sun-shadow path from one edge: R_InitRenderTargets creates $shadowmap_large as
  // edge x (2 * edge) (two cascades stacked), and the per-frame sun setup derives the cascade viewports,
  // the shader texel constants (0.25 / edge, 0.5 / edge, 0.5 / (2 * edge)) and the world size of a texel
  // (sm_sunSampleSizeNear * 1024 / edge) from the same number. Stock passes 1024 at both places; this
  // module passes the level's edge, so a 2048 or 4096 map covers the same cascades with finer texels.
  class IW4x32SunShadow : public Component
  {
  public:
    IW4x32SunShadow();

    // The edge in texels the sun map is created at for r_shadowQuality `level` (0 = the game's own 1024).
    static int EdgeFor(int level);

  private:
    static void CreateSunShadowMapStub(int index, short edge, short count, void* out);

    // r_movingShadows: turns the sun of the frame about to be drawn.
    static void DrawSceneStub(int client, int* scene, void* viewParms, void* lodParms);
  };
}
