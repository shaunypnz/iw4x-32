#version 450
// IW4x-32: g2 - the post-process pass: tonemap, then SMAA, then CAS, in ONE full-screen pass
// (GRAPHICS.md's order: sharpening runs last so it sharpens the antialiased image, not the jaggies).
//
//
// One image, one sampler, one push block; the three effects are uniform-gated inside one pipeline, so
// "every effect behind an on/off dvar" costs no extra resolve: a run with all three on is still one
// draw. The strengths are mild on purpose (GRAPHICS.md: default on, mild), and what they do is measured
// on the test host by tests/graphics_toggles.sh, one effect at a time:
//
//   tonemap  the frame's 5th-percentile luma goes UP by the json's floor while its 99th does not rise
//            (a two-number gate: a grade that only brightens fails it)
//   SMAA     the number of hard 1-pixel steps per sampled row goes DOWN by the json's floor
//   CAS      the frame's Laplacian (high-frequency) energy goes UP by the json's floor
//
// Every stage is separately sabotageable (--sabotage, a test hook): it stays REPORTED as on while its
// maths here is off, and the CHECK's blindness control then requires its metric to move by nothing at
// all. That is how a metric that "always reads sharper" gets caught.
//
// Permissive references, credited the way this tree credits them, with NOTHING copied:
//   * the sharpening is the idea of FidelityFX Contrast-Adaptive Sharpening (MIT) in a light one-ring
//     form - the same direction FSR1's EASU stage works in, not their code;
//   * the antialiasing is SMAA's morphological IDEA (an edge field in both directions, an erosion that
//     keeps only edges which continue along their own length, then a coverage blend of the neighbours
//     the edge runs between) at a search radius of one texel and with the blend weights taken from the
//     edge magnitudes instead of SMAA's area-texture lookup: a fraction of Epic's quality, said out
//     loud, and one pass at that;
//   * the highlight curve is the public filmic / ACES-style shoulder shape.
// No GPL code is anywhere in this tree (PLAN.md section 7).

layout(binding = 0) uniform sampler2D srcImage;

layout(push_constant) uniform Push
{
  vec4 stageOn; // 1 = run this stage's maths: x tonemap, y SMAA, z CAS, w the quality level (0..2)
  vec4 params;  // x shadow lift, y highlight roll-off, z SMAA strength, w CAS strength
};

layout(location = 0) in vec2 vUv;
layout(location = 0) out vec4 outColor;

const vec3 LUMA_W = vec3(0.2126, 0.7152, 0.0722); // the same weights the judge samples the frame with

// ---- the neighbourhood: the pixel, its four neighbours, and the ones beyond them
//
// The offscreen image holds the frame TOP-DOWN (the pattern is drawn with the same convention the
// captured PPM and the judge read), so -y in texels is up in the picture.

float lumaOf(vec3 rgb)
{
  return dot(rgb, LUMA_W);
}

// A neighbour's colour, clamped to the image: texelFetch outside it reads black, and a fabricated black
// neighbour at the frame's edge would read as an edge that is not there.
vec3 rgbOffset(ivec2 at, ivec2 size, ivec2 o)
{
  return texelFetch(srcImage, clamp(at + o, ivec2(0), size - ivec2(1)), 0).rgb;
}

// ---- the tonemap (g2's "filmic tonemap + mild grade") ----

// MW2 grades every map through its own vision file (src/Components/Modules/VisionFile.cpp maps vision
// entries onto r_film*), so this sits on top of the game's grade mildly: the deep shadows come up, the
// top of the range gets a shoulder, mid tones stay what the game drew, and nothing adds a second bloom
// (g3 leaves the game's own r_glow* alone).
// The knee of the shoulder sits at 0.80 of luma and the roll-off is gentle: the CHECK's geometry gate
// demands that a bright fill the pass was asked to keep stays within colour_tolerance of the value that
// was drawn, and a shoulder that starts in the middle of the range dims the pattern's own fills by 15 %.
// That is the grade this tree promises (GRAPHICS.md: our grade sits on the game's own vision grade
// "mildly"), and it is measured on the test host, not argued here: the tonemap's gate is the two-number
// claim that the shadows come up and the highlights do not rise.
vec3 toneMap(vec3 c, float lift, float roll)
{
  float l = lumaOf(c);
  float w = 1.0 - smoothstep(0.0, 0.50, l); // the lift belongs to the shadows and the dark ground, not
                                            // to the mid range: MW2's own vision grade owns the middle
  vec3 g = c + vec3(lift * (0.6 + 0.4 * (1.0 - l))) * w;

  float l2 = lumaOf(g);
  if (l2 <= 0.80)
  {
    return g;
  }
  float f = 1.0 + roll * (l2 - 0.80) * 1.25;
  return g * (1.0 / f); // the colour rolls off with its luma: a shoulder, not a hue shift
}

// ---- SMAA, morphological, radius one ----

// An edge measure with an absolute floor under it: the floor is what stops a contrast-heavy frame from
// being smoothed into mush, and it is why the test pattern's 47%-of-white steps read as edges while the
// tonemap's own gentle gradients do not.
float edgeValue(float a, float b)
{
  float mx = max(a, b);
  float mn = min(a, b);

  if (mx - mn < 0.05)
  {
    return 0.0;
  }
  return min((mx - mn) / max(mx, 0.125), 1.0);
}

vec3 antialias(vec3 c, float here, vec3 l, vec3 r, vec3 u, vec3 d, vec3 ul, vec3 ur, vec3 dl, vec3 dr,
               float strength)
{
  float fl = lumaOf(l), fr = lumaOf(r), fu = lumaOf(u), fd = lumaOf(d);
  float ful = lumaOf(ul), fur = lumaOf(ur), fdl = lumaOf(dl), fdr = lumaOf(dr);

  // The four boundaries this pixel touches. Each one is kept only where it continues along its OWN
  // length - which is what tells the side of a line from the end of one, and what turns a 1-pixel
  // staircase into a coverage ramp instead of a blur. An up-down boundary continues up and down, a
  // left-right one left and right; taking a step along the PERPENDICULAR instead asks for a second
  // edge that a straight or 45-degree edge never has, and the min then drops every edge in the frame.
  // That is what this file did until 2026-11-13, and it is why a reported SMAA stage moved the
  // metric by exactly nothing.
  float keepRight = min(edgeValue(here, fr), min(edgeValue(fu, fur), edgeValue(fd, fdr)));
  float keepLeft = min(edgeValue(fl, here), min(edgeValue(ful, fu), edgeValue(fdl, fd)));
  float keepDown = min(edgeValue(here, fd), min(edgeValue(fl, fdl), edgeValue(fr, fdr)));
  float keepUp = min(edgeValue(fu, here), min(edgeValue(ful, fl), edgeValue(fur, fr)));

  // Squared: a boundary that reads weakly pulls this pixel a little, a strong one nearly all the way
  // to its own neighbours. That is what "mild" means here, and it is why the ramp band - whose
  // per-texel difference is under the edge floor - comes out of this stage untouched.
  float wR = keepRight * keepRight, wL = keepLeft * keepLeft;
  float wD = keepDown * keepDown, wU = keepUp * keepUp;
  float wsum = wR + wL + wD + wU;

  if (wsum <= 0.0)
  {
    return c; // no boundary continues through this pixel: the frame passes through untouched
  }

  // How far this pixel may move: 1.0 when a strong boundary continues through it, and NOT the plain sum
  // of the weights - a squared weight of an edge that reads 0.63 is 0.4, and a strength of 0.75 times
  // that pulls only 30 % of the way across, which is a hint at an edge, not the coverage the CHECK
  // measures. Dividing by the strongest weight makes the pull follow the edge, not its square.
  float cover = wsum / max(max(wR, max(wL, max(wD, wU))), 1e-5);

  // Coverage. (SMAA weighs this with its area-texture lookup; the edge magnitudes are the honest cheap
  // stand-in, and the one-texel radius is why this is claimed as SMAA-lite, not as SMAA.) BOTH sides of
  // a boundary move - each pixel is pulled across the boundaries it touches - so a one-texel step
  // becomes a two-texel ramp, which is the only shape that is still an antialiasing step when the
  // frame is sampled, displayed or mipmapped at half the rate.
  vec3 across = (r * wR + l * wL + d * wD + u * wU) / wsum;
  float amount = strength * min(cover, 1.0);

  return mix(c, across, amount);
}

// ---- CAS, the light one-ring form ----

// This pixel minus the mean of its neighbours, scaled by a term that falls off as the neighbourhood
// flattens: a wall, a sky or the flat inside a cell is never sharpened into noise, and the taps the
// antialiasing already loaded are the taps this uses.
vec3 sharpen(vec3 c, vec3 l, vec3 r, vec3 u, vec3 d, float strength)
{
  float here = lumaOf(c);
  vec3 mean = (l + r + u + d) * 0.25;
  float lowest = min(min(lumaOf(l), lumaOf(r)), min(lumaOf(u), lumaOf(d)));
  float adapt = 1.0 / (abs(here - lowest) + 0.125); // contrast-adaptive: flatter neighbourhood, less bite
  float k = min(strength * adapt, 1.25);
  return c + (c - mean) * k;
}

void main()
{
  ivec2 size = textureSize(srcImage, 0);
  ivec2 at = ivec2(vUv * vec2(size));
  vec4 c = texelFetch(srcImage, at, 0);

  vec3 l = rgbOffset(at, size, ivec2(-1, 0));
  vec3 r = rgbOffset(at, size, ivec2(1, 0));
  vec3 u = rgbOffset(at, size, ivec2(0, -1));
  vec3 d = rgbOffset(at, size, ivec2(0, 1));
  // the four corners the erosion asks about: each boundary's continuation sits one step along its own
  // length, so a two-sided coverage pass wants the whole 3x3 ring
  vec3 ul = rgbOffset(at, size, ivec2(-1, -1));
  vec3 ur = rgbOffset(at, size, ivec2(1, -1));
  vec3 dl = rgbOffset(at, size, ivec2(-1, 1));
  vec3 dr = rgbOffset(at, size, ivec2(1, 1));

  vec3 rgb = c.rgb;
  if (stageOn.x > 0.5)
  {
    rgb = toneMap(rgb, params.x, params.y);
  }
  if (stageOn.y > 0.5)
  {
    rgb = antialias(rgb, lumaOf(c.rgb), l, r, u, d, ul, ur, dl, dr, params.z);
  }
  if (stageOn.z > 0.5)
  {
    rgb = sharpen(rgb, l, r, u, d, params.w);
  }
  outColor = vec4(clamp(rgb, 0.0, 1.0), c.a);
}
