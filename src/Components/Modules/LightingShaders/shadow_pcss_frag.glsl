#version 450
#extension GL_GOOGLE_include_directive : require
// IW4x-32: r_shadowQuality - the sun's shadow, PCSS-style soft.
//
// One lookup of the sun's shadow map, in three stages, in the order PCSS does them (credits in
// lighting_math.glsl).
//
// PARTLY WIRED (2026-12): r_shadowQuality is a dvar of the built DLL (IW4x32Vk.cpp registers it and
// its levels answer from lighting_math.h), but nothing compiles or dispatches THIS pass yet and the
// bigger sun map is a renderer decision its sun-shadow step has not ported - see the dvar's own
// console line, which says the frame is the stock one whatever the level.
//
// The three stages:
//
//   1. blocker search   march from the pixel's own depth towards the light over a window of taps and
//                       keep the mean depth and the mean occlusion of what was in front;
//   2. penumbra         the penumbra follows the distance between the blocker and the receiver
//                       (IW4X32_PenumbraTexels) and is clamped by the quality level;
//   3. filter           16 taps of a unit disc (IW4X32_SHADOW_DISC), rotated per pixel
//                       (IW4X32_TapRotation) so the tap pattern does not smear into a direction, and
//                       spread by the penumbra.
//
// r_shadowQuality picks the map edge (1024 / 2048 / 4096, level 0 = the game's own size and the
// game's own filter, which is the stock look) and the penumbra clamp. The tap COUNT is the cost and
// it is the same at every level: what a higher level buys is a finer texel, so the same 16 taps land
// on less blur - which is the whole point of going to 4096 rather than blurring 1024 harder.
//
// The map is a depth texture: R32F for our own renderer (iw4x32/vkrender), sampled with no filter
// because a filtered depth read between a blocker and the sky answers a depth that is neither.

#include "lighting_math.glsl"

layout(binding = 0) uniform sampler2DShadow sunShadow; // the sun's depth map, compare-mode
layout(binding = 1) uniform sampler2D blockerDepth;   // the same map, unfiltered, for the blocker march

layout(location = 0) in vec2 vShadowUv;    // into the sun's map, already projected
layout(location = 1) in float vReceiverZ;  // the same pixel's depth in the map, 0..1: the compare value
layout(location = 2) in float vReceiverWZ; // and in world units, which is what a penumbra is made of
layout(location = 3) in flat ivec2 vPixel; // the screen pixel: only its hash is used, for the rotation

layout(location = 0) out float outShadow;  // 1 = lit, 0 = fully in the sun's shadow

layout(push_constant) uniform ShadowPush
{
  vec4 params0; // x lightRadius (world), y mapEdge (texels), z penumbra clamp (texels), w blocker steps
  vec4 params1; // x depthScale: world units per map unit (map depth * this = world depth)
};

// Stage 1: the mean depth and occlusion of what sits between the light and this pixel, over a window
// of `steps` taps around it. Cheap and deliberately biased towards the NEAREST blocker: a mean
// penumbra that a far blocker dilutes softens edges that should stay crisp.
vec2 blockerSearch(const vec2 uv, const float receiverZ, const float mapEdge, const int steps)
{
  // The raw depth, not the compare answer: a filtered depth between a blocker and the sky is a depth
  // that is neither of them. (blockerDepth is the same image, bound without compare.)
  float sumDepth = 0.0;
  float sumBlock = 0.0;
  float nearest = 0.0;

  for (int i = 0; i < steps; ++i)
  {
    // Walk the same disc as the filter, at a fixed spread: the window is a fraction of a texel and
    // does not depend on the penumbra (that is what stage 2 is for).
    const vec2 off = IW4X32_SHADOW_DISC[i % IW4X32_PCSS_TAPS] * (1.0 / mapEdge);
    const float blockerZ = texture(blockerDepth, uv + off).r;

    if (blockerZ > 0.0 && blockerZ < receiverZ)
    {
      sumDepth += blockerZ;
      sumBlock += 1.0;
      nearest = nearest == 0.0 ? blockerZ : min(nearest, blockerZ);
    }
  }

  if (sumBlock <= 0.0)
    return vec2(0.0); // nothing in front: a hard edge, and the stock answer

  // The nearest blocker carries the penumbra; the mean only says how much of the window it covers.
  return vec2(nearest, sumBlock / float(steps));
}

void main()
{
  const float mapEdge = params0.y;

  if (mapEdge <= 0.0)
  {
    // r_shadowQuality 0: this pass should not have been dispatched (the renderer asks for the game's
    // own sun shadow then). Answering "lit" is the only honest thing left, and it is not the stock
    // picture - which is why the renderer must not run this at level 0.
    outShadow = 1.0;
    return;
  }

  const float receiverZ = vReceiverZ;
  const vec2 blocker = blockerSearch(vShadowUv, receiverZ, mapEdge, max(int(params0.w), 4));

  // The penumbra is worked out in world units (that is what a light's size and a distance between two
  // surfaces are) and comes back in texels.
  const float receiverWZ = vReceiverWZ;
  const float blockerWZ = blocker.x * params1.x;
  const float penumbraTexels = IW4X32_PenumbraTexels(params0.x, receiverWZ, blockerWZ, mapEdge,
                                                    params0.z);

  if (penumbraTexels <= 0.0 || blocker.y <= 0.0)
  {
    outShadow = texture(sunShadow, vec3(vShadowUv, receiverZ));
    return;
  }

  // Stage 3: the disc, rotated for this pixel and spread by the penumbra. 16 taps, whatever the
  // level - the level changed the texel size, not the tap count.
  const float rotation = IW4X32_TapRotation(vPixel);
  const float c = cos(rotation), s = sin(rotation);
  // IW4x-32: vec2(...) spelled out - a lone float does not widen to a vec2 in GLSL, and this is
  // what glslangValidator says when the gate compiles the pass for the first time (r5423 lighting,
  // check_lighting.py "glsl" gate).
  const vec2 spread = vec2(penumbraTexels / mapEdge);

  float sum = 0.0;

  for (int i = 0; i < IW4X32_PCSS_TAPS; ++i)
  {
    const vec2 tap = vec2(IW4X32_SHADOW_DISC[i].x * c - IW4X32_SHADOW_DISC[i].y * s,
                          IW4X32_SHADOW_DISC[i].x * s + IW4X32_SHADOW_DISC[i].y * c);

    sum += texture(sunShadow, vec3(vShadowUv + tap * spread, receiverZ));
  }

  outShadow = sum / float(IW4X32_PCSS_TAPS);
}
