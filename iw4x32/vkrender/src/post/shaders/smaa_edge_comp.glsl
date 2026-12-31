#version 450
// IW4x-32: SMAA pass 1 of 3 - luma edges. Own code, written from the published method (Jimenez et al. 2012,
// "SMAA: Enhanced Subpixel Morphological Antialiasing"); no table or text of the reference release is used.
// Out: r = an edge on this pixel's left side, g = an edge on its top side.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uScene;
layout(binding = 3, rgba8) uniform writeonly image2D uOut;
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;

const float THRESHOLD = 0.1;
const float LOCAL_CONTRAST = 2.0; // an edge half as strong as its neighbour is that neighbour's gradient

float luma(ivec2 p)
{
  return dot(texelFetch(uScene, clamp(p, ivec2(0), pc.size.xy - 1), 0).rgb, vec3(0.2126, 0.7152, 0.0722));
}

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;
  float l = luma(p), left = luma(p + ivec2(-1, 0)), top = luma(p + ivec2(0, -1));
  vec2 d = abs(l - vec2(left, top));
  vec2 e = step(vec2(THRESHOLD), d);
  if (e.x + e.y > 0.0)
  {
    vec2 far = abs(l - vec2(luma(p + ivec2(1, 0)), luma(p + ivec2(0, 1))));
    vec2 beyond = abs(vec2(left, top) - vec2(luma(p + ivec2(-2, 0)), luma(p + ivec2(0, -2))));
    vec2 m = max(max(d, far), beyond);
    e *= step(max(m.x, m.y), LOCAL_CONTRAST * d);
  }
  imageStore(uOut, p, vec4(e, 0.0, 0.0));
}
