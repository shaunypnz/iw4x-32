// IW4x-32: the smoke probe's fragment stage - it writes the vertex colour straight out, so the
// frame the probe presents is the exact colour table it reads back. Generated into
// test_pattern_spv.h by iw4x32/native/tools/gen_vk_test_shaders.py.
#version 450

layout(location = 0) in vec4 outColor;

layout(location = 0) out vec4 fragColor;

void main()
{
  fragColor = outColor;
}
