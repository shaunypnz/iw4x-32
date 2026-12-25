#version 450
// IW4x-32: the finished picture for an HDR screen. The game draws SDR, so this places it: paper white for
// everything, and the bright parts of the 3D scene (sky, lamps, muzzle flash) carried on up to the screen's
// peak. What the HUD drew is never lifted: it is where the finished picture differs from the scene without it.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uPicture; // at window size (or stretched to it)
layout(binding = 1) uniform sampler2D uFrame;   // the drawn frame, HUD included
layout(binding = 2) uniform sampler2D uScene;   // the same frame before the HUD
layout(binding = 3, rgba16f) uniform writeonly image2D uOut;
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;
// size.zw = {1: HDR10 (PQ), 0: scRGB; 1: uScene holds this frame}; a.xy = paper white, peak (nits)

vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045))); }

vec3 pq(vec3 nits)
{
  vec3 y = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));
  return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375));
}

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;
  vec2 uv = (vec2(p) + 0.5) / vec2(pc.size.xy);
  vec3 c = toLinear(clamp(textureLod(uPicture, uv, 0.0).rgb, 0.0, 1.0));
  float gain = 1.0;
  if (pc.size.w != 0)
  {
    vec3 d = abs(textureLod(uFrame, uv, 0.0).rgb - textureLod(uScene, uv, 0.0).rgb);
    float world = 1.0 - smoothstep(1.5 / 255.0, 6.0 / 255.0, max(d.r, max(d.g, d.b)));
    float k = smoothstep(0.4, 1.0, max(c.r, max(c.g, c.b)));
    gain = 1.0 + world * k * k * max(pc.a.y / pc.a.x - 1.0, 0.0);
  }
  vec3 nits = min(c * gain * pc.a.x, vec3(pc.a.y));
  if (pc.size.z != 0)
  {
    nits = mat3(0.627404, 0.069097, 0.016391, 0.329283, 0.919540, 0.088013, 0.043313, 0.011362, 0.895595) * nits;
    // an 8-bit picture stretched over a longer scale bands: half a 10-bit step of noise
    float n = fract(52.9829189 * fract(dot(vec2(p), vec2(0.06711056, 0.00583715)))) - 0.5;
    imageStore(uOut, p, vec4(clamp(pq(nits) + n / 1023.0, 0.0, 1.0), 1.0));
  }
  else
    imageStore(uOut, p, vec4(nits / 80.0, 1.0));
}
