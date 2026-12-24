// IW4x-32: the smoke probe's vertex stage - a position/colour passthrough. Generated into
// test_pattern_spv.h by iw4x32/native/tools/gen_vk_test_shaders.py.
#version 450

layout(location = 0) in vec2 inPos;
layout(location = 1) in vec4 inColor;

layout(location = 0) out vec4 outColor;

void main()
{
  outColor = inColor;
  gl_Position = vec4(inPos, 0.0, 1.0);
}
