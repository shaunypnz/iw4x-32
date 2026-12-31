// IW4x-32: MVFG - frame generation from the renderer's own motion vectors and depth, as Vulkan compute passes.
//
//
// Ported from larp's mvfg.hlsl (github.com/gamingwithhomie/larp, crates/larp-gpu/src/mvfg.hlsl at eb85fe3,
// GPL-3.0-or-later), itself ported from the PS5 frame generator of the same title. The rules and their numbers are
// larp's, unchanged: they were tuned against real frames there, and a port that "improves" one is no longer the
// thing that was tuned. What changed is only the shape Vulkan asks for:
//
//   - the pyramid: HLSL indexes RWTexture2D lvl[7] with a constant; Vulkan would need
//     shaderStorageImageArrayDynamicIndexing for that, so passes 4 and 5 see two images (set 1: the finer level and
//     the coarser one) and the host binds one set per level pair. Passes 0, 3 and 6 use level 0 from set 0.
//   - the output is set 2, one set per generated frame.
//   - pass 7 (larp's interface pass) is not here: it puts a HUD back over frames generated from pictures without
//     one, and our renderer draws its UI after generation instead.
//   - HDR (F_HDR, PQ) is kept in the arithmetic but the output is rgba8: mvfg_vk.c never sets the flag yet.
//
// Convention (larp's): motion vectors in render pixels after vscale, pointing from frame B (the newer, t = 1) to
// frame A (the older, t = 0): A(p + m(p)) = B(p). Depth is used as rz, 1 at the near plane and 0 at the far one (the
// depth itself where it is inverted, else 1 - depth), so "farther" is "smaller" in every comparison.
//
// passes: 1 prep (B's motion dilated by nearest depth), 0 clear (keys and level 0, before each generated frame),
// 2 scatter keys (B's texels to time t, 2x2 footprint, the nearest wins), 3 scatter motion (the winners),
// 4 pyramid down (farthest valid child), 5 pyramid up (holes take the parent), 6 resolve at the picture's size.
// One source, compiled once per pass with -DPASS=n (tools/gen_mvfg_shaders.py).

#version 450

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

// 64 bytes, in this order: struct iw4x32_mvfg_push in mvfg_vk.h.
layout(push_constant) uniform MvfgPush
{
  uvec2 rsz;    // the size of B's motion and depth in use (render pixels)
  uvec2 rszA;   // A's
  uvec2 osz;    // the picture's size
  vec2 vscale;  // B's motion vectors to render pixels
  vec2 vscaleA; // A's
  float t;      // this generated frame's time, 0 (A) to 1 (B)
  uint level;   // passes 4 and 5: the finer level of the two
  uint flags;
  float nearp;  // the near and far plane distances
  float farp;
  uint pad0;
}
pc;

#define F_DEPTH_INVERTED 1u
#define F_HDR 2u
#define F_SHOW_B 4u
#define F_NOGAP 8u
#define F_NOEDGE 16u
#define F_NOSHADE 32u
#define F_NOCORE 64u
#define F_NOBOTH 128u
#define F_MVFLIP 256u
#define F_NOCLARITY 512u
#define F_NOFRINGE 0x80000000u

// set 0: the two frames and the generator's own state
layout(set = 0, binding = 0) uniform sampler2D frameA; // linear clamp: bilinear() samples, texelFetch the rest
layout(set = 0, binding = 1) uniform sampler2D frameB;
layout(set = 0, binding = 2) uniform sampler2D depthB;
layout(set = 0, binding = 3) uniform sampler2D mvB;
layout(set = 0, binding = 4) uniform sampler2D depthA;
layout(set = 0, binding = 5) uniform sampler2D mvA;
layout(set = 0, binding = 6, rgba16f) uniform image2D dil;
layout(set = 0, binding = 7, std430) buffer Keys { uint keys[]; };
layout(set = 0, binding = 8, rgba16f) uniform image2D lvl0;
// set 1: one pair of pyramid levels (passes 4 and 5)
layout(set = 1, binding = 0, rgba16f) uniform image2D lvlFine;
layout(set = 1, binding = 1, rgba16f) uniform image2D lvlCoarse;
// set 2: this generated frame
layout(set = 2, binding = 0, rgba8) uniform writeonly image2D outImg;

float saturate(float x) { return clamp(x, 0.0, 1.0); }
vec3 saturate(vec3 x) { return clamp(x, vec3(0.0), vec3(1.0)); }
bool inside(vec2 q, vec2 lim) { return all(greaterThanEqual(q, vec2(0.0))) && all(lessThan(q, lim)); }

float rz_of(float d) { return (pc.flags & F_DEPTH_INVERTED) != 0u ? d : 1.0 - d; }
float meters(float rz)
{
  const float n = min(pc.nearp, pc.farp), f = max(pc.nearp, pc.farp);
  const float far_inf = n / max(rz, 1e-9);
  const float finite = n * f / (n + max(rz, 0.0) * (f - n));
  return rz <= 0.0 ? 1e5 : ((f > 1e6 || f <= n) ? far_inf : finite);
}
float rzB(ivec2 q) { return rz_of(texelFetch(depthB, clamp(q, ivec2(0), ivec2(pc.rsz) - 1), 0).x); }
float rzA(ivec2 q) { return rz_of(texelFetch(depthA, clamp(q, ivec2(0), ivec2(pc.rszA) - 1), 0).x); }
vec2 mB(ivec2 q)
{
  const vec2 m = texelFetch(mvB, clamp(q, ivec2(0), ivec2(pc.rsz) - 1), 0).xy * pc.vscale;
  return (pc.flags & F_MVFLIP) != 0u ? -m : m;
}
vec2 mA(ivec2 q)
{
  const vec2 m = texelFetch(mvA, clamp(q, ivec2(0), ivec2(pc.rszA) - 1), 0).xy * pc.vscaleA;
  return (pc.flags & F_MVFLIP) != 0u ? -m : m;
}

#if PASS == 1 // ---------------- prep: dilate B's motion by nearest depth ----------------
void main()
{
  const ivec2 o = ivec2(gl_GlobalInvocationID.xy);
  if (o.x >= int(pc.rsz.x) || o.y >= int(pc.rsz.y))
    return;
  float bd = -1.0;
  vec2 bm = vec2(0.0);
  for (int dy = -1; dy <= 1; ++dy)
    for (int dx = -1; dx <= 1; ++dx)
    {
      const ivec2 q = o + ivec2(dx, dy);
      const float d = rzB(q);
      if (d > bd)
      {
        bd = d;
        bm = mB(q);
      }
    }
  // An object's edge texels carry a mix of its motion and the background's; they scattered half-way into the gap
  // beside it as a streak in the object's color. Where something clearly farther is within 2 texels, take, of the
  // texels about as near as the nearest, the one whose motion differs most from that farther thing's.
  if (bd > 0.0 && (pc.flags & F_NOEDGE) == 0u)
  {
    const ivec2 DIRS[8] = ivec2[8](ivec2(1, 0), ivec2(1, 1), ivec2(0, 1), ivec2(-1, 1), ivec2(-1, 0), ivec2(-1, -1),
                                   ivec2(0, -1), ivec2(1, -1));
    vec2 ms[17];
    float ds[17];
    float fd = 1e30;
    vec2 fm = vec2(0.0);
    for (int i = 0; i < 17; ++i)
    {
      const ivec2 q = o + (i == 0 ? ivec2(0) : DIRS[(i - 1) & 7] * (1 + ((i - 1) >> 3)));
      ms[i] = mB(q);
      ds[i] = rzB(q);
      if (i > 0 && max(ds[i], 0.0) < fd)
      {
        fd = max(ds[i], 0.0);
        fm = ms[i];
      }
    }
    const float zn = meters(bd), zf = meters(fd);
    if (zf > zn * 1.2 + 0.1)
    {
      float best = -1.0;
      for (int j = 0; j < 17; ++j)
        if (ds[j] > bd * 0.9)
        {
          const float e = length(ms[j] - fm);
          if (e > best)
          {
            best = e;
            bm = ms[j];
          }
        }
    }
  }
  imageStore(dil, o, vec4(bm, max(bd, 0.0), 1.0));
}
#elif PASS == 0 // ---------------- clear: keys and level 0 ----------------
void main()
{
  const ivec2 o = ivec2(gl_GlobalInvocationID.xy);
  if (o.x >= int(pc.rsz.x) || o.y >= int(pc.rsz.y))
    return;
  keys[uint(o.y) * pc.rsz.x + uint(o.x)] = 0u;
  imageStore(lvl0, o, vec4(0.0));
}
#elif PASS == 2 || PASS == 3 // ---------------- scatter: B's texels to their place at time t ----------------
void splat(vec2 pos, uint key, vec4 v)
{
  const ivec2 f = ivec2(floor(pos));
  for (int j = 0; j < 4; ++j)
  {
    const ivec2 q = f + ivec2(j & 1, j >> 1);
    if (q.x < 0 || q.y < 0 || q.x >= int(pc.rsz.x) || q.y >= int(pc.rsz.y))
      continue;
    const uint i = uint(q.y) * pc.rsz.x + uint(q.x);
#if PASS == 2
    atomicMax(keys[i], key);
#else
    if (keys[i] == key)
      imageStore(lvl0, q, v);
#endif
  }
}
void main()
{
  const ivec2 o = ivec2(gl_GlobalInvocationID.xy);
  if (o.x >= int(pc.rsz.x) || o.y >= int(pc.rsz.y))
    return;
  const vec4 v = imageLoad(dil, o);
  if (v.w < 0.5)
    return;
  // The nearest texel wins a place, but depth is B's, and the road just behind a car has come nearer since the time
  // being generated: depths within 20 % tie (log steps), and of those the slower texel wins - what stands still on
  // screen is what was in front.
  uint key = 1u; // the sky (depth 0) still counts
  if (v.z > 0.0)
  {
    const int q = max(int(floor((log2(v.z) + 40.0) * 3.8018)), 0); // 1 / log2(1.2)
    key = ((uint(q) << 8) | uint(255 - min(int(length(v.xy)), 255))) + 1u;
  }
  splat(vec2(o) + (1.0 - pc.t) * v.xy, key, vec4(v.xy, v.z, 1.0));
}
#elif PASS == 4 // ---------------- pyramid down: each cell = its farthest valid child ----------------
void main()
{
  const ivec2 s = imageSize(lvlFine), d = imageSize(lvlCoarse);
  const ivec2 o = ivec2(gl_GlobalInvocationID.xy);
  if (o.x >= d.x || o.y >= d.y)
    return;
  vec4 best = vec4(0.0);
  float bd = 1e30;
  for (int j = 0; j < 4; ++j)
  {
    const ivec2 q = o * 2 + ivec2(j & 1, j >> 1);
    if (q.x >= s.x || q.y >= s.y)
      continue;
    const vec4 v = imageLoad(lvlFine, q);
    if (v.w > 0.5 && v.z < bd)
    {
      bd = v.z;
      best = v;
    }
  }
  imageStore(lvlCoarse, o, best);
}
#elif PASS == 5 // ---------------- pyramid up: a hole takes its parent ----------------
void main()
{
  const ivec2 f = imageSize(lvlFine), p = imageSize(lvlCoarse);
  const ivec2 o = ivec2(gl_GlobalInvocationID.xy);
  if (o.x >= f.x || o.y >= f.y)
    return;
  if (imageLoad(lvlFine, o).w > 0.5)
    return;
  const vec4 par = imageLoad(lvlCoarse, min(o / 2, p - 1));
  if (par.w > 0.5)
    imageStore(lvlFine, o, vec4(par.xyz, 1.0));
}
#elif PASS == 6 // ---------------- resolve: the generated frame at time t ----------------
// Colors are worked on in "8-bit units", 0..255 of a display encoding (as stored for 8-bit pictures, PQ for a linear
// HDR one), so every threshold means what it meant where it was tuned.
vec3 pq_encode(vec3 lin)
{
  const vec3 y = pow(max(lin * (80.0 / 10000.0), 0.0), vec3(0.1593017578));
  return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375));
}
vec3 pq_decode(vec3 e)
{
  const vec3 p = pow(max(e, 0.0), vec3(1.0 / 78.84375));
  return pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), vec3(1.0 / 0.1593017578)) * (10000.0 / 80.0);
}
vec4 enc(vec4 c) { return (pc.flags & F_HDR) != 0u ? vec4(pq_encode(c.rgb) * 255.0, c.a) : c * 255.0; }
vec4 fetchA(ivec2 q) { return enc(texelFetch(frameA, clamp(q, ivec2(0), ivec2(pc.osz) - 1), 0)); }
vec4 fetchB(ivec2 q) { return enc(texelFetch(frameB, clamp(q, ivec2(0), ivec2(pc.osz) - 1), 0)); }
vec4 bilinearA(vec2 q) { return enc(textureLod(frameA, q / vec2(pc.osz), 0.0)); }
vec4 bilinearB(vec2 q) { return enc(textureLod(frameB, q / vec2(pc.osz), 0.0)); }
ivec2 lp5_off(int k) { return k == 0 ? ivec2(0) : ivec2((k & 1) != 0 ? 8 : -8, k > 2 ? 8 : -8); }
vec3 lp5A(vec2 q)
{
  const ivec2 c = ivec2(q);
  vec3 a = vec3(0.0);
  for (int k = 0; k < 5; ++k)
    a += fetchA(c + lp5_off(k)).rgb;
  return a / 5.0;
}
vec3 lp5B(vec2 q)
{
  const ivec2 c = ivec2(q);
  vec3 a = vec3(0.0);
  for (int k = 0; k < 5; ++k)
    a += fetchB(c + lp5_off(k)).rgb;
  return a / 5.0;
}
vec4 out_of(vec3 c, float a)
{
  if ((pc.flags & F_HDR) != 0u)
    return vec4(pq_decode(c / 255.0), a);
  return vec4(saturate(c / 255.0), a / 255.0);
}
ivec2 cross4(int k) { return k == 0 ? ivec2(1, 0) : k == 1 ? ivec2(-1, 0) : k == 2 ? ivec2(0, 1) : ivec2(0, -1); }
// is a texel next to this one clearly nearer than zP? (a background sample taken right beside something nearer
// carries its color: soft edges)
bool near_edge(bool inA_, ivec2 q, float zP)
{
  for (int k = 0; k < 4; ++k)
  {
    const ivec2 n = q + cross4(k);
    if (meters(inA_ ? rzA(n) : rzB(n)) < zP * 0.8 - 0.1)
      return true;
  }
  return false;
}
void main()
{
  const ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (p.x >= int(pc.osz.x) || p.y >= int(pc.osz.y))
    return;
  if ((pc.flags & F_SHOW_B) != 0u)
  {
    imageStore(outImg, p, texelFetch(frameB, p, 0));
    return;
  }
  const float t = pc.t;
  const vec2 sc = vec2(pc.osz) / vec2(pc.rsz);
  const vec2 scA = vec2(pc.osz) / vec2(pc.rszA);
  const ivec2 r = clamp(ivec2(vec2(p) / sc), ivec2(0), ivec2(pc.rsz) - 1);
  vec4 v = imageLoad(lvl0, r);
  // no motion found at any pyramid level (a band wider than the coarsest cell where the scene enters the frame while
  // turning): B's own motion here
  if (v.w < 0.5)
    v = vec4(mB(r), rzB(r), 1.0);
  const bool hole = keys[uint(r.y) * pc.rsz.x + uint(r.x)] == 0u;
  // A gap because B's part has left the frame, not because something covers it (at speed: a line and a box along the
  // bottom and right): B's own motion continued past the frame edge, followed back to the last place inside the frame.
  bool offB = false;
  if (hole && (pc.flags & F_NOCORE) == 0u)
  {
    vec2 M = v.xy;
    const vec2 pr = (vec2(p) + 0.5) / sc, rlim = vec2(pc.rsz);
    for (int it = 0; it < 4 && !offB; ++it)
    {
      const vec2 d = (1.0 - t) * M;
      vec2 q = pr - d;
      const bool out_ = !inside(q, rlim);
      if (out_)
      {
        float s = 1.0;
        if (q.x < 0.5)
          s = min(s, (pr.x - 0.5) / max(d.x, 1e-3));
        if (q.x > rlim.x - 0.5)
          s = min(s, (pr.x - (rlim.x - 0.5)) / min(d.x, -1e-3));
        if (q.y < 0.5)
          s = min(s, (pr.y - 0.5) / max(d.y, 1e-3));
        if (q.y > rlim.y - 0.5)
          s = min(s, (pr.y - (rlim.y - 0.5)) / min(d.y, -1e-3));
        q = pr - max(s, 0.0) * d;
      }
      const ivec2 iq = clamp(ivec2(q), ivec2(0), ivec2(pc.rsz) - 1);
      const vec2 n = mB(iq);
      if (out_ && length(n - M) < 0.25 * length(M) + 2.0)
      {
        offB = true;
        v.xyz = vec3(n, rzB(iq));
      }
      M = n;
    }
  }
  // A gap (nothing of B lands here: it was hidden in B, so it is background). The pyramid's fill often hands it the
  // motion of the object that left, a block-shaped ghost beside the character on camera turns. Candidates: that fill,
  // then A's own motion followed to this place; a candidate is valid when A, where it lands, moves the way it
  // assumes; of the valid ones the farthest wins.
  if (hole && !offB && (pc.flags & F_NOGAP) == 0u)
  {
    vec2 cm = v.xy;
    vec3 best = v.xyz, near_ = v.xyz;
    float best_z = -1.0, near_r = 1e30;
    for (int it = 0; it < 5; ++it)
    {
      const vec2 q = ((vec2(p) + 0.5) / sc + t * cm) * (sc / scA);
      const bool in_ = inside(q, vec2(pc.rszA));
      const ivec2 iq = clamp(ivec2(q), ivec2(0), ivec2(pc.rszA) - 1);
      const vec2 am = mA(iq);
      const float ad = rzA(iq);
      const float rr = length(am - cm);
      if (in_ && rr < near_r)
      {
        near_r = rr;
        near_ = vec3(cm, ad);
      }
      if (in_ && rr < max(2.0, 0.25 * length(cm)) && meters(ad) > best_z)
      {
        best_z = meters(ad);
        best = vec3(cm, ad);
      }
      cm = am;
    }
    v.xyz = best_z >= 0.0 ? best : near_;
  }
  const vec2 m = v.xy * sc;
  const vec2 c = vec2(p) + 0.5;
  const vec2 qA = c + t * m;
  const vec2 qB = c - (1.0 - t) * m;
  const vec4 cA = bilinearA(qA);
  const vec4 cB = bilinearB(qB);
  const vec2 lim = vec2(pc.osz);
  const bool inA = inside(qA, lim);
  const bool inB = inside(qB, lim);
  bool visA = inA;
  float softA = 1.0; // A's share, lowered step by step as A's own motion disagrees (a hard switch showed as outlines)
  vec2 mA_land = vec2(1e4, 1e4); // A's own motion where the A sample lands (unknown: huge)
  const bool visB0 = !hole && inB;
  if (visA)
  {
    // is the point hidden in A by something nearer, or did A show something much farther there?
    const ivec2 ra = clamp(ivec2(qA / scA), ivec2(0), ivec2(pc.rszA) - 1);
    mA_land = mA(ra);
    const float zA = meters(rzA(ra)), zP = meters(v.z);
    // the far limit grows with the motion: a road rushing at the camera is 2-3 m farther in A than in B
    const float far_k = (pc.flags & F_NOCORE) == 0u ? length(m) / 150.0 : 0.0;
    visA = zA > zP * 0.97 - 0.05 && zA < zP * (1.3 + far_k) + 1.0;
    // a car's bumper and the road under it are almost equally far: compare A's own motion there too
    if (visA && visB0)
    {
      const float lim_m = max(4.0, 0.6 * length(v.xy));
      softA = 1.0 - saturate((length(mA_land - v.xy) - lim_m) / (0.5 * lim_m));
    }
  }
  const float dA0 = rzA(ivec2(vec2(p) / scA));
  bool visB = visB0;
  // the character's outline as a hairline in the sky on both sides on camera turns: one sample lands right beside
  // the character in its frame and carries the soft edge; the other frame has a clean sample: use that one alone
  if (visA && visB && (pc.flags & F_NOFRINGE) == 0u)
  {
    const float zE = meters(v.z);
    const bool eA = near_edge(true, ivec2(qA / scA), zE);
    const bool eB = near_edge(false, ivec2(qB / sc), zE);
    if (eA && !eB)
      visA = false;
    else if (eB && !eA)
      visB = false;
  }
  // near the edge of the frame a sample fades out, so the line where one frame stops having the scene does not show
  const float few = (pc.flags & F_NOCORE) == 0u ? 200.0 : 48.0;
  const float fA = saturate(min(min(qA.x, lim.x - qA.x), min(qA.y, lim.y - qA.y)) / few);
  const float fB = saturate(min(min(qB.x, lim.x - qB.x), min(qB.y, lim.y - qB.y)) / few);
  const float shA = visA ? (1.0 - t) * softA * max(fA, 0.02) : 0.0;
  const float shB = visB ? t * max(fB, 0.02) : 0.0;
  // neither usable: if only one of the two samples is inside the frame, take that one
  const float wNone = inA != inB ? (inA ? 1.0 : 0.0) : 1.0 - t;
  const float wA = (shA + shB) > 0.0 ? shA / (shA + shB) : wNone;
  vec4 o = cA * wA + cB * (1.0 - wA);
  const vec4 a0 = fetchA(p), b0 = fetchB(p);
  const vec3 dd = abs(a0.rgb - b0.rgb);
  const float du = max(dd.r, max(dd.g, dd.b));
  // Shading that stays in place on screen while the ground under it moves (the car's shadow, its contact strip): the
  // title's motion is the ground's, so the warp carries lit road into the shadow and the dark strip down the road.
  // Where only one frame gives the sample, or the two disagree, and the same place is about equally bright in both
  // real frames, take that place itself.
  if ((pc.flags & F_NOSHADE) == 0u)
  {
    bool want = false;
    float kdis = 1.0;
    if (visA && visB && wA > 0.05 && wA < 0.95 && (pc.flags & (F_NOCORE | F_NOBOTH)) == 0u)
    {
      const vec3 dw3 = abs(cA.rgb - cB.rgb);
      kdis = saturate((max(dw3.r, max(dw3.g, dw3.b)) - 10.0) / 10.0);
      if (min(fA, fB) < 1.0)
        kdis = max(kdis, saturate((abs(wA - 0.5) * 2.0 - 0.1) / 0.8));
      want = kdis > 0.0;
    }
    else if (wA <= 0.05 && !hole && inA && inB)
      want = length(mA_land) * sc.x < 16.0;
    else if (wA >= 0.95 && hole && inA)
    {
      want = !inB;
      if (inB)
      {
        const vec2 mBq = mB(ivec2(qB / sc));
        want = length(mBq - v.xy) < 0.35 * length(v.xy) + 2.0;
        // B moves faster there than the guess: followed with B's own motion, this place is past the frame edge
        if (!want && (pc.flags & F_NOCORE) == 0u)
        {
          const vec2 u = c - (1.0 - t) * mBq * sc;
          want = !inside(u, lim);
        }
      }
    }
    if (want)
    {
      const vec3 A0 = lp5A(vec2(p)), B0 = lp5B(vec2(p));
      const vec3 d0 = abs(A0 - B0);
      const float kst = kdis * (1.0 - saturate((max(d0.r, max(d0.g, d0.b)) - 6.0) / 6.0));
      if (kst > 0.0 && (pc.flags & F_NOCORE) == 0u)
        o.rgb = mix(o.rgb, a0.rgb * (1.0 - t) + b0.rgb * t, kst);
      else if (kst > 0.0)
      {
        const vec3 Aw = lp5A(qA), Bw = lp5B(qB);
        o.rgb = clamp(o.rgb + kst * ((A0 * (1.0 - t) + B0 * t) - (Aw * wA + Bw * (1.0 - wA))), 0.0, 255.0);
      }
    }
  }
  // B's part is past the frame edge and A, where the sample lands, shows something that stands still on screen (the
  // car): neither frame has this place, so the same place in both
  if (offB && inA && length(mA_land) * sc.x < 24.0 && length(mA_land - v.xy) > 0.6 * length(v.xy))
  {
    o = a0 * (1.0 - t) + b0 * t;
  }
  // a thin near thing (a pole, a wire) passing between its places in A and B: both frames show the far background
  const float z0 = min(meters(dA0), meters(rzB(r)));
  const bool thin = visA && visB && z0 > 15.0 && meters(v.z) < z0 * 0.9;
  // text that is not in the title's interface plane (subtitles): the place and at least three of its four neighbors
  // 2 px away unchanged between A and B
  bool text_here = false;
  if (du < 2.5 && length(m) > 2.0 && !thin)
  {
    int ns = 0;
    for (int k = 0; k < 4; ++k)
    {
      const ivec2 n = p + cross4(k) * 2;
      const vec3 dn = abs(fetchA(n).rgb - fetchB(n).rgb);
      ns += max(dn.r, max(dn.g, dn.b)) < 2.5 ? 1 : 0;
    }
    text_here = ns >= 3;
  }
  if (text_here)
    o = (a0 + b0) * 0.5;
  // overlays the vectors do not describe: both warped samples valid but clearly disagreeing while the same place
  // barely changed -> the same place
  else if (visA && visB && !thin)
  {
    const vec3 dwv = abs(cA.rgb - cB.rgb);
    const float dw = max(dwv.r, max(dwv.g, dwv.b));
    if (du < 0.25 * dw && du < 24.0 && dw > 48.0)
      o = a0 * (1.0 - t) + b0 * t;
  }
  // The clarity rule (mvfg p3): over an effect the generated frame may never be clearer than either real
  // frame. Smoke, a flashbang's whiteout, thermal and nightvision are composited over the picture with their
  // own alpha, and their picture softens what they cover - under them the vectors keep speaking of the scene,
  // and a warped or filled pixel can show detail neither frame lets the eye through. The scene names those
  // places: the alpha of B's pixel at p IS the effect's own mask, the one channel the composited picture
  // still carries, and the rule runs where it asks (>= 128) and nowhere else - an ordinary frame, or a
  // disocclusion the game itself painted opaque, is left exactly as larp tuned it. Where the mask speaks:
  // the two real frames must agree at p (du < 24 - an effect stands still on screen for the moment it
  // lasts) and its own softness budget (the steepest step either frame shows across p's cross) caps the
  // generated pixel's distance from the two real ones: one luma unit of invented distance per unit of the
  // place's softness, damped toward their mix, capped at 0.85 so a flicker fades instead of strobing.
  // F_NOCLARITY switches the rule off for A/B comparing. The lavapipe probe measures what the rule does to
  // fully transparent scenes (its frames carry alpha 0 - it changes nothing there, gate "clarity") and,
  // in the mask probe, what it does to an invented fill asked for through the mask ("clarity-mask", bad
  // with the rule off, clamped with it on).
  if ((pc.flags & F_NOCLARITY) == 0u && b0.a >= 127.5)
  {
    float budget = 0.0;
    for (int k = 0; k < 4; ++k)
    {
      const ivec2 n = p + cross4(k);
      const vec3 dA = abs(fetchA(n).rgb - a0.rgb);
      const vec3 dB = abs(fetchB(n).rgb - b0.rgb);
      budget = max(budget, max(max(dA.r, max(dA.g, dA.b)), max(dB.r, max(dB.g, dB.b))));
    }
    if (du < 24.0 && budget < 18.0)
    {
      const vec3 mix2 = a0.rgb * (1.0 - t) + b0.rgb * t;
      const float dv = max(abs(o.r - mix2.r), max(abs(o.g - mix2.g), abs(o.b - mix2.b)));
      const float need = saturate((dv - 2.0) / 18.0);
      o.rgb = mix(o.rgb, mix2, min(0.85, need * saturate(1.0 - budget / 18.0) * (budget + 1.0)));
    }
  }
  imageStore(outImg, p, out_of(o.rgb, b0.a));
}
#else
#error "PASS must be 0..6"
#endif
