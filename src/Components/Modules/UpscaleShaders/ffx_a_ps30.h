// IW4x-32: AMD's portability layer, retyped for Direct3D 9's ps_3_0.
//
// Include it between ffx_a.h and ffx_fsr1.h. It changes no algorithm and no number: it says what
// AMD's filter functions mean on a shader model that cannot spell what they are written in.
//
// Two hard limits of ps_3_0, both measured with the SDK's fxc (the numbers are in the CHECK
// output, iw4x32/tools/check_upscale.py):
//
//   X3543 "asint cannot be used on ps_3_0"  - there is no bit cast on this shader model, so
//                                             AF1_AU1()/AF2_AU2() cannot be what AMD defines.
//   X3548 "in ps_3_0 uints can only be used with known-positive values, use int if possible"
//                                           - integer arithmetic on uint is refused unless fxc can
//                                             prove the sign, and AMD's filters add to and index
//                                             with their positions.
//
// Neither is a problem for what the filters actually need:
//
//   * A D3D9 constant register is a float. There is no integer constant buffer to smuggle bits
//     through, so the bit casts AMD's FsrEasuCon()/FsrRcasCon() output exists for are the identity
//     here - the value we upload IS the float the filter wants.
//   * A pixel position is a whole number. Every whole number up to 2^24 is exactly a float32, and no
//     screen this feature will ever run on is 16 million pixels wide, so the position travels as a
//     float and is converted to int where AMD's code asks for int (RCAS' texture offsets).
//
// The 16-bit (H) versions of the filters are not used: ps_3_0 has no 16-bit lane, and fsr1_ps_3_0.hlsl
// asks for the F versions only.

// No `#pragma once`: fxc ignores it on this shader model (warning X3568), and the guard below is
// the thing that actually works.
#ifndef FFX_A_PS30_H
#define FFX_A_PS30_H

#undef AU1
#undef AU2
#undef AU3
#undef AU4
#define AU1 float
#define AU2 float2
#define AU3 float3
#define AU4 float4

// Bit cast in, bit cast out: on this shader model both are the value itself, because the register
// file the values travel through is float.
#undef AF1_AU1
#undef AF2_AU2
#undef AF3_AU3
#undef AF4_AU4
#undef AU1_AF1
#undef AU2_AF2
#undef AU3_AF3
#undef AU4_AF4
#define AF1_AU1(x) ((AF1)(x))
#define AF2_AU2(x) ((AF2)(x))
#define AF3_AU3(x) ((AF3)(x))
#define AF4_AU4(x) ((AF4)(x))
#define AU1_AF1(x) ((AU1)(x))
#define AU2_AF2(x) ((AU2)(x))
#define AU3_AF3(x) ((AU3)(x))
#define AU4_AF4(x) ((AU4)(x))

// AMD's three fast approximations are bit tricks on the float (the Quake family: 1/x is
// 0x7EF07EBB - bits(x), 1/sqrt(x) is 0x5F347D74 - bits(x)/2). ps_3_0 pixel shaders have neither bit
// operations (fxc X3535) nor a bit cast (X3543), and D3D9 hands the shader a real rsqrt and a real
// divide anyway. Replacing them makes the filter MORE accurate - and it says out loud where a pixel
// from this shader model is therefore not bit-identical to a pixel from AMD's GCN reference.
//
// The guard on the denominator is what makes the swap safe rather than black: AMD's trick answers
// about 3.4e38 for an input of 0 - huge but finite, which EASU multiplies by 0 to get 0 - while a
// plain 1.0/0 answers infinity, and 0 * infinity is NaN. Clamping away from zero keeps the answer
// finite, which is the only property the code around these calls actually relies on.
#define FSR1_RCP_MIN (1.175494351e-38)
AF1 Fsr1Rcp(AF1 x)
{
  return AF1_(1.0) / (abs(x) < (AF1)FSR1_RCP_MIN ? (x < AF1_(0.0) ? -(AF1)FSR1_RCP_MIN : (AF1)FSR1_RCP_MIN) : x);
}
AF1 Fsr1Rsq(AF1 x)
{
  return rsqrt(max(x, (AF1)FSR1_RCP_MIN));
}
#define APrxLoRcpF1(x) Fsr1Rcp(x)
#define APrxMedRcpF1(x) Fsr1Rcp(x)
#define APrxLoRsqF1(x) Fsr1Rsq(x)

#endif
