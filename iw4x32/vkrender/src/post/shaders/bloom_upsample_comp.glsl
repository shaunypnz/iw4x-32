#version 450
// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain's upsample step - the level below's
// accumulated light, spread one level up by the 9-tap tent (the published shape: the 3x3 around
// the texel, weighted 1/2/4 across and down - the kernel that sums to 16 and spreads a texel into
// a smooth halo), and added to THIS level's own light.
//
// Feedback-free by construction: the three images are the level below's accumulation (read,
// binding 0), this level's light (read, binding 1) and this level's accumulation (written,
// binding 3) - never one image read and written in the same dispatch, which is undefined in
// Vulkan. The weight the module's normalised chain gives the level below (bloom_vk.h) is applied
// here, so the chain cannot brighten the frame just by existing.
//
// Bindings are the module's shared set: 0..2 sampled, 3 storage. Binding 2 is the set's spare.
//
// Own code from the published method; no table or text of any reference is used.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uBelow; // the level below's accumulation, being spread up
layout(binding = 1) uniform sampler2D uLight; // this level's own light (the down chain's mip)
layout(binding = 2) uniform sampler2D uUnused; // the shared set's spare sampled slot
layout(binding = 3, rgba16f) uniform writeonly image2D uOut; // this level's accumulation, written
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;
// size = the DST extent (this level); a.x = the level below's weight in the chain

vec3 tap(vec2 uv)
{
  return texture(uBelow, uv).rgb;
}

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;

  vec2 uv = (vec2(p) + 0.5) / vec2(pc.size.xy);
  // The tent's taps sit one SRC texel apart. The SRC is half the DST, so one SRC texel in UV is
  // 2 / dstSize - which is what o is here.
  vec2 o = 2.0 / vec2(pc.size.xy);

  // The tent: centre 4, the four between 2, the four beyond 1 - sums to 16.
  vec3 c = tap(uv) * 4.0;
  c += (tap(uv + vec2(o.x, 0.0)) + tap(uv + vec2(-o.x, 0.0)) +
        tap(uv + vec2(0.0, o.y)) + tap(uv + vec2(0.0, -o.y))) * 2.0;
  c += tap(uv + o) + tap(uv + vec2(o.x, -o.y)) + tap(uv + vec2(-o.x, o.y)) +
       tap(uv - o);
  c /= 16.0;

  imageStore(uOut, p, vec4(c * pc.a.x + texture(uLight, uv).rgb, 1.0));
}
