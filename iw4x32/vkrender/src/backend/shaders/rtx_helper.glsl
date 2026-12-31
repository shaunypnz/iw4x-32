#version 460
// IW4x-32: vk_rtx - the traced half of the game's own lighting shaders.
//
// vk_spirv.c links these functions into its translation of a game pixel shader (tools/gen_rtx_shaders.py
// makes src/backend/rtx_spv.h of them) and calls them where that shader reads:
//   the sun's shadow map      -> rt_sun():      rays to the sun's disc instead of the depth compare
//   the baked ambient light   -> rt_ao():       short rays over the hemisphere, dimming ambient only
//   the reflection cube       -> rt_reflect():  the ray's hit, looked up in the cube where it really is
// so only lit surfaces pay for rays, and nothing drawn later (smoke, HUD) is touched.
#extension GL_EXT_ray_query : require
#extension GL_EXT_nonuniform_qualifier : require

layout(set = 1, binding = 0) uniform accelerationStructureEXT rtScene;
struct AlphaTri { float uv[6]; uint tex; };
layout(set = 1, binding = 1, std430) readonly buffer RtAlpha { AlphaTri rtAlpha[]; };
layout(set = 1, binding = 2) uniform sampler2D rtTex[];
// The pixel shader's own constant block: ps_3_0 ends at c223, the rows from 240 are ours (vk_rtx.h).
// What the last frame settled on, and this one's: sun, ambient, distance, how many frames went into it.
layout(set = 1, binding = 3, rgba16f) readonly uniform image2D rtBefore;
layout(set = 1, binding = 4, rgba16f) writeonly uniform image2D rtNow;
layout(set = 0, binding = 1) uniform RtPs { vec4 rtC[256]; };

#define C_DX rtC[240]    // position = w * (ndc.x * DX + ndc.y * DY + D1) + D0, relative to the eye; .w: rt_rest
#define C_DY rtC[241]    // .w: which effects, as r_rtEffects
#define C_D1 rtC[242]    // .w: how far a sun ray goes
#define C_D0 rtC[243]    // .w: the sun disc's radius over its distance
#define C_EYE rtC[244]   // .w: how far an ambient ray goes
#define C_SUN rtC[245]   // towards the sun; .w: rays per pixel
#define C_VP rtC[246]    // viewport x, y, 2 / width, 2 / height
#define C_PROBE rtC[247] // the bound reflection probe's place; .w: 1 when it is known
#define C_AO rtC[248]    // ambient rays, strength, reflection strength, noise phase

#define C_PREV(r) rtC[249 + (r)] // the last frame's clip x, y, w from a place relative to its eye
#define C_PREVEYE rtC[252]       // that eye; .w: 0 = no history, 1 = the map's view, 2 = held by the viewer (rt_held)

#define C_TUNE rtC[253]          // ambient light fades from .x to .y away; leaves get one ray beyond .z; .w: frames to settle

#define DYNAMIC 0xFFFFFFu // the custom index of whatever moves; the map's own carry their alpha base

vec3 rtPos, rtNormal; // the place rays leave from: just off the surface
vec3 rtAt;            // the surface itself
float rtDist, rtNoise;
vec4 rtOld, rtNew; // as in rtBefore; negative = not known
ivec2 rtPixel;

// The weapon in hand. It sways on the screen, so no pixel of the last frame shows the same piece of it: averaged over
// frames, its light trailed behind it. It takes none of the past, and the same few rays at every pixel instead of
// noise. The weapon is not in the scene it is traced against, so what falls on it is broad, and that shows no grain.
bool rt_held()
{
  return C_PREVEYE.w > 1.5;
}

float traced(const vec3 from, const vec3 dir, const float tmin, const float tmax, const uint flags,
             out uint custom)
{
  rayQueryEXT q;
  rayQueryInitializeEXT(q, rtScene, flags, 0xFF, from, tmin, dir, tmax);
  while (rayQueryProceedEXT(q))
  {
    // only alpha-tested triangles come here: a hit counts where the texture is solid
    uint base = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, false));
    uint tri = base + uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, false));
    vec2 b = rayQueryGetIntersectionBarycentricsEXT(q, false);
    vec2 uv = vec2(rtAlpha[tri].uv[0], rtAlpha[tri].uv[1]) * (1.0 - b.x - b.y) +
              vec2(rtAlpha[tri].uv[2], rtAlpha[tri].uv[3]) * b.x +
              vec2(rtAlpha[tri].uv[4], rtAlpha[tri].uv[5]) * b.y;
    if (textureLod(rtTex[nonuniformEXT(rtAlpha[tri].tex)], uv, 0.0).a >= 0.5)
    {
      rayQueryConfirmIntersectionEXT(q);
    }
  }
  if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
  {
    custom = 0u;
    return -1.0;
  }
  custom = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
  return rayQueryGetIntersectionTEXT(q, true);
}

// Where this pixel is, once, before any branch: the derivatives need the whole quad.
void rt_setup(const vec4 frag)
{
  vec2 ndc = vec2((frag.x - C_VP.x) * C_VP.z - 1.0, 1.0 - (frag.y - C_VP.y) * C_VP.w);
  vec3 p = (C_DX.xyz * ndc.x + C_DY.xyz * ndc.y + C_D1.xyz) / frag.w + C_D0.xyz;
  vec3 n = cross(dFdx(p), dFdy(p));
  float l = length(n);

  n = l > 0.0 ? n / l : vec3(0.0, 0.0, 1.0);
  rtNormal = dot(n, p) > 0.0 ? -n : n;
  rtDist = length(p);
  rtAt = p + C_EYE.xyz;
  rtPos = rtAt + rtNormal * (0.1 + rtDist * 0.001);
  rtNoise = rt_held() ? 0.0 : fract(52.9829189 * fract(dot(frag.xy + C_AO.w * 5.588238, vec2(0.06711056, 0.00583715))));
  rtOld = rtNew = vec4(-1.0, -1.0, rtDist, 0.0);
  rtPixel = ivec2(frag.xy);
}

// The light this place had in the last frame: from the four pixels around where it was, those that show
// the same distance. Only for draws that write depth and discard nothing (vk_draw.c decides).
void rt_history(const vec4 frag)
{
  ivec2 size = imageSize(rtBefore);
  vec2 at = frag.xy - 0.5;
  float dist = rtDist, weight = 0.0;
  vec4 sum = vec4(0.0);
  vec2 known = vec2(0.0); // how much of the weight knew the sun, and the ambient

  if (C_PREVEYE.w < 0.5 || rt_held())
  {
    return;
  }
  {
    vec3 p = rtAt - C_PREVEYE.xyz; // not rtPos: that light crept a fraction of a pixel every frame
    vec3 clip = vec3(dot(C_PREV(0), vec4(p, 1.0)), dot(C_PREV(1), vec4(p, 1.0)), dot(C_PREV(2), vec4(p, 1.0)));

    if (clip.z <= 0.0)
    {
      return;
    }
    at = C_VP.xy + vec2(clip.x / clip.z + 1.0, 1.0 - clip.y / clip.z) / C_VP.zw - 0.5;
    dist = length(p);
  }
  for (int i = 0; i < 4; i++)
  {
    ivec2 q = ivec2(floor(at)) + ivec2(i & 1, i >> 1);
    vec2 f = 1.0 - abs(at - vec2(q));
    vec4 h;

    if (any(lessThan(q, ivec2(0))) || any(greaterThanEqual(q, size)))
    {
      continue;
    }
    h = imageLoad(rtBefore, q);
    if (h.w > 0.0 && abs(h.z - dist) < 1.0 + dist * 0.02)
    {
      float w = f.x * f.y + 0.001;

      vec2 k = vec2(greaterThanEqual(h.xy, vec2(0.0))) * w;

      sum += vec4(h.xy * k, h.zw * w);
      known += k;
      weight += w;
    }
  }
  if (weight > 0.01)
  {
    rtOld = vec4(known.x > 0.0 ? sum.x / known.x : -1.0, known.y > 0.0 ? sum.y / known.y : -1.0,
                 sum.zw / weight);
  }
}

// One effect's new answer into its history. A big step is a real change (somebody's shadow arrives), not
// noise: that one is followed at once.
float settle(const float old, const float now)
{
  float frames = min(rtOld.w, 15.0);

  if (old < 0.0 || frames < 0.5)
  {
    return now;
  }
  return mix(old, now, abs(now - old) > 0.75 ? 0.6 : 1.0 / (frames + 1.0));
}

void rt_store()
{
  imageStore(rtNow, rtPixel, vec4(rtNew.xy, rtDist, min(rtOld.w, 15.0) + 1.0));
}

void basis(const vec3 n, out vec3 a, out vec3 b)
{
  float s = n.z >= 0.0 ? 1.0 : -1.0, k = -1.0 / (s + n.z), m = n.x * n.y * k;

  a = vec3(1.0 + s * n.x * n.x * k, s * m, -s * n.x);
  b = vec3(m, s + n.y * n.y * k, -n.y);
}

// A pixel whose light has settled over enough frames traces once every C_DX.w frames, its neighbours in the
// frames between: most of the picture, most of the time (4K on an RX 9070: two thirds of a frame was rays).
bool rt_rest()
{
  int every = int(C_DX.w);
  // 8x8 pixels at a time, and every 2x2 of those hold every turn: a graphics card runs pixels in such blocks, and
  // one that traces for a quarter of them takes about as long as one that traces for all.
  ivec2 block = rtPixel >> 3;
  int turn = (block.x & 1) + ((block.x ^ block.y) & 1) * 2;

  if ((int(C_DY.w) & 16) != 0) // a blended layer: the ground below it does the averaging
  {
    return rtOld.w > 2.5;
  }
  return every > 1 && rtOld.w > C_TUNE.w && (turn + int(C_AO.w)) % every != 0;
}

// Can this draw lean on the frames before it at all? What has holes or blends (leaves, glass) cannot, and
// it covers the screen many times over: it gets the plain number of rays, not a new place's double.
bool rt_averages()
{
  return (int(C_DY.w) & 8) != 0;
}

// How many of these rays, spread over the sun's disc, reach the sun.
float sun_rays(const vec3 a, const vec3 b, const int rays, const float turn)
{
  float lit = 0.0;
  uint custom;

  for (int i = 0; i < rays; i++)
  {
    float r = sqrt((float(i) + 0.5) / float(rays)) * C_D0.w, phi = float(i) * 2.3999632 + turn + rtNoise * 6.2831853;
    vec3 dir = normalize(C_SUN.xyz + a * (r * cos(phi)) + b * (r * sin(phi)));

    lit += traced(rtPos, dir, 0.5 + rtDist * 0.002, C_D1.w,
                  gl_RayFlagsTerminateOnFirstHitEXT, custom) < 0.0 ? 1.0 : 0.0;
  }
  return lit;
}

// 1 = lit, 0 = in shadow, between them in the soft edge
float rt_sun()
{
  vec3 a, b;
  // a new place has no past to lean on
  int rays = rt_held() ? 4 : max(int(C_SUN.w), 1) * (rtOld.w < 2.5 && rt_averages() ? 2 : 1);
  float lit;

  if (!rt_averages() && !rt_held() && rtDist > C_TUNE.z)
  {
    rays = 1;
  }
  if (rtOld.x >= 0.0 && rt_rest())
  {
    rtNew.x = rtOld.x;
    return rtNew.x;
  }
  basis(C_SUN.xyz, a, b);
  lit = sun_rays(a, b, rays, 0.0) / float(rays);
  // Through a fence, or at a soft edge, every ray of one frame may hit a wire. Before that is followed as a real
  // change (settle), four more rays have to say the same; without them it was a black speck in the sand.
  if (rtOld.x >= 0.0 && rtOld.w > 2.5 && abs(lit - rtOld.x) > 0.75)
  {
    lit = (lit * float(rays) + sun_rays(a, b, 4, 1.2)) / float(rays + 4);
  }
  rtNew.x = settle(rtOld.x, lit);
  return rtNew.x;
}

float rt_ao()
{
  vec3 a, b;
  int rays = rt_held() ? 5 : max(int(C_AO.x), 1) * (rtOld.w < 2.5 && rt_averages() ? 2 : 1);
  float open = 0.0, far = smoothstep(C_TUNE.x, C_TUNE.y, rtDist);
  uint custom;

  if (far >= 1.0 || (!rt_averages() && !rt_held() && rtDist > C_TUNE.z))
  {
    rtNew.y = 1.0;
    return 1.0;
  }

  if (rtOld.y >= 0.0 && rt_rest())
  {
    rtNew.y = rtOld.y;
    return sqrt(mix(1.0, rtNew.y, C_AO.y));
  }
  basis(rtNormal, a, b);
  for (int i = 0; i < rays; i++)
  {
    float u = (float(i) + 0.5) / float(rays), phi = float(i) * 2.3999632 + rtNoise * 6.2831853, r = sqrt(u);
    vec3 dir = a * (r * cos(phi)) + b * (r * sin(phi)) + rtNormal * sqrt(1.0 - u);
    float t = traced(rtPos, dir, 0.1 + rtDist * 0.001, C_EYE.w, 0u, custom);

    open += t < 0.0 ? 1.0 : smoothstep(0.0, 1.0, t / C_EYE.w);
  }
  rtNew.y = settle(rtOld.y, mix(open / float(rays), 1.0, far));
  return sqrt(mix(1.0, rtNew.y, C_AO.y)); // the shader squares the light it scales
}

// The direction to read the cube in (xyz), and what to scale the colour by (w).
vec4 rt_reflect(const vec3 dir)
{
  vec3 d = normalize(dir);
  float t = 0.0; // 0 = the sky, below = whatever moves

  // One ray for every 2x2 pixels: the first of them traces, the others read its answer as a difference to
  // their own 0. The cube is far blurrier than that; the direction it is read in stays each pixel's own.
  if (((rtPixel.x | rtPixel.y) & 1) == 0)
  {
    uint custom;

    // Leaves count as solid here: the answer only moves the place a blurry cube is read at, and asking every leaf
    // on the way for its holes is slow.
    t = traced(rtPos, d, 0.5 + rtDist * 0.002, 4096.0, gl_RayFlagsOpaqueEXT, custom);
    t = t < 0.0 ? 0.0 : custom == DYNAMIC ? -t : t;
  }
  t -= (rtPixel.x & 1) != 0 ? dFdxFine(t) : 0.0;
  t -= (rtPixel.y & 1) != 0 ? dFdyFine(t) : 0.0;
  if (t == 0.0)
  {
    return vec4(dir, 1.0); // the sky: the cube has it, infinitely far away
  }
  if (t < 0.0)
  {
    return vec4(dir, mix(1.0, 0.5, C_AO.z)); // a player or a vehicle, in front of what the cube shows
  }
  if (C_PROBE.w <= 0.0)
  {
    return vec4(dir, 1.0);
  }
  return vec4(mix(d, normalize(rtPos + d * t - C_PROBE.xyz), C_AO.z), 1.0);
}

layout(location = 0) out vec4 o;
void main() // never linked; it keeps the compiler from dropping the functions
{
  rt_setup(vec4(1.0));
  rt_history(vec4(1.0));
  o = vec4(rt_sun(), rt_ao(), 0.0, 0.0) + rt_reflect(vec3(1.0));
  rt_store();
}
