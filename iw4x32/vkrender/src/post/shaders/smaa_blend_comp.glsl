#version 450
// IW4x-32: SMAA pass 3 of 3 - the blend, in linear light. Own code (see smaa_edge_comp.glsl).
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uScene;
layout(binding = 1) uniform sampler2D uWeights;
layout(binding = 3, rgba8) uniform writeonly image2D uOut;
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;

vec3 toLinear(vec3 c) { return mix(c / 12.92, pow((c + 0.055) / 1.055, vec3(2.4)), greaterThan(c, vec3(0.04045))); }
vec3 toSrgb(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, greaterThan(c, vec3(0.0031308))); }
vec4 at(ivec2 p) { return texelFetch(uScene, clamp(p, ivec2(0), pc.size.xy - 1), 0); }
vec4 weight(ivec2 p) { return any(greaterThanEqual(p, pc.size.xy)) ? vec4(0.0) : texelFetch(uWeights, p, 0); }

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;
  vec4 self = at(p), own = weight(p);
  float right = weight(p + ivec2(1, 0)).a, below = weight(p + ivec2(0, 1)).g, left = own.b, above = own.r;
  if (right + below + left + above > 0.0)
  {
    bool h = max(right, left) > max(below, above);
    vec2 w = h ? vec2(right, left) : vec2(below, above);
    ivec2 step = h ? ivec2(1, 0) : ivec2(0, 1);
    vec3 c = toLinear(self.rgb);
    vec3 one = mix(c, toLinear(at(p + step).rgb), w.x), two = mix(c, toLinear(at(p - step).rgb), w.y);
    self.rgb = toSrgb((one * w.x + two * w.y) / (w.x + w.y));
  }
  imageStore(uOut, p, self);
}
