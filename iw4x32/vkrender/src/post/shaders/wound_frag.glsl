#version 450
// IW4x-32: a bullet wound on the surface that was hit. The depth of the finished picture says where each pixel's
// surface is; the CPU has turned that into the wound's own space (1 = its radius, z = out of the body), so the
// wound bends with the body and stops where the body stops.
//
// It only multiplies what is there: result = scene * (rgb + a). So it has the scene's light, shadow and fog.
layout(binding = 0) uniform sampler2D uDepth;
layout(push_constant) uniform Push
{
  vec4 dx, dy, d1, d0; // position = (dx * x + dy * y + d1) * w + d0;  w of each: A, B, seed, soak 0..1
  vec4 view;           // the viewport: x, y, 2 / width, 2 / height
  vec4 range;          // depth at the near and the far end; how deep it reaches; strength
  vec4 look;           // which way is down on the surface (xy), kind (0 small, 1 large, 2 head), unused
  vec4 rect;
} pc;
layout(location = 0) out vec4 oColor;

float hash(vec2 p)
{
  vec3 q = fract(vec3(p.xyx) * 0.1031);
  q += dot(q, q.yzx + 33.33);
  return fract((q.x + q.y) * q.z);
}

float noise(vec2 p)
{
  vec2 i = floor(p), f = fract(p);
  f = f * f * (3.0 - 2.0 * f);
  return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}

float cloud(vec2 p)
{
  return noise(p) * 0.5 + noise(p * 2.03 + 17.1) * 0.27 + noise(p * 4.1 + 5.3) * 0.15 + noise(p * 8.3 + 9.7) * 0.08;
}

vec3 place(vec2 px, out bool good)
{
  float d = texelFetch(uDepth, ivec2(px), 0).r;
  good = d > pc.range.x + 1e-6 && d < pc.range.y - 1e-7; // in front: the weapon in hand; behind: the sky
  float z = (d - pc.range.x) / (pc.range.y - pc.range.x);
  float w = pc.dy.w / (z - pc.dx.w);
  vec2 n = (px - pc.view.xy) * pc.view.zw - 1.0;
  return (pc.dx.xyz * n.x - pc.dy.xyz * n.y + pc.d1.xyz) * w + pc.d0.xyz;
}

void main()
{
  bool ok, okx, oky;
  vec2 px = gl_FragCoord.xy;
  vec3 l = place(px, ok);
  // the hit is on a box around the bone, so the skin is at it or a little under it; what is well in front is an arm,
  // what is well below is the ground he lies on
  float deep = max(l.z * 1.4, -l.z * 1.5) / pc.range.z;
  if (!ok || deep > 1.0 || dot(l.xy, l.xy) > 1.0)
    discard;

  float seed = pc.d1.w, soak = pc.d0.w, kind = pc.look.z;
  vec2 s = vec2(fract(seed * 0.731) * 61.0, fract(seed * 0.417) * 47.0);
  vec2 down = pc.look.xy;
  vec2 p = l.xy;

  // blood runs down: the stain is longer below the hole than above it
  float run = dot(p, down);
  vec2 q = p - down * max(run, 0.0) * 0.45;
  float ang = cloud(p * 2.2 + s) - 0.5, fine = cloud(p * 9.0 + s.yx) - 0.5;

  float hole = kind > 0.5 ? 0.115 : 0.085;
  float r = length(p) * (1.0 + 0.55 * (cloud(p * 13.0 + s) - 0.5));
  float rs = length(q) + ang * 0.42 + fine * 0.13;
  float reach = mix(0.24, 0.66, soak) * (kind > 0.5 ? 1.0 : 0.85);

  // the weave drinks it unevenly: full near the hole, a thin ragged edge
  float wet = 1.0 - smoothstep(reach * 0.55, reach, rs);
  float damp = 1.0 - smoothstep(reach * 0.8, reach * 1.25, rs + fine * 0.25);
  // small drops thrown around it
  vec2 cell = floor(p * 7.0), at = fract(p * 7.0) - 0.5;
  float h = hash(cell + s);
  vec2 off = vec2(hash(cell + s + 3.7), hash(cell + s + 8.1)) - 0.5;
  float drop = h > 0.80 ? 1.0 - smoothstep(0.06, 0.06 + 0.16 * (h - 0.8) * 5.0, length(at - off * 0.6)) : 0.0;
  drop *= 1.0 - smoothstep(0.55, 0.95, length(p));

  // most of the reach is bare: no more work for a pixel nothing has stained
  if (max(max(wet, damp), max(drop, 2.3 * hole - r)) <= 0.0)
    discard;

  // the surface's own direction, from the neighbour on the side that belongs to the same surface
  vec3 xa = place(px + vec2(1, 0), okx) - l, xb = l - place(px - vec2(1, 0), okx);
  vec3 ya = place(px + vec2(0, 1), oky) - l, yb = l - place(px - vec2(0, 1), oky);
  vec3 n = normalize(cross(dot(xa, xa) < dot(xb, xb) ? xa : xb, dot(ya, ya) < dot(yb, yb) ? ya : yb) + vec3(0, 0, 1e-9));
  float face = smoothstep(0.08, 0.40, abs(n.z)) * (1.0 - smoothstep(0.7, 1.0, deep));

  float torn = 1.0 - smoothstep(hole * 1.35, hole * 2.3, r); // ripped, clotted edge
  float open = 1.0 - smoothstep(hole * 0.62, hole * 1.02, r); // the hole itself

  float thick = clamp(wet * (0.75 + 0.5 * cloud(p * 5.0 + s * 1.7)), 0.0, 1.0);
  vec3 gain = vec3(1.0);
  gain = mix(gain, vec3(0.92, 0.50, 0.47), damp * 0.75);
  gain = mix(gain, mix(vec3(0.72, 0.15, 0.13), vec3(0.42, 0.045, 0.04), thick), max(wet, drop * 0.85));
  if (torn > 0.0)
    gain = mix(gain, vec3(0.38, 0.042, 0.038) * (0.7 + 0.9 * cloud(p * 24.0 + s)), torn);
  gain = mix(gain, vec3(0.10, 0.018, 0.016), open);
  // fresh blood shines where the cloth is soaked
  float shine = thick > 0.0 ? pow(cloud(p * 11.0 + s * 2.3), 5.0) * thick * (1.0 - open) * 1.6 : 0.0;
  gain += vec3(0.75, 0.62, 0.60) * shine * soak;

  float edge = 1.0 - smoothstep(0.82, 1.0, length(l.xy));
  gain = mix(vec3(1.0), gain, face * edge * pc.range.w);
  float a = min(min(gain.r, gain.g), min(gain.b, 1.0));
  oColor = vec4(clamp(gain - a, 0.0, 1.0), a);
}
