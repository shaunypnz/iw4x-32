// IW4x-32: FSR 1 RCAS - the sharpening half of AMD FidelityFX Super Resolution 1, as a Vulkan compute pass.
//
//
// Reads EASU's display-size image texel by texel (RCAS samples a cross of five, never between texels)
// and writes the frame the caller presents. The sharpness is FsrRcasCon()'s word, as r_sharpness
// becomes it in SceneUpscale::RcasCon - 0 stops is the sharpest, each stop halves it.
//
// Same tile layout, push block and bounds rule as fsr1_easu_comp.glsl.

#version 450
#extension GL_GOOGLE_include_directive : require

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

layout(push_constant) uniform Fsr1Push
{
  uvec4 easu0;
  uvec4 easu1;
  uvec4 easu2;
  uvec4 easu3;
  uvec4 rcas;
  uvec4 outSize;
}
pc;

layout(set = 0, binding = 0) uniform sampler2D fsrIn; // EASU's output
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D fsrOut; // the upscaled, sharpened frame

#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"

#define FSR_RCAS_F 1
AF4 FsrRcasLoadF(ASU2 p) { return texelFetch(fsrIn, p, 0); }
void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b) {}
#include "ffx_fsr1.h"

void fsr1Rcas(AU2 p)
{
  if (p.x >= pc.outSize.x || p.y >= pc.outSize.y)
  {
    return;
  }
  AF3 c;
  FsrRcasF(c.r, c.g, c.b, p, pc.rcas);
  imageStore(fsrOut, ASU2(p), AF4(c, 1.0));
}

void main()
{
  AU2 gxy = ARmp8x8(gl_LocalInvocationID.x) + AU2(gl_WorkGroupID.x << 4u, gl_WorkGroupID.y << 4u);
  fsr1Rcas(gxy);
  gxy.x += 8u;
  fsr1Rcas(gxy);
  gxy.y += 8u;
  fsr1Rcas(gxy);
  gxy.x -= 8u;
  fsr1Rcas(gxy);
}
