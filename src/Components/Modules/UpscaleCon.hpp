#pragma once

#include <cstdint>

namespace SceneUpscale
{
  // IW4x-32: the CPU half of AMD's two FSR 1 passes - the constants the shaders read.
  //
  // These are thin wrappers around FsrEasuCon() and FsrRcasCon() of
  // src/Components/Modules/UpscaleShaders/ffx_fsr1.h (MIT, see the LICENSE.txt beside it): AMD's own
  // code, compiled here with A_CPU, so the numbers the DLL hands the shaders are the numbers AMD's
  // reference produces. There is no local re-implementation of the maths to drift.
  //
  // The wrappers are their own translation unit for one reason: ffx_a.h defines a handful of short
  // macros (inAF4, outAU4, initAL2, ...) that an engine header has no business seeing. Everything
  // else in the DLL includes this file and includes nothing of AMD's.
  //
  // iw4x32/tools/check_upscale.py compiles the same two AMD headers by itself (the C probe
  // iw4x32/tools/fsr_con_probe.c) and compares what they answer - bit for bit - with the Python
  // reference iw4x32/tools/fsr1_cpu.py. The constants are then one number in three places: in the
  // shader, in the DLL, and in the tool that checks them.

  // EASU's four constant registers. AMD's FsrEasuCon() writes 32-bit words; the pass reads floats
  // (the c4..c7 of fsr1_ps_3_0.hlsl), so both views of the same 16 values are kept.
  struct EasuCon
  {
    std::uint32_t u32[4][4];
    float f32[4][4];
  };

  // RCAS' constant register: con0 is exp2(-stops) as a float, con1 the same weight twice as packed
  // halfs (the 16-bit path, filled in anyway), con2 and con3 zero. fsr1_ps_3_0.hlsl reads .f32[0].
  union RcasCon
  {
    std::uint32_t u32[4];
    float f32[4];
  };

  // "stops" is r_sharpness: 0 is the most sharpening FSR will do, each further stop halves it.
  void FsrRcasCon(RcasCon& con, float stops);

  // All sizes in pixels. "viewport" is the part of the input image that gets scaled, "size" the
  // input image itself (the two differ with dynamic resolution only), "out" the resolution the
  // input is upscaled to.
  void FsrEasuCon(EasuCon& con, float viewportX, float viewportY,
                  float sizeX, float sizeY, float outX, float outY);
}
