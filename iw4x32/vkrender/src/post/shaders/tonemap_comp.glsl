#version 450
// IW4x-32 (feat/x64-modern-lighting-p4): the composite - the drawn frame plus the bloom chain's
// light, through the selected tonemap, to the screen. One pass, three variants selected at
// pipeline creation (the generator compiles this source three times, -DIW4X32_TONEMAP_MODE=0/1/2):
//
//   0  stock/gamma: the frame as the game drew it, plus the bloom - the identity the defaults run
//   1  ACES: Narkowicz' rational fit (the published constants), per channel, on the linearised
//      frame - the filmic S-curve that rolls highlights off instead of clipping them
//   2  AgX: the fit curve's toe and shoulder in log2 exposure (the same smoothstep shape the
//      tree's lighting_math.h carries), entered from the linearised frame
//
// The frame arrives display-referred (the game draws SDR), so 1 and 2 linearise it first and
// re-encode after: a curve fed gamma-encoded values would lift the mid tones twice.
// Own code from the published curves; no table or text of any reference is used.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uBase; // the drawn frame, full size
layout(binding = 1) uniform sampler2D uBloom; // the chain's light, the top accumulation (half size)
layout(binding = 2) uniform sampler2D uUnused; // the shared set's spare sampled slot
layout(binding = 3, rgba8) uniform writeonly image2D uOut; // the frame, written back
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;
// size = the frame's extent; a.x = bloom intensity (the chain's weights are normalised, so 1.0
// adds the chain's light at its own energy); a.y = exposure multiplier before the curve

#ifndef IW4X32_TONEMAP_MODE
#define IW4X32_TONEMAP_MODE 0
#endif

vec3 toLinear(vec3 c)
{
  return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045)));
}

vec3 toSrgb(vec3 c)
{
  return mix(c * 12.92, 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055,
             greaterThan(c, vec3(0.0031308)));
}

#if IW4X32_TONEMAP_MODE == 1
// ACES: Narkowicz' rational fit, per channel (the published constants 2.51/0.03/2.43/0.59/0.14).
vec3 tonemap(vec3 c)
{
  vec3 v = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
  return clamp(v, 0.0, 1.0);
}
#elif IW4X32_TONEMAP_MODE == 2
// AgX' shoulder and toe in log2 exposure, one channel: identity through the mid, an ease into the
// toe and into the shoulder (the same smoothstep shape as lighting_math.h's AgxCurve, and the
// same knots: -4, -1.5, 1, 3 in log2 exposure).
float agxChannel(float x)
{
  const vec4 knots = vec4(-4.0, -1.5, 1.0, 3.0);

  if (x <= knots.x || x >= knots.w)
    return x;
  if (x <= knots.y)
  {
    float u = (x - knots.x) / (knots.y - knots.x);
    return knots.x + (knots.y - knots.x) * (u * u * (3.0 - 2.0 * u));
  }
  if (x >= knots.z)
  {
    float u = (x - knots.z) / (knots.w - knots.z);
    return knots.z + (knots.w - knots.z) * (u * u * (3.0 - 2.0 * u));
  }
  return x;
}

vec3 tonemap(vec3 c)
{
  // log2 of the linear frame, clamped where the curve is identity anyway, so a black or a blown
  // pixel cannot ask for log2(0).
  vec3 l = clamp(log2(max(c, vec3(1.0 / 65536.0))), vec3(-8.0), vec3(8.0));
  l.x = agxChannel(l.x);
  l.y = agxChannel(l.y);
  l.z = agxChannel(l.z);
  return clamp(exp2(l), 0.0, 1.0);
}
#else
// Stock/gamma: the frame as drawn. The bloom is added BEFORE this pass's own clamp, so the chain
// still rolls off at the top of the range instead of clipping.
vec3 tonemap(vec3 c)
{
  return c;
}
#endif

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;

  vec2 uv = (vec2(p) + 0.5) / vec2(pc.size.xy);
  vec3 base = texture(uBase, uv).rgb;
  vec3 bloom = texture(uBloom, uv).rgb; // the chain's mip 0, stretched to the frame by the sampler
  vec3 c = base + bloom * pc.a.x;

#if IW4X32_TONEMAP_MODE == 0
  // The stock path: no linearise, no curve - the frame plus the bloom, clamped. What the game
  // drew stays what is shown; the chain's light is the only addition.
  imageStore(uOut, p, vec4(clamp(c, 0.0, 1.0), 1.0));
#else
  c = toLinear(c) * pc.a.y;
  imageStore(uOut, p, vec4(clamp(toSrgb(tonemap(c)), 0.0, 1.0), 1.0));
#endif
}
