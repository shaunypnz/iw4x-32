// IW4x-32: AMD's FSR 1 (EASU + RCAS) as Direct3D 9 pixel shaders, ps_3_0.
//
// The algorithm is AMD's, verbatim: ffx_a.h and ffx_fsr1.h in this folder are the official
// FidelityFX FSR 1.0 source (MIT, see LICENSE.txt). What this file adds is the D3D9 half AMD does
// not ship - their path is Direct3D 12 / Vulkan with compute shaders:
//
//   * ps_3_0 has no textureGather(). FsrEasuRF/GF/BF() below emulate it: four point-filtered fetches
//     per gather, in the order D3D10/11 and Vulkan gather4 returns them (+y, +x+y, +x, 0 - see
//     README.md), and AMD's FsrEasuF() is pointed at those.
//   * A gather reads one channel; this port reads all three out of the same fetch and picks the one
//     the callback is for. Same texels, same numbers - 12 texels per output pixel either way.
//   * ps_3_0 has no SV_Position, so the integer output position AMD's filters take comes from the
//     interpolant: floor(uv * output size), which is the pixel the pass is drawing.
//   * The constants come from FsrRcasCon()/FsrEasuCon() on the CPU (the reference the CHECK compares
//     them against is iw4x32/tools/fsr1_cpu.py) and arrive in constant registers.
//
// Entry points: Fsr1BilinearPS (the plain `bilinear` option), Fsr1EasuPS (the edge-directed upscale)
// and Fsr1RcasPS (the sharpen pass EASU is designed to run with).

#define A_GPU 1
#define A_HLSL 1
#include "ffx_a.h"

// ps_3_0 has no bit cast and no free uint arithmetic (fxc X3543 / X3548), so AMD's uint types and
// their bit-packing macros are replaced by the float ones before their filters are read. See the
// note in ffx_a_ps30.h - it changes what the code says, not what it computes.
#include "ffx_a_ps30.h"

#define FSR_EASU_F 1
#define FSR_RCAS_F 1
#include "ffx_fsr1.h"

// The scene, rendered at r_renderScale x the output size. s0 is point filtered (every tap below asks
// for an exact texel), s1 is linear (what the `bilinear` option stretches with).
sampler2D Fsr1ScenePoint : register(s0);
sampler2D Fsr1SceneLinear : register(s1);

// 1 / the size of the scene texture, its size, the size being drawn to, and the pass constants.
float2 Fsr1InvSceneSize : register(c0);
float2 Fsr1SceneSize : register(c1);
float2 Fsr1OutSize : register(c2);
float4 Fsr1RcasCon : register(c3); // FsrRcasCon(): .x holds exp2(-r_sharpness)
float4 Fsr1EasuCon0 : register(c4);
float4 Fsr1EasuCon1 : register(c5);
float4 Fsr1EasuCon2 : register(c6);
float4 Fsr1EasuCon3 : register(c7);

//------------------------------------------------------------------------------------------------------------------------------
// One channel of the 2x2 block a gather4 at p would return.
//
// p is a NORMALISED texture coordinate (FsrEasuCon()'s con1 is 1/size, so p0..p3 are uv, not texels -
// 2026-12-10 RX 9070: reading p as texels made every pixel fetch texel (0,0) and the frame one flat
// colour). A gather at uv p returns the 2x2 block bilinear filtering at p would read: its top-left texel
// is t = floor(p * size - 0.5). In D3D/Vulkan order, with y going down:
//      w = (t.x, t.y)      z = (t.x+1, t.y)
//      x = (t.x, t.y+1)    y = (t.x+1, t.y+1)
// which is the order AMD's FsrEasuF() names its taps in (bczz: x = b, y = c).

#define FSR1_GATHER(FN, CHANNEL)                                                                    \
  float4 FN(float2 p)                                                                               \
  {                                                                                                 \
    const float2 t = floor(p * Fsr1SceneSize - 0.5);                                                \
    const float2 c = (t + 0.5) * Fsr1InvSceneSize;                                                  \
    const float2 dx = float2(Fsr1InvSceneSize.x, 0.0);                                              \
    const float2 dy = float2(0.0, Fsr1InvSceneSize.y);                                              \
    float4 r;                                                                                       \
    r.x = tex2Dlod(Fsr1ScenePoint, float4(c + dy, 0.0, 0.0)).CHANNEL;                               \
    r.y = tex2Dlod(Fsr1ScenePoint, float4(c + dx + dy, 0.0, 0.0)).CHANNEL;                          \
    r.z = tex2Dlod(Fsr1ScenePoint, float4(c + dx, 0.0, 0.0)).CHANNEL;                               \
    r.w = tex2Dlod(Fsr1ScenePoint, float4(c, 0.0, 0.0)).CHANNEL;                                    \
    return r;                                                                                       \
  }

FSR1_GATHER(Fsr1GatherR, r)
FSR1_GATHER(Fsr1GatherG, g)
FSR1_GATHER(Fsr1GatherB, b)

#undef FSR1_GATHER

AF4 FsrEasuRF(AF2 p) { return Fsr1GatherR(p); }
AF4 FsrEasuGF(AF2 p) { return Fsr1GatherG(p); }
AF4 FsrEasuBF(AF2 p) { return Fsr1GatherB(p); }

//------------------------------------------------------------------------------------------------------------------------------
// RCAS reads single texels by integer position.

AF4 FsrRcasLoadF(ASU2 p)
{
  return tex2Dlod(Fsr1ScenePoint, float4((float2(p) + 0.5) * Fsr1InvSceneSize, 0.0, 0.0));
}

void FsrRcasInputF(inout AF1 r, inout AF1 g, inout AF1 b)
{
  // The scene is already in the display's colour space, so there is nothing to convert.
}

//------------------------------------------------------------------------------------------------------------------------------
// Entry points. `uv` covers the destination (0..1 over the target being drawn to), so the pass draws
// one triangle or quad over the whole of it.

struct Fsr1Out
{
  float4 color : COLOR;
};

Fsr1Out Fsr1BilinearPS(float2 uv : TEXCOORD0)
{
  Fsr1Out o;
  o.color = tex2D(Fsr1SceneLinear, uv);
  return o;
}

Fsr1Out Fsr1EasuPS(float2 uv : TEXCOORD0)
{
  Fsr1Out o;
  AF3 pix;
  FsrEasuF(pix, AU2(floor(uv * Fsr1OutSize)),
           Fsr1EasuCon0, Fsr1EasuCon1, Fsr1EasuCon2, Fsr1EasuCon3);
  o.color = float4(pix, 1.0);
  return o;
}

Fsr1Out Fsr1RcasPS(float2 uv : TEXCOORD0)
{
  Fsr1Out o;
  AF1 r, g, b;
  FsrRcasF(r, g, b, AU2(floor(uv * Fsr1OutSize)), Fsr1RcasCon);
  o.color = float4(r, g, b, 1.0);
  return o;
}
