#pragma once

// IW4x-32: the numbers the 2026 lighting switches run on, C++ side. See LightingShaders/
// lighting_math.glsl, which carries the same tables for the passes.
//
// WIRED AS A DVARS TABLE (2026-12, r_shadowQuality): IW4x32Vk.cpp registers the dvar and answers
// its console line from this file - ShadowEdgeFor / ShadowMaxTexelsFor are the levels the renderer
// is asked for. What is NOT wired is the other side of that line: the dispatch - no pipeline runs
// the passes, and the renderer's sun-shadow step (the bigger map, the PCSS pass) does not draw
// yet; r_gtao remains unregistered. What does exist is this file's numbers, the passes below, and
// iw4x32/tools/check_lighting.py, which parses this file and the .glsl, refuses a row that differs,
// compiles the passes, and replays the reference maths against them (with --self-test, planted rows
// it must refuse).
//
// Everything here is plain float maths with no engine, no device and no frame in sight: that is on
// purpose - the passes run this on the GPU and the console line can answer from it. Credits sit in
// the .glsl beside it (GTAO, PCSS, dual-filter bloom, the ACES fit and AgX - the published ideas and
// their published constants, nothing copied).

#include <cstdint>

namespace IW4x32Lighting
{
  // The taps of the PCSS filter, the bloom's mip count and GTAO's slice count. One number each, in
  // the shaders, in the dvar maths and in the Python reference.
  inline constexpr int PCSS_TAPS = 16;
  inline constexpr int BLOOM_MIPS = 6;
  inline constexpr int GTAO_SLICES = 8;

  // r_shadowQuality's shadow-map edge, index by level: level 0 asks for nothing and the game's own
  // sun shadow size stands (the stock look).
  // 0 = the game's own 1024; 1 = 2048, 2 = 4096, 3 = 4096 (+PCSS) - r_shadowQuality's own description
  inline constexpr int SHADOW_EDGES[4] = {0, 2048, 4096, 4096};

  // The most a PCSS penumbra may spread, in shadow-map texels, per level. The clamp is what keeps
  // level 1 cheap and level 3 from smearing a whole wall: the cost of the filter is the tap count,
  // not the spread, but an unbounded spread reaches outside the blocker search and starts answering
  // "lit" for a pixel that is in shadow.
  inline constexpr float PCSS_MAX_TEXELS[4] = {0.0f, 6.0f, 10.0f, 16.0f};

  // The 16-tap unit disc (the same 16 pairs as IW4X32_SHADOW_DISC in the .glsl, same order).
  inline constexpr float SHADOW_DISC[PCSS_TAPS][2] = {
      {-0.326212f, -0.40581f}, {-0.840144f, -0.07358f}, {-0.695914f, 0.457137f},
      {-0.203345f, 0.620716f}, {0.96234f, -0.194983f}, {0.473434f, -0.480026f},
      {0.519456f, 0.767022f}, {0.185461f, -0.893124f}, {0.507431f, 0.064425f},
      {0.89642f, 0.412458f}, {-0.32194f, -0.932615f}, {-0.791559f, -0.59771f},
      {-0.670032f, -0.008379f}, {0.409706f, -0.349282f}, {-0.051478f, 0.939022f},
      {0.187155f, -0.988698f},
  };

  // GTAO's per-slice starting angle: 8 slices, evenly spaced over PI.
  inline constexpr float GTAO_SLICE_ANGLES[GTAO_SLICES] = {
      0.0f, 0.3926991f, 0.7853982f, 1.1780972f, 1.5707963f, 1.9634954f, 2.3561945f, 2.7488936f,
  };

  // What each r_gtao level asks the pass for. Level 0 is not in the table because level 0 runs
  // nothing: no target, no depth read, no pass (GtaoParamsFor answers false for it).
  struct GtaoParams
  {
    float intensity;   // 0..1 of occlusion added to the scene's lighting at full occlusion
    float radiusWorld; // the world radius an occluder counts from, in inches (MW2's unit)
    int slices;        // horizon searches per pixel
    int steps;         // ray marches per horizon search
  };

  inline constexpr GtaoParams GTA_HALFRES = {0.55f, 24.0f, 4, 4};
  inline constexpr GtaoParams GTA_FULLRES = {0.65f, 32.0f, 8, 6};

  // r_tonemap's curves. The knot pair is AgX' (toe start, toe end, shoulder start, shoulder end) in
  // log2 exposure, rescaled to the range this engine's frame arrives in (its own grade already put
  // the mid at about 0.5, so AgX is entered from a linearised frame - see tonemap_frag.glsl).
  inline constexpr float AGX_KNOTS[4] = {-4.0f, -1.5f, 1.0f, 3.0f};

  // What the ACES fit does to white (1,1,1): the two curves must not disagree about what "white" is
  // by more than this, which is the gate's sanity check on both of them.
  inline constexpr float WHITE_TOLERANCE = 0.02f;

  // A pixel's disc rotation from its coordinates - the same 32-bit hash as IW4X32_TapRotation.
  // Unsigned maths, so it is the same on every compiler.
  inline float TapRotation(const std::uint32_t x, const std::uint32_t y)
  {
    std::uint32_t h = x * 0x9E3779B9u ^ y * 0x85EBCA6Bu;
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;

    return static_cast<float>(h & 0xFFFFu) * 0.0000958738f;
  }

  // The penumbra in shadow-map texels (PCSS): how far the blocker sits in front of the receiver,
  // times the light's angular size, clamped by the level. 0 answers "hard edge", which is the stock
  // filter's answer too.
  inline float PenumbraTexels(const float lightRadius, const float receiverZ, const float blockerZ,
                              const float mapEdge, const float maxTexels)
  {
    if (receiverZ <= blockerZ || blockerZ <= 0.0f)
      return 0.0f;

    const float penumbra = lightRadius * (receiverZ - blockerZ) / receiverZ;
    const float texels = penumbra * mapEdge / receiverZ;

    return texels < maxTexels ? texels : maxTexels;
  }

  // GTAO's distance falloff: 1 at the pixel itself, 0 at the world radius.
  inline float GtaoFalloff(const float sampleDistance, const float radius)
  {
    const float t = sampleDistance / (radius > 0.001f ? radius : 0.001f);
    const float f = 1.0f - t * t;

    return f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
  }

  // GTAO's spatial filter: the star gtao_frag.glsl walks under IW4X32_GTAO_FILTER=1 - nine fixed
  // taps plus the tenth the pass rotates per pixel (its radius sits in the table's x, the angle
  // comes from TapRotation). The same 10 offsets and weights as IW4X32_GTAO_FILTER_OFFSETS /
  // _WEIGHTS in the .glsl; check_lighting.py refuses a side that drifted.
  inline constexpr int GTAO_FILTER_TAPS = 10;
  inline constexpr float GTAO_FILTER_OFFSETS[GTAO_FILTER_TAPS][2] = {
      {0.0f, 0.0f},
      {1.0f, 0.0f},  {-1.0f, 0.0f}, {0.0f, 1.0f},  {0.0f, -1.0f},
      {0.5f, 0.5f},  {-0.5f, 0.5f}, {0.5f, -0.5f}, {-0.5f, -0.5f},
      {0.75f, 0.0f},
  };
  inline constexpr float GTAO_FILTER_WEIGHTS[GTAO_FILTER_TAPS] = {2.0f, 1.0f, 1.0f, 1.0f, 1.0f,
                                                                  0.6f, 0.6f, 0.6f, 0.6f, 0.8f};

  // One tap's weight: its base weight, stopped at a depth edge (a tap across an edge samples
  // another surface's AO, and averaging that is the halo a plain blur draws around silhouettes).
  // The .glsl's IW4X32_GtaoFilterWeight is the same maths, and the check replays it.
  inline float GtaoFilterWeight(const float base, const float centerZ, const float sampleZ, const float eps)
  {
    const float dz = centerZ - sampleZ;
    const float d = (dz < 0.0f ? -dz : dz) / (eps > 0.0001f ? eps : 0.0001f);
    const float w = base * (1.0f - d);

    return w < 0.0f ? 0.0f : (w > base ? base : w);
  }

  // AO into the BRDF's ambient term (r_gtao's consumption point). The sky lobe keeps its light in
  // proportion to how much of the hemisphere the sky is, and ambient fresnel travels the factor
  // towards 1 at grazing views so metals' sky reflection is not multiplied to black. The .glsl's
  // IW4X32_AmbientAo is the same maths; the check replays it against it.
  inline void AmbientAo(const float ambient[3], const float sky[3], const float ao,
                        const float skyWeight, const float fresnel, float out[3])
  {
    const float a = ao < 0.0f ? 0.0f : (ao > 1.0f ? 1.0f : ao);
    const float occ = 1.0f + (a - 1.0f) * (1.0f - skyWeight);

    for (int i = 0; i < 3; ++i)
      out[i] = ambient[i] * occ + sky[i] * fresnel * (1.0f - occ);
  }

  // ACES: Narkowicz' rational fit, per channel.
  inline void Aces(const float in[3], float out[3])
  {
    for (int i = 0; i < 3; ++i)
    {
      const float c = in[i];
      float v = (c * (2.51f * c + 0.03f)) / (c * (2.43f * c + 0.59f) + 0.14f);

      out[i] = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    }
  }

  // AgX' shoulder and toe in log2 space, one channel: identity through the mid, an ease into the toe
  // and into the shoulder (the same smoothstep shape as the .glsl).
  inline float AgxCurve(const float x, const float knots[4])
  {
    if (x <= knots[0] || x >= knots[3])
      return x;

    if (x <= knots[1])
    {
      const float u = (x - knots[0]) / (knots[1] - knots[0]);

      return knots[0] + (knots[1] - knots[0]) * (u * u * (3.0f - 2.0f * u));
    }

    if (x >= knots[2])
    {
      const float u = (x - knots[2]) / (knots[3] - knots[2]);

      return knots[2] + (knots[3] - knots[2]) * (u * u * (3.0f - 2.0f * u));
    }

    return x;
  }

  // The bloom's mip weights: 1/(1+m) over the chain, normalised to sum to 1, so the added light
  // cannot brighten the frame just by existing (what a non-normalised bloom does at r_bloomPbr 1 -
  // and why the switch's promise is "energy-compensated", not "brighter").
  inline void BloomWeights(float out[BLOOM_MIPS])
  {
    float sum = 0.0f;

    for (int m = 0; m < BLOOM_MIPS; ++m)
    {
      out[m] = 1.0f / (1.0f + static_cast<float>(m));
      sum += out[m];
    }

    for (int m = 0; m < BLOOM_MIPS; ++m)
      out[m] = out[m] / sum;
  }

  // The r_gtao level's parameters, or false for a level that runs nothing (0, and anything the dvar
  // clamps out of the table).
  inline bool GtaoParamsFor(const int level, GtaoParams& out)
  {
    if (level <= 0)
      return false;

    out = level >= 2 ? GTA_FULLRES : GTA_HALFRES;

    return true;
  }

  // The r_shadowQuality level's map edge in texels (0 = the game's own size).
  inline int ShadowEdgeFor(const int level)
  {
    if (level < 0)
      return SHADOW_EDGES[0];

    return SHADOW_EDGES[level < 3 ? level : 3];
  }

  // The r_shadowQuality level's penumbra clamp, in texels.
  inline float ShadowMaxTexelsFor(const int level)
  {
    if (level < 0)
      return PCSS_MAX_TEXELS[0];

    return PCSS_MAX_TEXELS[level < 3 ? level : 3];
  }
}
