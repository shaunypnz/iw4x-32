// IW4x-32: FSR 1 EASU - the upscale half of AMD FidelityFX Super Resolution 1, as a Vulkan compute pass.
//
//
// AMD's own ffx_fsr1.h does the work; this file only answers the three texture reads it asks for and
// stores what it returns. The constants are FsrEasuCon()'s words as the client already computes them
// (SceneUpscale::EasuCon, compiled with A_CPU in UpscaleCon.cpp) - pushed unchanged, so the CPU half of the
// D3D9 pass and of this one are the same bytes.
//
// One invocation writes four pixels of a 16x16 tile (AMD's layout: ARmp8x8 plus three 8-pixel steps),
// so the dispatch is ceil(w / 16) x ceil(h / 16) groups of 64. A pixel past the output size is skipped,
// not clamped: a clamped store would write the last column twice and hide a dispatch that is too small.

#version 450
#extension GL_GOOGLE_include_directive : require

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

// The same block in both FSR 1 shaders, in this order: the C side pushes it once for both passes
// (IW4X32_FSR1_PUSH_BYTES in fsr1_vk.h).
layout(push_constant) uniform Fsr1Push
{
  uvec4 easu0;
  uvec4 easu1;
  uvec4 easu2;
  uvec4 easu3;
  uvec4 rcas;
  uvec4 outSize; // x, y = the output's size in pixels
}
pc;

layout(set = 0, binding = 0) uniform sampler2D fsrIn; // the scene at render size, clamp-to-edge, linear
layout(set = 0, binding = 1, rgba16f) uniform writeonly image2D fsrOut; // display size, read by RCAS

#define A_GPU 1
#define A_GLSL 1
#include "ffx_a.h"

#define FSR_EASU_F 1
AF4 FsrEasuRF(AF2 p) { return textureGather(fsrIn, p, 0); }
AF4 FsrEasuGF(AF2 p) { return textureGather(fsrIn, p, 1); }
AF4 FsrEasuBF(AF2 p) { return textureGather(fsrIn, p, 2); }
#include "ffx_fsr1.h"

void fsr1Easu(AU2 p)
{
  if (p.x >= pc.outSize.x || p.y >= pc.outSize.y)
  {
    return;
  }
  AF3 c;
  FsrEasuF(c, p, pc.easu0, pc.easu1, pc.easu2, pc.easu3);
  imageStore(fsrOut, ASU2(p), AF4(c, 1.0));
}

void main()
{
  AU2 gxy = ARmp8x8(gl_LocalInvocationID.x) + AU2(gl_WorkGroupID.x << 4u, gl_WorkGroupID.y << 4u);
  fsr1Easu(gxy);
  gxy.x += 8u;
  fsr1Easu(gxy);
  gxy.y += 8u;
  fsr1Easu(gxy);
  gxy.x -= 8u;
  fsr1Easu(gxy);
}
