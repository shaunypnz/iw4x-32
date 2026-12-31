// IW4x-32: the numbers the 2026 lighting switches run on, in one place, shader side.
//
// lighting_math.h is the same table on the C++ side (what a dvar's maths will answer, and the console
// line that will say what this build can run). Three copies of a constant that no gate compares is
// three chances for a lit pixel to disagree with the number a check quoted, so the gate is
// iw4x32/tools/check_lighting.py (with --self-test): it parses this file and lighting_math.h and
// refuses a row that differs, compiles every pass here with glslangValidator, replays the C++
// reference over the .glsl maths, and plants bad rows to prove it sees them. What still does NOT
// exist is a pass that runs this in the game - see the NOT WIRED note in lighting_math.h.
// This file carries NO #version of its own: it is included by the passes, and a #version after an
// include is a compile error.
//
// Credits, the way this tree credits them: the published IDEA and its published constants, nothing
// copied from anyone's source.
//   * GTAO (Sturm, "The Technology of Call of Duty: WWII", SIGGRAPH 2018, and the public GTAO papers):
//     a horizon search over angle slices, cosine-weighted, faded by the sample's distance over a world
//     radius;
//   * PCSS (Fernando, JCGT 2005): the penumbra width follows the distance between blocker and
//     receiver, and the filter's tap spread follows the penumbra;
//   * bloom as a thresholded dual-filter pyramid with weights that sum to 1 (added light must not
//     brighten the frame just by existing);
//   * ACES: Narkowicz' rational fit of the RRT+ODT (published 2015). AgX (Hopper, 2023): log2
//     exposure space, a cubic spline for the shoulder and the toe, and the sRGB transfer split out of
//     the tone curve so a grade stops eating saturation.
// No GPL code is anywhere in this tree.

#define IW4X32_PCSS_TAPS 16
#define IW4X32_BLOOM_MIPS 6
#define IW4X32_GTAO_SLICES 8

// The 16-tap unit disc, in the order the pass walks it - the same 16 pairs as IW4X32_SHADOW_DISC in
// lighting_math.h.
const vec2 IW4X32_SHADOW_DISC[IW4X32_PCSS_TAPS] = vec2[IW4X32_PCSS_TAPS](
    vec2(-0.326212, -0.40581), vec2(-0.840144, -0.07358), vec2(-0.695914, 0.457137),
    vec2(-0.203345, 0.620716), vec2(0.96234, -0.194983), vec2(0.473434, -0.480026),
    vec2(0.519456, 0.767022), vec2(0.185461, -0.893124), vec2(0.507431, 0.064425),
    vec2(0.89642, 0.412458), vec2(-0.32194, -0.932615), vec2(-0.791559, -0.59771),
    vec2(-0.670032, -0.008379), vec2(0.409706, -0.349282), vec2(-0.051478, 0.939022),
    vec2(0.187155, -0.988698));

// GTAO's per-slice starting angle: 8 slices, one angle each, and the second horizon of a slice
// searches from angle + PI. The same 8 numbers as IW4X32_GTAO_SLICE_ANGLES in lighting_math.h.
const float IW4X32_GTAO_SLICE_ANGLES[IW4X32_GTAO_SLICES] = float[IW4X32_GTAO_SLICES](
  0.0, 0.3926991, 0.7853982, 1.1780972, 1.5707963, 1.9634954, 2.3561945, 2.7488936);

// A pixel's disc rotation: the integer hash of its coordinates. A fixed disc is a fixed blur, and a
// per-frame random crawls; a per-pixel hash does neither, and the same pixel keeps its pattern for
// the whole run (which is also what makes the CPU reference comparable to a captured frame).
// IW4X32_TapRotation in lighting_math.h is the same 32-bit maths, and the check pins it.
float IW4X32_TapRotation(const ivec2 at)
{
  uint h = uint(at.x) * 0x9E3779B9u ^ uint(at.y) * 0x85EBCA6Bu;
  h ^= h >> 16u;
  h *= 0x7FEB352Du;
  h ^= h >> 15u;

  return float(h & 0xFFFFu) * 0.0000958738; // (h mod 65536) / 65536 * 2 PI
}

// The penumbra of a PCSS filter, in shadow-map texels: how far the blocker sits in front of the
// receiver, times the light's angular size. 0 means "nothing was in front", which is a hard edge and
// what the stock filter draws. IW4X32_PenumbraTexels in lighting_math.h is the same.
float IW4X32_PenumbraTexels(const float lightRadius, const float receiverZ, const float blockerZ,
                            const float mapEdge, const float maxTexels)
{
  if (receiverZ <= blockerZ || blockerZ <= 0.0)
    return 0.0;

  const float pen = lightRadius * (receiverZ - blockerZ) / receiverZ;

  return min(pen * mapEdge / receiverZ, maxTexels);
}

// GTAO's distance falloff: 1 at the pixel itself, 0 at the world radius, smooth in between (a
// straight line leaves a visible ring where occlusion stops).
float IW4X32_GtaoFalloff(const float sampleDistance, const float radius)
{
  const float t = sampleDistance / max(radius, 0.001);

  return clamp(1.0 - t * t, 0.0, 1.0);
}

// GTAO's spatial filter, the taps the filter dispatch walks (gtao_frag.glsl compiled with
// IW4X32_GTAO_FILTER=1): a star of nine fixed offsets plus one rotated per pixel, the raw half-res
// factor reconstructed out of them. The fixed star alone is a fixed blur at the AO target's texel
// pitch; the rotated tenth tap (IW4X32_TapRotation, the same hash the shadow filter spins its disc
// with) breaks the lattice so what is left of the interleaved sampling stays noise, not ridges.
// IW4X32_GTAO_FILTER_WEIGHTS is each tap's base weight, IW4X32_GtaoFilterWeight the whole weight.
// The star, the weights and that function are the same numbers in lighting_math.h (GtaoFilterWeight
// there), and check_lighting.py refuses a side that drifted.
#define IW4X32_GTAO_FILTER_TAPS 10
const vec2 IW4X32_GTAO_FILTER_OFFSETS[IW4X32_GTAO_FILTER_TAPS] = vec2[IW4X32_GTAO_FILTER_TAPS](
    vec2(0.0, 0.0),
    vec2(1.0, 0.0), vec2(-1.0, 0.0), vec2(0.0, 1.0), vec2(0.0, -1.0),
    vec2(0.5, 0.5), vec2(-0.5, 0.5), vec2(0.5, -0.5), vec2(-0.5, -0.5),
    vec2(0.75, 0.0)); // the tenth: the pass rotates it into the pixel's own angle
const float IW4X32_GTAO_FILTER_WEIGHTS[IW4X32_GTAO_FILTER_TAPS] = float[IW4X32_GTAO_FILTER_TAPS](
    2.0, 1.0, 1.0, 1.0, 1.0, 0.6, 0.6, 0.6, 0.6, 0.8);

// One tap's weight: its base weight, stopped at a depth edge. A tap across an edge samples the AO
// of a different surface, and averaging that into this pixel is the halo a plain blur draws around
// every silhouette - so a tap whose depth moved more than eps past ours counts nothing, linearly.
// (Depth, not AO, decides: two surfaces with the same occlusion but different distances must not
// blend.) The C++ reference is IW4x32Lighting::GtaoFilterWeight.
float IW4X32_GtaoFilterWeight(const float base, const float centerZ, const float sampleZ, const float eps)
{
  return base * clamp(1.0 - abs(centerZ - sampleZ) / max(eps, 1e-4), 0.0, 1.0);
}

// AO into the BRDF's ambient term: the place r_gtao's factor enters the lighting (what the lighting
// pass multiplies is this, not the raw buffer). Two shapes keep it physical-looking:
//   * the sky lobe keeps its light - a pixel whose normal faces the sky keeps whatever the horizon
//     search found for it only in proportion to how much of its hemisphere the sky IS, which is
//     what keeps wall bases dark and wall tops clean instead of uniformly greyed;
//   * ambient fresnel - a grazing view receives more of the surrounding environment, so the factor
//     travels towards 1 (full ambient) as roughness goes to 0 and the view grazes, and metals' sky
//     reflection is not multiplied to black by a dark corridor.
// ambient is the light pass's sum without AO, sky the same pass's sky/IBL term, ao the FILTERED
// GTAO factor (0 occluded, 1 open), skyWeight the pixel's preintegrated share of the sky lobe in
// ambient, fresnel the ambient BRDF's grazing reflectance at this pixel. The C++ reference is
// IW4x32Lighting::AmbientAo, and check_lighting.py pins the two against each other.
vec3 IW4X32_AmbientAo(const vec3 ambient, const vec3 sky, const float ao, const float skyWeight,
                      const float fresnel)
{
  const float occ = mix(1.0, clamp(ao, 0.0, 1.0), 1.0 - skyWeight);

  return ambient * occ + sky * fresnel * (1.0 - occ);
}

// ACES: Narkowicz' rational fit, per channel.
vec3 IW4X32_ACES(const vec3 c)
{
  return clamp((c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14), 0.0, 1.0);
}

// AgX' shoulder and toe in log2 exposure space: identity through the mid (a grey card keeps its
// value), a smoothstep ease into the toe below and into the shoulder above. The four knots are
// IW4X32_AGX_KNOTS in lighting_math.h; the check evaluates both on a pinned sample set.
float IW4X32_AgxCurve(const float x, const vec4 knots)
{
  if (x <= knots.x || x >= knots.w)
    return x;

  if (x <= knots.y)
  {
    const float u = (x - knots.x) / (knots.y - knots.x);

    return knots.x + (knots.y - knots.x) * (u * u * (3.0 - 2.0 * u));
  }

  if (x >= knots.z)
  {
    const float u = (x - knots.z) / (knots.w - knots.z);

    return knots.z + (knots.w - knots.z) * (u * u * (3.0 - 2.0 * u));
  }

  return x;
}
