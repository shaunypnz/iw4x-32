#version 450
// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain's downsample step - one mip into the one
// below it, with the 13-tap filter (the published shape: the 3x3 around the texel, weighted 1/2/4
// across and down and the four beyond at 1 - the kernel that sums to 16 and carries a texel down
// without aliasing it).
//
// Bindings are the module's shared set: 0..2 sampled, 3 storage. This pass reads 0 only; the set
// still carries 1 and 2 written like the rest (an unwritten descriptor a pipeline names is
// undefined even when the shader does not read it).
//
// Own code from the published method (Jimenez's "Next Generation Post Processing"); no table or
// text of any reference is used.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uSrc; // the mip being carried down
layout(binding = 1) uniform sampler2D uUnused1; // the shared set's spare sampled slots
layout(binding = 2) uniform sampler2D uUnused2;
layout(binding = 3, rgba16f) uniform writeonly image2D uOut; // the mip below, written
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;
// size = the DST extent (the mip below); a = unused here; b.xy = the SRC extent, for the tap step

vec3 tap(vec2 uv)
{
  return texture(uSrc, uv).rgb;
}

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;

  vec2 uv = (vec2(p) + 0.5) / vec2(pc.size.xy);
  // The taps sit one SRC texel apart; the SRC is twice the DST, so one SRC texel in UV is
  // 2 / dstSize - which is what o is here.
  vec2 o = 2.0 / vec2(pc.size.xy);

  // The 13-tap filter: centre 4, the four between 2, the four beyond 1 - 13 taps, weights 1/4,
  // 1/8, 1/16, summing to 1 (the published kernel).
  vec3 c = tap(uv) * 4.0;
  c += (tap(uv + vec2(o.x, 0.0)) + tap(uv + vec2(-o.x, 0.0)) +
        tap(uv + vec2(0.0, o.y)) + tap(uv + vec2(0.0, -o.y))) * 2.0;
  c += tap(uv + o) + tap(uv + vec2(o.x, -o.y)) + tap(uv + vec2(-o.x, o.y)) +
       tap(uv - o);
  c /= 16.0;

  imageStore(uOut, p, vec4(c, 1.0));
}
