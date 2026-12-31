// IW4x-32: AMD's FSR 1 constant setup, compiled for the CPU. See UpscaleCon.hpp.
//
// This file exists so that nothing in the DLL but this one includes AMD's ffx_a.h, and so that the
// numbers a player's r_sharpness turns into are AMD's and not ours.

#include "UpscaleCon.hpp"

#include <cmath>
#include <cstring>
#include <cstdlib>

// AMD's headers are C with restrict pointers and short macros; their warnings are AMD's.
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4100 4127 4505)
#endif
#define A_CPU 1
#include "UpscaleShaders/ffx_a.h"
#include "UpscaleShaders/ffx_fsr1.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace SceneUpscale
{
  void FsrRcasCon(RcasCon& con, const float stops)
  {
    ::FsrRcasCon(con.u32, stops);
  }

  void FsrEasuCon(EasuCon& con, const float viewportX, const float viewportY,
                  const float sizeX, const float sizeY, const float outX, const float outY)
  {
    // AMD's function answers 32-bit words (it is written to be called from a shader too). A D3D9
    // constant register is a float, so the words ARE the values the pass reads: both views of the
    // struct get the same bytes, and a caller takes whichever it wants.
    std::uint32_t bits[4][4];

    ::FsrEasuCon(bits[0], bits[1], bits[2], bits[3],
                 viewportX, viewportY, sizeX, sizeY, outX, outY);

    std::memcpy(con.u32, bits, sizeof(bits));
    std::memcpy(con.f32, bits, sizeof(bits));
  }
}
