#version 450
// IW4x-32: SMAA pass 2 of 3 - how much each pixel takes from the other side of its edges. Own code (see
// smaa_edge_comp.glsl). The areas are integrated here instead of read from the reference's precomputed table.
// Out: r = this pixel from the one above, g = the one above from this one; b, a = the same for the left side.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uEdges;
layout(binding = 3, rgba8) uniform writeonly image2D uOut;
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;

const int SEARCH = 32;
const float ROUNDING = 0.25; // how much of the smoothing a real corner keeps

// The search runs along +-x for a top edge. For a left edge everything is transposed.
vec2 edges(ivec2 p, bool flip)
{
  if (flip)
    p = p.yx;
  if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, pc.size.xy)))
    return vec2(0.0);
  vec2 e = texelFetch(uEdges, p, 0).rg;
  return flip ? e.yx : e; // x = crossing the search, y = along it
}

// The area between the edge (y = 0) and the line y0 -> y1 over x0 -> x1, inside the pixel [x, x + 1]:
// x = on this pixel's side (y < 0), y = on the other side.
vec2 area(float x0, float y0, float x1, float y1, float x)
{
  float a = max(x, x0), b = min(x + 1.0, x1);
  if (b <= a)
    return vec2(0.0);
  float k = (y1 - y0) / (x1 - x0), ya = y0 + k * (a - x0), yb = y0 + k * (b - x0);
  if (ya * yb >= 0.0)
  {
    float s = 0.5 * (ya + yb) * (b - a);
    return vec2(max(-s, 0.0), max(s, 0.0));
  }
  float c = (b - a) * ya / (ya - yb); // where it crosses
  float s0 = 0.5 * ya * c, s1 = 0.5 * yb * (b - a - c);
  return vec2(max(-s0, 0.0) + max(-s1, 0.0), max(s0, 0.0) + max(s1, 0.0));
}

vec2 weights(ivec2 p, bool flip)
{
  int l = 0, r = 0;
  vec2 lc = vec2(0.0), rc = vec2(0.0); // the crossing edges at each end: x = on this side, y = on the other side

  for (;; l++)
  {
    ivec2 q = p - ivec2(l, 0);
    lc = vec2(edges(q, flip).x, edges(q - ivec2(0, 1), flip).x);
    if (lc.x + lc.y > 0.0 || l >= SEARCH || edges(q - ivec2(1, 0), flip).y == 0.0)
      break;
  }
  for (;; r++)
  {
    ivec2 q = p + ivec2(r + 1, 0);
    rc = vec2(edges(q, flip).x, edges(q - ivec2(0, 1), flip).x);
    if (rc.x + rc.y > 0.0 || r >= SEARCH || edges(q, flip).y == 0.0)
      break;
  }

  float n = float(l + r + 1), x = float(l), h = 0.5 * n;
  // which way the line leaves the edge at each end: -0.5 this side, +0.5 the other side, 0 no crossing or both
  float ly = 0.5 * (lc.y - lc.x), ry = 0.5 * (rc.y - rc.x);
  bool lb = lc.x + lc.y > 1.5, rb = rc.x + rc.y > 1.5;
  vec2 w;
  if (lb && ry != 0.0)
    ly = -ry; // both at one end: the line runs from the side the other end does not take
  else if (rb && ly != 0.0)
    ry = -ly;
  if (ly == 0.0 && ry == 0.0)
    return vec2(0.0);
  if (ly * ry < 0.0)
    w = area(0.0, ly, n, ry, x); // Z: one line, end to end
  else
  {
    w = area(0.0, ly, h, 0.0, x) + area(h, 0.0, n, ry, x);
    if (ly * ry > 0.0) // U: a short one is a dot or a letter's stroke, smoothed more
      w = mix(sqrt(w * 2.0) * 0.5, w, clamp(n / 32.0, 0.0, 1.0));
  }

  // A real corner continues past the line's end: keep it sharp
  vec2 nearer = vec2(l <= r ? 1.0 : 0.0, r <= l ? 1.0 : 0.0);
  nearer *= (1.0 - ROUNDING) / (nearer.x + nearer.y);
  ivec2 a = p - ivec2(l, 0), b = p + ivec2(r + 1, 0);
  vec2 keep = vec2(1.0);
  keep.x -= nearer.x * edges(a + ivec2(0, 1), flip).x + nearer.y * edges(b + ivec2(0, 1), flip).x;
  keep.y -= nearer.x * edges(a - ivec2(0, 2), flip).x + nearer.y * edges(b - ivec2(0, 2), flip).x;
  return w * clamp(keep, 0.0, 1.0);
}

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;
  vec2 e = texelFetch(uEdges, p, 0).rg;
  vec4 w = vec4(0.0);
  if (e.g > 0.0)
    w.rg = weights(p, false);
  if (e.r > 0.0)
    w.ba = weights(p.yx, true);
  imageStore(uOut, p, w);
}
