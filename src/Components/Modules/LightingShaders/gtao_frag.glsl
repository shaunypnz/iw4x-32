#version 450
#extension GL_GOOGLE_include_directive : require
// IW4x-32: r_gtao - ground-truth ambient occlusion, the pass itself.
//
// One full-screen pass over the scene's depth and normals, AO into R of an R8 target that the
// lighting pass multiplies into the scene's ambient term (IW4X32_AmbientAo in lighting_math.glsl is
// the multiply). It is a pass of OUR renderer (iw4x32/vkrender), not of Direct3D 9: the engine's own
// pipeline is what it is, and this tree does not fake an AO buffer it has no depth for.
//
// The same source compiled two ways is the pass and its filter. Compile with IW4X32_GTAO_FILTER=1
// for the SECOND dispatch - the spatial filter over the raw factor (the star and the edge stop in
// lighting_math.glsl) - and without it, as written, for the horizon search itself. One main per
// compilation is what GLSL allows; the renderer dispatches the two with the two SPIR-V modules out
// of this one file, which is also why their bindings are numbered independently.
//
// NOT WIRED YET: no build file compiles this, no pipeline owns it and no dvar dispatches it - r_gtao
// is not registered, so the string is not in the built DLL at all. It waits on the renderer drawing a
// world with a depth buffer (see the NOT WIRED note in lighting_math.h). What DOES exist is the gate
// iw4x32/tools/check_lighting.py: it compiles this file both ways with glslangValidator and pins its
// maths against the C++ reference, so "not wired" can never quietly mean "not checked".
//
// What it reads, and why the switch cannot be cheaper than that:
//   * depth: the scene's depth, in world distance from the camera. IW4x-32 renders floatz
//     (r_floatz), so this is a straight read - no reconstruction of a 24-bit buffer;
//   * normal: the octahedral normal the G-buffer already carries. GTAO needs a normal to weight the
//     hemisphere; without one it is a depth-difference blur that darkens every edge on the screen;
//   * projection: the row of the projection matrix that turns a screen offset into a world offset,
//     so a sample's distance is measured in world inches and not in texels.
//
// The algorithm is GTAO's (credits in lighting_math.glsl): over IW4X32_GTAO_SLICES angle slices,
// march both ways from the pixel, keep the highest horizon each way, and integrate the cosine-weighted
// difference between the two horizons and the surface's own orientation. Samples fade by their world
// distance (IW4X32_GtaoFalloff) so occlusion stops at the radius instead of in a ring.
//
// r_gtao picks the level: 1 half-resolution (this pass runs at half the extent and the lighting pass
// bilinearly samples the result), 2 full resolution. 0 does not dispatch it at all - the level is
// read by the renderer, not here. A half-res factor reaches the lighting pass through the filter
// dispatch, or its interleaved spiral lands on the bilinear as pattern.

#ifndef IW4X32_GTAO_FILTER
#define IW4X32_GTAO_FILTER 0
#endif

#include "lighting_math.glsl"

#if IW4X32_GTAO_FILTER == 0

layout(binding = 0) uniform sampler2D sceneDepth;   // R32F, world distance from the camera
layout(binding = 1) uniform sampler2D sceneNormal;  // octahedral, [-1,1] in xy after decode

layout(location = 0) out float outOcclusion;

layout(push_constant) uniform GtaoPush
{
  vec4 params0; // x intensity, y radius (world), z slice count, w steps per horizon
  vec4 projRow; // the projection row that maps ndc.x onto world.x at the sample's depth
  vec4 projRowZ; // the same for depth: z extent of the frustum at unit depth
} ;

const vec2 GOLDEN = vec2(0.618034, 0.4285714); // the interleaved offset pattern: consecutive pixels
                                               // land on consecutive points of the same spiral, which
                                               // is what turns the missing samples into noise instead
                                               // of into a pattern

vec3 octDecode(vec2 f)
{
  f = f * 2.0 - 1.0;
  vec3 n = vec3(f.xy, 1.0 - abs(f.x) - abs(f.y));
  const float t = max(-n.z, 0.0);
  n.x += n.x >= 0.0 ? -t : t;
  n.y += n.y >= 0.0 ? -t : t;

  return normalize(n);
}

// One horizon search: march `steps` samples along `dir` from the pixel, and answer the tangent of the
// steepest occluder found (0 = nothing above the surface's own plane).
float searchHorizon(const ivec2 at, const vec2 dir, const float stepTexels, const float viewZ,
                    const int steps, const float radius)
{
  float tanHorizon = 0.0;
  float occluderHeight = 0.0; // running maximum: a nearer sample cannot be beaten by a lower one

  for (int i = 1; i <= steps; ++i)
  {
    const vec2 off = dir * (stepTexels * float(i));
    const ivec2 sampleAt = at + ivec2(off);
    const float sampleZ = texelFetch(sceneDepth, clamp(sampleAt, ivec2(0), textureSize(sceneDepth, 0) - ivec2(1)), 0).r;
    const float sampleDistance = IW4X32_GtaoFalloff(abs(viewZ - sampleZ), radius);

    if (sampleDistance <= 0.0)
      continue;

    // The height of that sample above our own plane, over its horizontal distance: the tangent of the
    // angle to it. projRow carries the world-per-texel scale at our depth.
    const float height = (viewZ - sampleZ) * projRowZ.z;
    const float horizontal = max(length(off) * projRow.x * viewZ, 1e-3);
    const float tanSample = height / horizontal;

    if (tanSample * sampleDistance > occluderHeight)
    {
      occluderHeight = tanSample * sampleDistance;
      tanHorizon = max(tanHorizon, tanSample);
    }
  }

  return tanHorizon;
}

void main()
{
  const ivec2 at = ivec2(gl_FragCoord.xy);
  const vec2 uv = gl_FragCoord.xy / vec2(textureSize(sceneDepth, 0));

  const float viewZ = texelFetch(sceneDepth, at, 0).r;

  if (viewZ <= 0.0)
  {
    outOcclusion = 1.0; // sky and cleared pixels occlude nothing
    return;
  }

  const vec3 normal = octDecode(texture(sceneNormal, uv).xy);
  const float radius = params0.y;
  const int slices = int(params0.z);
  const int steps = int(params0.w);

  // The pixel's own corner on the spiral, so adjacent pixels do not sample the same offsets.
  const float jitter = fract(dot(vec2(at), GOLDEN));

  float sum = 0.0;

  for (int s = 0; s < slices; ++s)
  {
    const float angle = IW4X32_GTAO_SLICE_ANGLES[s % IW4X32_GTAO_SLICES] + jitter * 0.3926991;
    const vec2 dir = vec2(cos(angle), sin(angle));

    const float h1 = searchHorizon(at, dir, 1.0 + jitter, viewZ, steps, radius);
    const float h2 = searchHorizon(at, -dir, 1.0 + jitter, viewZ, steps, radius);

    // The integral of the cosine-weighted difference between the two horizons and the surface's
    // normal, in this slice's plane. GTAO's own closed form, in the angle space of the slice.
    const float nAngle = atan(normal.y, normal.x);
    const float gamma = angle - nAngle;
    const float c1 = 0.5 * (-2.0 * h1 * cos(gamma) + 2.0 * asin(clamp(h1, -1.0, 1.0)));
    const float c2 = 0.5 * (-2.0 * h2 * cos(gamma) + 2.0 * asin(clamp(h2, -1.0, 1.0)));

    sum += max(c1 + c2, 0.0);
  }

  const float ao = clamp(1.0 - params0.x * (sum / float(max(slices, 1))) * 0.3183099, 0.0, 1.0);

  outOcclusion = ao;
}

#else // IW4X32_GTAO_FILTER == 1: the spatial filter over the raw factor

layout(binding = 0) uniform sampler2D aoRaw;      // the horizon pass's R8, unfiltered
layout(binding = 1) uniform sampler2D filterDepth; // the scene depth AT THE AO TARGET's texel

layout(location = 0) out float outOcclusion;

layout(push_constant) uniform GtaoFilterPush
{
  vec4 params0; // x tap radius in AO texels, y the depth edge epsilon (same units as filterDepth)
} ;

void main()
{
  const ivec2 at = ivec2(gl_FragCoord.xy);
  const float centerZ = texelFetch(filterDepth, at, 0).r;
  const float centerAo = texelFetch(aoRaw, at, 0).r;

  // Cleared depth is sky, and the horizon pass wrote it 1.0; a filter across a sky/geometry edge
  // would bleed that 1.0 onto the geometry beside it. The centre's own value stands.
  if (centerZ <= 0.0)
  {
    outOcclusion = centerAo;
    return;
  }

  // The tenth tap's rotation, and so the star is never axis-aligned for every pixel at once.
  const float rot = IW4X32_TapRotation(at);
  const vec2 radius = vec2(params0.x);

  float sum = 0.0;
  float weights = 0.0;

  for (int t = 0; t < IW4X32_GTAO_FILTER_TAPS; ++t)
  {
    vec2 off = IW4X32_GTAO_FILTER_OFFSETS[t];

    if (t == IW4X32_GTAO_FILTER_TAPS - 1)
      off = vec2(cos(rot), sin(rot)) * off.x; // the table keeps its radius in x; the angle is ours

    const ivec2 sampleAt = at + ivec2(off * radius);
    const float sampleZ = texelFetch(filterDepth, clamp(sampleAt, ivec2(0),
                                                         textureSize(filterDepth, 0) - ivec2(1)), 0).r;
    const float w = IW4X32_GtaoFilterWeight(IW4X32_GTAO_FILTER_WEIGHTS[t], centerZ, sampleZ, params0.y);

    sum += w * texelFetch(aoRaw, clamp(sampleAt, ivec2(0),
                                       textureSize(aoRaw, 0) - ivec2(1)), 0).r;
    weights += w;
  }

  // All nine stopped taps and the centre's own base weight always survive: weights >= 2.0, the sum
  // can never be an empty average. A tap that fell off the target read a clamped edge texel and
  // paid for it in the edge stop if that texel's depth disagrees.
  outOcclusion = clamp(sum / weights, 0.0, 1.0);
}

#endif
