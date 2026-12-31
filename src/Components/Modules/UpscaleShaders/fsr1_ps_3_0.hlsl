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

//------------------------------------------------------------------------------------------------------------------------------
// IW4x-32: the supersampling downsample (r_renderScale above 1, drawn by UpscalePass.cpp at Present).
//
// The big frame is a texture, the output the window's rect, so this is one separable filter pass read
// from s1 (linear-filtered, clamped - PassStates() sets that and this pass runs inside its own state
// block). The filter per axis is a Catmull-Rom cubic over the footprint the output pixel covers:

//   * taps sit at fixed offsets around the output pixel's source position, stride 4*scale/taps texels,
//     so they span the cubic's support (2*scale texels each side of the centre) - and at a scale with
//     a fractional part (1.5 = 6 taps, stride 1.0) they land ON the big frame's texel centres.
//   * the weights come from UpscalePass.cpp in c5/c6. They depend only on the tap count: the slices
//     are equal parts of the support and the cubic is evaluated in support-relative units, so the
//     scale cancels out of the integral and every axis of every scale shares one table.
//   * the phase is snapped IN the shader: the source position moves to the nearest texel centre
//     (floor(uv*size)+0.5) before the taps fan out from it. At scale 1.5 the unsnapped positions
//     alternate between texel centres and texel edges from pixel to pixel; snapped, a LINEAR fetch
//     reads the exact texel its weight names (position = uv*size - 0.5 is D3D9's half-texel shift,
//     and it lands identically for every tap, so the taps stay centred while the fetches move by
//     whole texels). What snapping buys: the weighted sum is an EXACT weighted average of real
//     texels, so a flat area downsamples to the same flat colour and a 2-pixel checker keeps it -
//     hardware bilinear at an off-centre phase reads different texel pairs per output pixel and
//     paints the checker grey (measured on the RX 570 for the 2026-12 SSAA task: a
//     bilinear-downsampled 2px checker came out flat).
//   * integer scales (2.0) do not run this filter: they take the one bilinear fetch below, which
//     lands on the centre of a scale x scale block and so reads its exact mean (the D3D9 bilinear
//     ramp is linear: at the centre of N texels it returns their average, N taps for nothing).

float4 SsaaFilter : register(c3); // (taps along x, stride in texels, taps along y, stride in texels)
float4 SsaaWeights0 : register(c5); // the table, taps 0..3
float4 SsaaWeights1 : register(c6); // and taps 4..7 (zero when the table is the 6-tap one)

Fsr1Out SsaaDownsamplePS(float2 uv : TEXCOORD0)
{
  // The phase snap, then the first tap's uv: the taps are centred on the snapped position, one
  // stride apart, and a stride of 4*scale/taps texels in texel units is step = stride/size in uv.
  const float2 centre = (floor(uv * Fsr1SceneSize) + 0.5) * Fsr1InvSceneSize;
  const float2 step = float2(SsaaFilter.y * Fsr1InvSceneSize.x, SsaaFilter.w * Fsr1InvSceneSize.y);
  const float2 first = centre - float2((SsaaFilter.x - 1.0) * 0.5 * step.x, (SsaaFilter.z - 1.0) * 0.5 * step.y);

  float3 acc = float3(0.0, 0.0, 0.0);
  for (int j = 0; j < 8; ++j)
  {
    if ((float)j < SsaaFilter.z)
    {
      const float wj = j < 4 ? SsaaWeights0[j] : SsaaWeights1[j - 4];
      for (int i = 0; i < 8; ++i)
      {
        if ((float)i < SsaaFilter.x)
        {
          const float wi = i < 4 ? SsaaWeights0[i] : SsaaWeights1[i - 4];
          acc += (wi * wj) * tex2Dlod(Fsr1SceneLinear, float4(first + float2(i * step.x, j * step.y), 0.0, 0.0)).rgb;
        }
      }
    }
  }

  Fsr1Out o;
  o.color = float4(acc, 1.0);
  return o;
}
