#version 450
// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain's threshold pass - the game's frame in,
// the first mip out. Bright-pass with a soft knee on luma (the published shape: a pixel below
// threshold - knee/2 contributes nothing, one above threshold + knee/2 contributes all, and the
// curve between is the smoothstep that keeps a lamp's edge from switching on in one texel), then a
// 4-tap box down to half size so the chain starts from averaged texels, not aliased ones.
//
// The frame arrives display-referred (the game draws SDR), so the threshold is in the frame's own
// 0..1 units: what makes the chain "physically plausible" is the knee and the normalised mip
// weights the upsample carries (bloom_vk.h), not a reinterpretation of the frame as radiometry.
//
// Bindings are the module's shared set: 0..2 sampled, 3 storage. This pass reads 0 only; the set
// still carries 1 and 2 written like the rest (an unwritten descriptor a pipeline names is
// undefined even when the shader does not read it).
//
// Own code from the published method (Unreal's prefilter, Jimenez's "Next Generation Post
// Processing in Call of Duty: Advanced Warfare"); no table or text of any reference is used.
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D uSrc; // the drawn frame, full size
layout(binding = 1) uniform sampler2D uUnused1; // the shared set's spare sampled slots
layout(binding = 2) uniform sampler2D uUnused2;
layout(binding = 3, rgba16f) uniform writeonly image2D uOut; // half size, where the chain starts
layout(push_constant) uniform Push { ivec4 size; vec4 a; vec4 b; } pc;
// size = the mip's own extent; a.x = threshold, a.y = knee width (0..1 units), a.z = the frame's
// max luma the threshold is relative to (1.0 for an SDR frame: the threshold IS the frame's units)

const vec3 LUMA_W = vec3(0.2126, 0.7152, 0.0722); // the same weights the rest of the tree samples with

float luma(vec3 c)
{
  return dot(c, LUMA_W);
}

void main()
{
  ivec2 p = ivec2(gl_GlobalInvocationID.xy);
  if (any(greaterThanEqual(p, pc.size.xy)))
    return;

  // The four source texels this mip texel averages: its centre lands on a source texel boundary
  // (the mip is exactly half), so the four around it are the box.
  vec2 uv = (vec2(p) + 0.5) * 0.5 / vec2(pc.size.xy); // mip texel centre in source UV
  vec2 t = 1.0 / (vec2(pc.size.xy) * 2.0);           // one source texel, in source UV
  vec3 c = texture(uSrc, uv + vec2(-t.x, -t.y)).rgb;
  c += texture(uSrc, uv + vec2(t.x, -t.y)).rgb;
  c += texture(uSrc, uv + vec2(-t.x, t.y)).rgb;
  c += texture(uSrc, uv + vec2(t.x, t.y)).rgb;
  c *= 0.25;

  // Soft knee: the contribution rises from 0 at threshold-knee to 1 at threshold+knee, and a
  // pixel below the knee pays nothing at all.
  float l = luma(c);
  float knee = max(pc.a.y, 1e-4) * pc.a.z;
  float start = max(pc.a.x * pc.a.z - knee, 0.0);
  float v = l - start;
  float soft = clamp(v + knee, 0.0, 2.0 * knee);
  soft = soft * soft / (4.0 * knee);
  float w = max(v, soft) / max(l, 1e-4);

  imageStore(uOut, p, vec4(c * w, 1.0));
}
