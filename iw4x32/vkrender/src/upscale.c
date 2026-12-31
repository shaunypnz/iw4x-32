/* IW4x-32: upscale.c - the upscaler inputs: the math, the mode table and the probe.
 *
 * Two halves, and the split is the point.
 *
 * The first half is arithmetic - the jitter sequence, the projection that turns a world point into a
 * motion vector, the half-float pair that vector is stored in, the mip bias, the reactive mask. None
 * of it needs a GPU, a Vulkan device or the game, and all of it can be WRONG in a way a screenshot
 * cannot see: a vector with a flipped sign still gives you a picture, it just smears when the player
 * turns, and nobody notices for a release. So this half is written to be driven from the host by
 * iw4x32/vkrender/tools/check_mvec.py, which compares every answer below with an independent Python
 * answer on camera moves whose vectors are known before either program runs - and plants bad cases to
 * prove it is looking.
 *
 * The second half is a claim about a machine: can FSR 2 run here, is NVIDIA's Streamline present,
 * what does Intel's licence let us ship. A claim of that kind is never compiled in - it is answered
 * by probing, and a mode that cannot run degrades to one that can and says so in one console line.
 * Step 1 of this renderer (vkrender.h: the device of our own, the IDirect3D9 the game gets, NOTHING
 * drawn) means every mode below answers unavailable today, with the sentence naming what is missing.
 * When step 2 has an internal colour, depth and vector buffer it calls iw4x32_upscale_scene_pass()
 * and the answers change with it - which is the seam the checker plants, rather than a constant the
 * checker happens to agree with.
 *
 */

/* IW4x-32: the host test build compiles this file with cc, where <windows.h> does not exist and not
 * one Win32 call below is made: the probe answers "no vendor runtime" because there is no loader to
 * ask. Everything Win32 sits behind IW4X32_UPSCALE_WIN32, which the MSVC build gets from _MSC_VER.
 * The arithmetic half - the half the checker reads - is the same source either way. */
#ifdef _MSC_VER
#define IW4X32_UPSCALE_WIN32 1
#include "vk_win32.h"
#endif

#include <math.h>
#include <stdio.h>
#include <string.h>

/* The interface one level up: iw4x32/vkrender/upscale.h, spelled relative so that both the renderer
 * project (whose include dirs are src/ and include/) and the client project can take it without a
 * new search path. */
#include "../upscale.h"

/* One line, said once, that this half of the renderer is in the binary - the same trick as
 * IW4x32-vkrender-x64 in vkrender_hook.c: "the DLL built" must not be able to mean "the upscaler
 * inputs were left out of the build". iw4x32_upscale_status() prints it, so it is reachable and the
 * checker reads it out of the image rather than out of a string table nothing calls. */
#define IW4X32_UPSCALE_MARKER "IW4x32-upscale-inputs"

/* What the renderer has told us it feeds. Step 1 feeds nothing, which is the whole story of why no
 * temporal mode runs today. Four flags rather than one because a real renderer gets them one at a
 * time, and a mode that needs depth must be able to name depth as the missing thing. */
static int iw4x32_scene_colour;
static int iw4x32_scene_depth;
static int iw4x32_scene_motion;
static int iw4x32_scene_reactive;

/* The buffers behind those flags: the memory a scene pass drew into, bound by the renderer that owns
 * it (upscale.h: the formats are fixed there, the allocation stays with the renderer). `width` and
 * `height` are the size the bound kinds agree on - colour, depth and motion are indexed by one pixel
 * coordinate, so a second size among them is not two inputs, it is one broken frame - and a flag can
 * say yes while this says nothing, which is the difference between a renderer that MEANS it has
 * vectors and one that has them. The probe asks this one. */
struct iw4x32_upscale_slot
{
  const void* pixels;
  unsigned int width, height, pitch;
};

static struct iw4x32_upscale_slot iw4x32_buffers[IW4X32_UPSCALE_BUFFER_COUNT];
static unsigned int iw4x32_buffer_width, iw4x32_buffer_height;

/* The size no display is wider than, and the reason the check is here rather than trusting the
 * caller: an absurd width means the renderer computed a scale from a size it had not read yet, and
 * refusing it costs one log line instead of binding a stride that overflows at width * bpp. */
#define IW4X32_SCENE_MAX_DIM 16384u

// Returns four because every input is assumed to be four bytes per texel.
int iw4x32_upscale_buffer_bpp(int kind)
{
  /* Every input is four bytes a texel: RGBA8, R32F, the half-float pair, R32F. One number per kind
   * because a caller that multiplies by its OWN idea of a texel is how a padded allocation starts
   * being read as a tight one. */
  if (kind < 0 || kind >= IW4X32_UPSCALE_BUFFER_COUNT)
  {
    return 0;
  }

  return 4;
}

// Sets the pixel data and dimensions for an upscale buffer, checking for various invalid input conditions.
int iw4x32_upscale_bind(int kind, const void* pixels, unsigned int width, unsigned int height,
                        unsigned int pitch_bytes, const char** why)
{
  struct iw4x32_upscale_slot* slot;
  int other;

  if (why)
  {
    *why = NULL;
  }

  if (kind < 0 || kind >= IW4X32_UPSCALE_BUFFER_COUNT)
  {
    if (why)
    {
      *why = "no such scene input";
    }
    return 0;
  }

  slot = &iw4x32_buffers[kind];

  if (!pixels)
  {
    /* Release. The size stays while any kind is still bound - a renderer that drops the reactive mask
     * on a frame must not take the colour buffer's size with it - and goes to zero with the last one,
     * so "nothing bound" and "size 0" mean the same thing here. */
    slot->pixels = NULL;
    slot->width = slot->height = slot->pitch = 0;

    for (other = 0; other < IW4X32_UPSCALE_BUFFER_COUNT; ++other)
    {
      if (iw4x32_buffers[other].pixels)
      {
        return 1;
      }
    }

    iw4x32_buffer_width = iw4x32_buffer_height = 0;
    return 1;
  }

  if (!width || !height)
  {
    if (why)
    {
      *why = "a scene buffer of no pixels is not an input";
    }
    return 0;
  }

  if (width > IW4X32_SCENE_MAX_DIM || height > IW4X32_SCENE_MAX_DIM)
  {
    if (why)
    {
      *why = "a scene buffer bigger than any display: a size that was read before it existed";
    }
    return 0;
  }

  if (pitch_bytes < width * (unsigned int)iw4x32_upscale_buffer_bpp(kind))
  {
    if (why)
    {
      *why = "a row stride narrower than the pixels the row must hold";
    }
    return 0;
  }

  for (other = 0; other < IW4X32_UPSCALE_BUFFER_COUNT; ++other)
  {
    const struct iw4x32_upscale_slot* bound = &iw4x32_buffers[other];

    if (other != kind && bound->pixels && (bound->width != width || bound->height != height))
    {
      if (why)
      {
        *why = "colour, depth and motion must be buffers of ONE frame";
      }
      return 0;
    }
  }

  slot->pixels = pixels;
  slot->width = width;
  slot->height = height;
  slot->pitch = pitch_bytes;
  iw4x32_buffer_width = width;
  iw4x32_buffer_height = height;
  return 1;
}

// Populates the output structure with the current buffer's pixel availability, width, and height.
void iw4x32_upscale_inputs_bound(struct iw4x32_upscale_bound* out)
{
  int kind;

  if (!out)
  {
    return;
  }

  for (kind = 0; kind < IW4X32_UPSCALE_BUFFER_COUNT; ++kind)
  {
    out->present[kind] = iw4x32_buffers[kind].pixels ? 1 : 0;
  }

  out->width = iw4x32_buffer_width;
  out->height = iw4x32_buffer_height;
}

// Checks if all requested upscale buffers have allocated pixel data, returning true only if all required buffers
// are present or none are needed.
int iw4x32_upscale_inputs_ok(unsigned int needs)
{
  int kind;

  for (kind = 0; kind < IW4X32_UPSCALE_BUFFER_COUNT; ++kind)
  {
    if ((needs & (1u << kind)) && !iw4x32_buffers[kind].pixels)
    {
      return 0;
    }
  }

  /* Needs nothing at all (needs == 0) still answers no without a frame: the caller that asks "can
   * this mode run" with no required input is asking about a mode that draws nothing, and "no" is the
   * answer that keeps it out of a player's settings. */
  return iw4x32_buffer_width > 0 && iw4x32_buffer_height > 0;
}

/* The coarse form of "what does the renderer feed", from a renderer that has the inputs before it has
 * bound them (upscale.h). It sets the WORDS and nothing else: iw4x32_upscale_probe() asks the buffers,
 * so a flag that was never backed by a buffer shows up in the status as the input that is missing and
 * changes no mode's answer. A renderer that has memory uses iw4x32_upscale_bind(). */
void iw4x32_upscale_scene_pass(int have_colour, int have_depth, int have_motion, int have_reactive)
{
  iw4x32_scene_colour = have_colour ? 1 : 0;
  iw4x32_scene_depth = have_depth ? 1 : 0;
  iw4x32_scene_motion = have_motion ? 1 : 0;
  iw4x32_scene_reactive = have_reactive ? 1 : 0;
}

/* Whether AMD's FSR 2 reconstruction is compiled into this build. It is not, and this is the only
 * place the answer lives: a fact about the BUILD has no business being settable by a renderer, because
 * a renderer that could set it could also set it on the day somebody wants the log to read nicely.
 * When the MIT FSR 2 code lands (its shaders and its compute pipeline, on a device that has one), the
 * define becomes 1 and fsr2 / fsr3 start answering OURS with no other file touched. */
#define IW4X32_FSR2_IN_BUILD 0

// Returns a build flag indicating that FSR2 reconstruction is included in the build.
int iw4x32_upscale_fsr2_reconstruction(void)
{
  return IW4X32_FSR2_IN_BUILD;
}

/* Whether a VENDOR runtime was registered for each mode, by the renderer that found it. Ours is NOT
 * stored here: iw4x32_upscale_pass_source() answers OURS from the build, so the only thing a caller
 * can register is somebody else's DLL turning up - which is a fact about the machine, and the kind of
 * fact that only a run can produce. */
static int iw4x32_pass_state[IW4X32_UPSCALE_MODE_COUNT];

// Sets the pass state for an upscale mode based on the provided mode and source pass.
void iw4x32_upscale_register_pass(int mode, int pass_source)
{
  if (mode < 0 || mode >= IW4X32_UPSCALE_MODE_COUNT)
  {
    return;
  }

  iw4x32_pass_state[mode] = (pass_source == IW4X32_UPSCALE_PASS_VENDOR) ? IW4X32_UPSCALE_PASS_VENDOR
                                                                        : IW4X32_UPSCALE_PASS_NONE;
}

// Returns a pass state based on the provided upscale mode, handling specific modes differently.
int iw4x32_upscale_pass_source(int mode)
{
  if (mode < 0 || mode >= IW4X32_UPSCALE_MODE_COUNT)
  {
    return IW4X32_UPSCALE_PASS_NONE;
  }

  /* Our own code, because it is in the DLL: bilinear is arithmetic this file could do itself, fsr1 is
   * UpscaleShaders/fsr1_ps_3_0.hlsl compiled into the binary plus AMD's own stops-to-constants code
   * (src/Components/Modules/UpscaleCon.cpp), which check_upscale.py compares against AMD's Python port.
   * "In the build" is not "run on this hardware": `tested` in the table above answers that, separately.
   */
  if (mode == IW4X32_UPSCALE_OFF || mode == IW4X32_UPSCALE_BILINEAR || mode == IW4X32_UPSCALE_FSR1)
  {
    return IW4X32_UPSCALE_PASS_OURS;
  }

  if (mode == IW4X32_UPSCALE_FSR2 || mode == IW4X32_UPSCALE_FSR3)
  {
    return iw4x32_upscale_fsr2_reconstruction() ? IW4X32_UPSCALE_PASS_OURS
                                                : iw4x32_pass_state[mode];
  }

  /* dlss / xess: NVIDIA's or Intel's runtime, if the loader found one. iw4x32_upscale_probe() asks the
   * loader and registers the answer, so this stays true after the question was asked. */
  return iw4x32_pass_state[mode];
}

/* Modes that read this one are answering a question about a machine, so they say which machine they
 * asked about. The loader probe sets it to "win" (LoadLibrary found nothing / found these); a host
 * build keeps "host", which is what the checker prints and what makes a run on this VM honest. */
#ifdef IW4X32_UPSCALE_WIN32
static const char* iw4x32_probe_env = "this machine's loader";
#else
static const char* iw4x32_probe_env = "host test build, no Win32 loader";
#endif

/* ------------------------------------------------------------------------------ the mode table
 * `tested` is a fact about THIS project's hardware, not a claim about the vendor: the test box is an
 * AMD RX 570, so a mode that needs an NVIDIA driver cannot be tested there and 0 is the only honest
 * answer until someone runs it on the hardware it needs. Compiled-but-never-run is reported exactly
 * that way, which is what the task asks for instead of a silent green. */
struct iw4x32_upscale_row
{
  int temporal;      /* wants depth + motion vectors + jitter, so it costs them */
  int tested;        /* has run on this project's test hardware at all */
  const char* needs; /* one line: what has to be true before it can run */
  const char* fallback;
};

static const struct iw4x32_upscale_row iw4x32_upscale_rows[IW4X32_UPSCALE_MODE_COUNT] = {
    /* off      */ {0, 1, "nothing", "off"},
    /* bilinear*/ {0, 1, "a scene pass to resolve", "off"},
    /* fsr1    */ {0, 1, "a scene pass to resolve", "bilinear"},
    /* fsr2    */ {1, 0, "a scene pass with depth and motion vectors", "fsr1"},
    /* fsr3    */ {1, 0, "a scene pass with depth and motion vectors", "fsr2"},
    /* dlss    */ {1, 0, "an NVIDIA driver and NVIDIA's Streamline DLLs", "fsr2"},
    /* xess    */ {1, 0, "Intel's XeSS DLLs", "fsr2"}
};

/* The DLLs each vendor runtime is found in, by name only. They are NEVER linked: a temporal upscaler
 * that is an import table entry is a client that fails to start on the machines that do not have it,
 * which is every AMD and Intel box on the network. They are asked for with LoadLibraryExA when the
 * mode is, and nothing else, and check_mvec.py reads the built DLL's import table to prove none of
 * these names is in it. Recorded with the licence verdict in reference/upscaler_backends.json.
 *
 * The NVIDIA half of that list lives in iw4x32_sl_runtime_dll_names() (upscale_streamline.c), which
 * is the only place Streamline's own DLL names are spelled; XeSS's are here. */
static const char* const iw4x32_xess_dlls[2] = {"libxess.dll", "igxess.dll"};

// Checks if a specific upscale mode utilizes temporal information, returning zero for invalid modes.
int iw4x32_upscale_is_temporal(int mode)
{
  if (mode < 0 || mode >= IW4X32_UPSCALE_MODE_COUNT)
  {
    return 0;
  }

  return iw4x32_upscale_rows[mode].temporal;
}

// Returns the string name corresponding to a given upscale mode integer, defaulting to "off" for invalid modes.
const char* iw4x32_upscale_mode_name(int mode)
{
  if (mode < 0 || mode >= IW4X32_UPSCALE_MODE_COUNT)
  {
    return "off";
  }

  return iw4x32_upscale_mode_names[mode];
}

// Sets the motion vector convention based on the specified upscale mode for compatibility.
struct iw4x32_mvec_convention iw4x32_upscale_mvec_convention(int mode)
{
  struct iw4x32_mvec_convention c;

  /* Ours, and the form every backend is converted from: framebuffer UV, current minus previous. */
  c.space = IW4X32_MVEC_UV;
  c.sign = 1;
  c.scale = 1.0f;

  switch (mode)
  {
  case IW4X32_UPSCALE_FSR2:
  case IW4X32_UPSCALE_FSR3:
    /* AMD takes the vector in framebuffer UV. Documented as pointing at where the pixel WAS; ours is
     * (current - previous) and AMD negates internally, so the sign stays +1 here and the difference
     * lives in ONE table row rather than in a minus sign at every call site. */
    c.space = IW4X32_MVEC_UV;
    break;
  case IW4X32_UPSCALE_DLSS:
  case IW4X32_UPSCALE_XESS:
    /* NVIDIA (and Intel, whose API mirrors it): "motion vectors must be provided in NDC space", x
     * and y each spanning the viewport, pointing from the CURRENT position to the PREVIOUS one.
     * NDC spans -1..1 where UV spans 0..1, hence the scale of 2. */
    c.space = IW4X32_MVEC_NDC;
    c.sign = -1;
    c.scale = 2.0f;
    break;
  default:
    break;
  }

  return c;
}

// Returns the specific format identifier for the MVector format.
int iw4x32_mvec_format(void)
{
  return IW4X32_MVEC_FORMAT_R16G16_FLOAT_UV;
}

/* --------------------------------------------------------------------------- half-float vectors
 * IEEE 754 binary16, round-to-nearest-even: the bits a R16G16_FLOAT texture holds. Written here
 * rather than pulled from a header because the checker has to read a vector back out of the bits a
 * texture would hold, and because the two ways this goes wrong are two of the cases it plants - a
 * vector beyond the half range must CLAMP (a wrapped one says "this pixel jumped back", and the
 * temporal pass believes it), and a NaN must stay a NaN (a NaN that reads as "no motion" hides a
 * broken bone transform instead of showing it). */
unsigned int iw4x32_f32_to_f16(float value)
{
  unsigned int bits;
  unsigned int sign, exponent, mantissa, half;
  int biased;

  memcpy(&bits, &value, sizeof(bits));
  sign = bits & 0x80000000u;
  exponent = (bits >> 23) & 0xFFu;
  mantissa = bits & 0x7FFFFFu;

  if (exponent == 0xFFu)
  {
    return mantissa ? ((sign >> 16) | 0x7E00u) /* NaN, quieted */
                    : ((sign >> 16) | 0x7C00u); /* Infinity */
  }

  biased = (int)exponent - 127 + 15; /* half's exponent starts at 15, float's at 127 */

  if (biased >= 0x1F)
  {
    return (sign >> 16) | 0x7C00u; /* out of range: Infinity (the vector path clamps before this) */
  }

  if (biased <= 0)
  {
    int shift;
    unsigned int m;

    if (biased < -10)
    {
      return sign >> 16; /* smaller than half can say: zero, with the sign kept */
    }

    /* Subnormal half: the implicit leading one has to be put back before the shift. */
    mantissa |= 0x800000u;
    shift = 14 - biased;
    m = mantissa >> shift;
    if (((mantissa >> (shift - 1)) & 1u) && ((m & 1u) || (mantissa & ((1u << (shift - 1)) - 1u))))
    {
      m += 1u; /* round to nearest, ties to even */
    }
    return (sign >> 16) | m;
  }

  half = (sign >> 16) | ((unsigned int)biased << 10) | (mantissa >> 13);

  /* Round to nearest, ties to even: guard bit 12 decides, and on a tie the kept low bit goes to even. */
  if (((mantissa >> 12) & 1u) && (((mantissa >> 11) & 1u) || (mantissa & 0x7FFu) || (half & 1u)))
  {
    half += 1u; /* a carry out of the mantissa lands in the exponent, which is what binary16 wants */
  }

  return half;
}

// Converts a 16-bit half-precision floating-point number to a 32-bit float representation.
float iw4x32_f16_to_f32(unsigned short half)
{
  unsigned int sign = (unsigned int)(half & 0x8000u) << 16;
  unsigned int exponent = ((unsigned int)half >> 10) & 0x1Fu;
  unsigned int mantissa = (unsigned int)half & 0x3FFu;
  unsigned int bits;
  float value;

  if (exponent == 0x1Fu)
  {
    bits = sign | 0x7F800000u | (mantissa << 13);
  }
  else if (exponent == 0)
  {
    if (mantissa == 0)
    {
      bits = sign;
    }
    else
    {
      /* Normalise the subnormal back up: shift the mantissa until the hidden bit appears. */
      int e = -1;
      do
      {
        e++;
        mantissa <<= 1;
      } while ((mantissa & 0x400u) == 0);
      mantissa &= 0x3FFu;
      bits = sign | ((unsigned int)(127 - 15 - e) << 23) | (mantissa << 13);
    }
  }
  else
  {
    bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
  }

  memcpy(&value, &bits, sizeof(value));
  return value;
}

// Clamps input coordinates and packs them into a single unsigned integer for representation.
unsigned int iw4x32_mvec_pack(float x, float y)
{
  /* Clamp, then convert. Half reaches 65504, which is far more screen than a frame - the point of
   * the clamp is that an unmoved pixel can never be reported as moving the other way. A vector that
   * overflows and wraps is the bad case the checker plants. */
  /* NaN keeps being NaN on purpose: iw4x32_clamp() answers its low bound for a NaN, which here would
   * turn "the renderer has no vector for this pixel" into "-65504", a plausible number that drags
   * the pixel across the screen and hides the broken bone transform that produced it. */
  x = x != x ? x : iw4x32_clamp(x, -IW4X32_MVEC_MAX, IW4X32_MVEC_MAX);
  y = y != y ? y : iw4x32_clamp(y, -IW4X32_MVEC_MAX, IW4X32_MVEC_MAX);

  return (iw4x32_f32_to_f16(x) << 16) | iw4x32_f32_to_f16(y);
}

// Unpacks a 32-bit integer into two 32-bit floats by treating the upper and lower 16 bits as half-precision floats.
void iw4x32_mvec_unpack(unsigned int packed, float out[2])
{
  out[0] = iw4x32_f16_to_f32((unsigned short)((packed >> 16) & 0xFFFFu));
  out[1] = iw4x32_f16_to_f32((unsigned short)(packed & 0xFFFFu));
}

/* ------------------------------------------------------------------------------------ the math */

// Clamps a float value between a specified lower and upper bound.
float iw4x32_clamp(float value, float lo, float hi)
{
  if (!(value > lo)) /* also takes NaN, which any plain `value < lo` lets through */
  {
    return lo;
  }
  return value > hi ? hi : value;
}

/* Column-major 4x4, row r of column c at m[c * 4 + r], a point as p' = M * p. The engine's own
 * layout (matrix4 in src/Game); nothing here transposes it. */
static void iw4x32_mul_point(const float m[16], const float p[3], float out[4])
{
  out[0] = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
  out[1] = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
  out[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
  out[3] = m[3] * p[0] + m[7] * p[1] + m[11] * p[2] + m[15];
}

/* Clip -> framebuffer UV. Vulkan's NDC has y down where OpenGL's has y up; the renderer's projection
 * carries that flip (step 2 builds it), so by the time a clip value lands here NDC y grows downward
 * through the viewport and this is the one mapping that needs no second flip. */
static int iw4x32_clip_to_uv(const float clip[4], float uv[2])
{
  float inv;

  if (!(clip[3] > 0.0f))
  {
    /* On the camera plane, behind it, or a NaN out of a broken matrix: this point has no UV and
     * therefore no vector. Writing one anyway is how a frame drags half of the level with it. */
    return 0;
  }

  inv = 1.0f / clip[3];
  uv[0] = clip[0] * inv * 0.5f + 0.5f;
  uv[1] = clip[1] * inv * 0.5f + 0.5f;
  return 1;
}

/* One side of a vector: world -> camera -> clip -> framebuffer UV. */
static int iw4x32_view_to_uv(const float view[16], const float proj[16], const float world[3],
                             float uv[2])
{
  float cam_pt[4], clip[4];

  /* Two steps on purpose. Fusing view and proj into one matrix per frame is the obvious saving and
   * it is also what makes a previous-frame vector wrong after a fov or a lens change, because the
   * previous PROJ then never gets used at all. */
  iw4x32_mul_point(view, world, cam_pt);
  iw4x32_mul_point(proj, cam_pt, clip);

  return iw4x32_clip_to_uv(clip, uv);
}

// Calculates the current and previous UV coordinates for a given world point using camera parameters.
int iw4x32_upscale_point_uv(const struct iw4x32_upscale_camera* cam, const float world[3],
                            float cur[2], float prev[2])
{
  if (!iw4x32_view_to_uv(cam->view, cam->proj, world, cur))
  {
    return 0;
  }

  return iw4x32_view_to_uv(cam->prev_view, cam->prev_proj, world, prev);
}

// Calculates a motion vector for a point by first getting its UV coordinates and then projecting those coordinates
// into the output vector.
int iw4x32_upscale_point_mvec(const struct iw4x32_upscale_camera* cam, const float world[3],
                              int mode, float out[2])
{
  float cur[2], prev[2];

  if (!iw4x32_upscale_point_uv(cam, world, cur, prev))
  {
    return 0;
  }

  iw4x32_upscale_put_mvec(cur, prev, mode, out);
  return 1;
}

// Calculates an output vector based on the difference between current and previous UV coordinates, scaled and
// signed by a mode-dependent convention.
void iw4x32_upscale_put_mvec(const float cur_uv[2], const float prev_uv[2], int mode, float out[2])
{
  struct iw4x32_mvec_convention c = iw4x32_upscale_mvec_convention(mode);
  float dx = cur_uv[0] - prev_uv[0];
  float dy = cur_uv[1] - prev_uv[1];

  /* NDC spans -1..1 across the viewport where UV spans 0..1, so the delta doubles. Both spaces keep
   * the same y direction here: the flip is already inside the projection (see iw4x32_clip_to_uv). */
  out[0] = dx * c.scale * (float)c.sign;
  out[1] = dy * c.scale * (float)c.sign;
}

// Calculates motion vectors by transforming current and previous world positions into UV coordinates.
int iw4x32_upscale_motion_mvec(const float world_now[3], const float world_prev[3],
                               const struct iw4x32_upscale_camera* cam, int mode, float out[2])
{
  float cur[2], prev[2];

  /* The point's OWN motion goes in through the previous world position rather than through the
   * previous view matrix: a hand that moved while the camera did not must show both, and the camera
   * half is already in the matrices. */
  if (!iw4x32_upscale_point_uv(cam, world_now, cur, prev))
  {
    return 0;
  }

  if (!iw4x32_view_to_uv(cam->prev_view, cam->prev_proj, world_prev, prev))
  {
    return 0; /* where it was is off-camera: no history for this pixel, so no vector */
  }

  iw4x32_upscale_put_mvec(cur, prev, mode, out);
  return 1;
}

/* The sequence needs no projection, and that is the point: a jitter stated in pixels of the internal
 * buffer is 2/W of NDC whatever the field of view says, so the two facts cannot drift apart. */
void iw4x32_jitter_pixels_to_ndc(float render_width, float render_height, const float pixels[2],
                                 float ndc[2])
{
  if (!(render_width > 0.0f) || !(render_height > 0.0f))
  {
    ndc[0] = 0.0f;
    ndc[1] = 0.0f;
    return;
  }

  ndc[0] = pixels[0] * (2.0f / render_width);
  ndc[1] = pixels[1] * (2.0f / render_height);
}

// Modifies the projection matrix coefficients based on the provided NDC coordinates to correctly apply jitter.
void iw4x32_jitter_apply(float proj[16], const float ndc[2])
{
  /* The projection's own w row says whether w = -z: m[11] is the coefficient of z in w (column 2,
   * row 3 of a column-major matrix), and it is -1 for the standard perspective projection and +1
   * for the flipped one some tools build. Read rather than assumed, because the sign is the
   * difference between a jitter that tracks the camera and one that fights it - and, as the round
   * trip in check_mvec.py measures, reading the wrong entry (m[14], the depth translation) makes the
   * frame shift by a factor of a quarter instead of by the jitter. */
  const float wz = proj[11] != 0.0f ? proj[11] : -1.0f;

  /* x_ndc = x_clip / w, and w = wz * z, so adding d to m[8] moves x_ndc by d / wz. Solving that for
   * the shift the caller asked for: d = ndc * wz (which is -ndc for the usual w = -z). */
  proj[8] += ndc[0] * wz;
  proj[9] += ndc[1] * wz;
}

// Calculates a low-discrepancy sequence value based on an index and a given base.
static float iw4x32_halton(unsigned int index, int base)
{
  float f = 1.0f, r = 0.0f;
  unsigned int i = index;

  /* The classic radical-inverse sequence: digits of the index in `base`, mirrored about the point.
   * Two bases (2 and 3) give a low-discrepancy set that never lands on the same sub-pixel twice in a
   * row, which is the property the temporal reconstruction spends its history on. */
  while (i > 0u)
  {
    f /= (float)base;
    r += f * (float)(i % (unsigned int)base);
    i /= (unsigned int)base;
  }

  return r;
}

// Calculates jitter offsets for subsequent frames, ensuring the first frame has zero offset.
void iw4x32_jitter_sequence(unsigned int frame_index, int samples, float jitter[2])
{
  unsigned int n;
  int i;

  if (samples < 1)
  {
    samples = 1;
  }

  /* Frame 0 is the frame that has no history, so it is not jittered at all: the first reconstructed
   * frame then matches the stock frame pixel for pixel, which is the case a screenshot compare sees
   * and the one that must not be a surprise. */
  if (frame_index == 0u)
  {
    jitter[0] = 0.0f;
    jitter[1] = 0.0f;
    return;
  }

  n = (frame_index - 1u) % (unsigned int)samples + 1u;

  jitter[0] = (iw4x32_halton(n, 2) - 0.5f) * 2.0f * IW4X32_JITTER_MAX_PIXELS;
  jitter[1] = (iw4x32_halton(n, 3) - 0.5f) * 2.0f * IW4X32_JITTER_MAX_PIXELS;

  for (i = 0; i < 2; ++i)
  {
    jitter[i] = iw4x32_clamp(jitter[i], -IW4X32_JITTER_MAX_PIXELS, IW4X32_JITTER_MAX_PIXELS);
  }
}

// Calculates the mip bias using the base-2 logarithm of the render dimension divided by the display dimension.
float iw4x32_mip_bias(float render_dimension, float display_dimension)
{
  if (!(render_dimension > 0.0f) || !(display_dimension > 0.0f))
  {
    return 0.0f; /* nothing to say about a size that does not exist */
  }

  return log2f(render_dimension / display_dimension);
}

// Calculates a reactive mask value based on whether a scope is active or if particles are present.
float iw4x32_reactive_mask_for(int tagged_particle, int tagged_scope, float own_alpha)
{
  float mask;

  /* A scope, a flashbang white-out or any other screen-space overlay: it has no surface, no depth
   * and no motion, and it changes completely from frame to frame. Full reactive. */
  if (tagged_scope)
  {
    return 1.0f;
  }

  if (!tagged_particle)
  {
    return 0.0f;
  }

  /* Particles, in two flavours. An additive one (fire, a muzzle flash, a spark) draws nothing you
   * could blend a history against - it is light, not surface - so it is fully reactive. An
   * alpha-blended one (smoke, dust, fog cards) IS a surface claim, and the more opaque it is the
   * more of the history it should keep: 1 - alpha/2, so a wall of smoke keeps half and a wisp takes
   * nearly all of the new frame.
   *
   * NO VISIBILITY ADVANTAGE (owner rule): the mask only changes how fast a pixel forgets, and a
   * reactive pixel is answered MORE by the current frame - which is the stock, un-upscaled look.
   * Nothing here may make smoke or fog thinner than that; iw4x32_reactive_opaque_ok() is the guard
   * that says so, and the checker plants the version that dims an overlay to "hide" the artifacts. */
  mask = iw4x32_clamp(1.0f - iw4x32_clamp(own_alpha, 0.0f, 1.0f) * 0.5f, 0.0f, 1.0f);

  return mask;
}

// Tells if an overlay is still at least as opaque after upscaling as in the stock game.
int iw4x32_reactive_opaque_ok(float stock_alpha, float upscaled_alpha)
{
  float stock = iw4x32_clamp(stock_alpha, 0.0f, 1.0f);
  float shown = iw4x32_clamp(upscaled_alpha, 0.0f, 1.0f);

  /* A tolerance of one 8-bit step: the blend is float and the framebuffer is not. Anything past it
   * is the overlay showing through LESS than it did, and that is a gameplay change, not quality. */
  return shown + (1.0f / 255.0f) >= stock;
}

/* --------------------------------------------------------------------------------- the probe */

#ifdef IW4X32_UPSCALE_WIN32
/* One question to the loader: is this DLL sitting where we can see it. Read-only - nothing here ever
 * loads an upscaler because a probe asks; SceneUpscale's frame path does that when the mode is chosen, and
 * even then a missing DLL is a fallback, not a crash. */
static int iw4x32_dll_present(const char* const* names, int count)
{
  int i;

  for (i = 0; i < count; ++i)
  {
    /* Search order is the loader's own (the game's folder first, then the system): we ask for no
     * special favour from an upscaler we do not ship, and 0 compiles on every SDK this tree builds
     * with, unlike the LOAD_LIBRARY_SEARCH_* flags of a newer one. */
    HMODULE found = LoadLibraryExA(names[i], NULL, 0);
    if (found)
    {
      FreeLibrary(found); /* the question was "can it load", and nothing of it is needed here */
      return 1;
    }
  }

  return 0;
}
#else
// Always returns zero because the host test build lacks a Win32 loader.
static int iw4x32_dll_present(const char* const* names, int count)
{
  /* The host test build has no Win32 loader, so the answer is always "not present" - and that is
   * reported as what it is by iw4x32_probe_env, never as a statement about the player's machine. */
  (void)names;
  (void)count;
  return 0;
}
#endif

/* The mode's own words for "what is missing", in the order a player can act on them: first the frame,
 * then the vectors, then the depth, then the vendor's runtime. WHAT IS ASKED is the bound buffers - a
 * flag is a renderer PROMISING it draws vectors, a buffer is it handing some memory over, and an
 * upscaler reads memory. WHAT THE LINE SAYS depends on the flag, because "the renderer has no scene"
 * and "the renderer has a scene and bound none of it" are two different things for the person reading
 * the console to fix, and only one sentence per missing input fits in a log. */
static const char* iw4x32_missing_input(int mode)
{
  const int temporal = iw4x32_upscale_rows[mode].temporal;

  if (!iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_COLOUR))
  {
    return iw4x32_scene_colour
               ? "the renderer says it draws an internal scene but bound no colour buffer of it for an "
                 "upscaler to read"
               : "the renderer draws no scene of its own yet (step 1 is the device), so there is no "
                 "internal frame to resolve";
  }

  if (temporal && !iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_MOTION))
  {
    return iw4x32_scene_motion
               ? "the scene pass writes motion vectors but bound no buffer of them: colour and depth "
                 "are the frame, vectors somewhere else are not"
               : "no motion vector buffer: the scene pass does not write one";
  }

  if (temporal && !iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_DEPTH))
  {
    return iw4x32_scene_depth
               ? "the scene pass has depth but bound no buffer of it: disocclusion would be a guess"
               : "no depth buffer for the internal frame";
  }

  /* The reactive mask is wanted but not required: without it a temporal pass still has colour, depth
   * and vectors, and particles blend on the generic rule. It costs a line in the status. */
  return NULL;
}

/* Whose pass reconstructs the frame, in the one sentence the log and the status share. */
static const char* iw4x32_resolve_words(int resolve)
{
  switch (resolve)
  {
  case IW4X32_UPSCALE_PASS_OURS:
    return "reconstructed by our own pass";
  case IW4X32_UPSCALE_PASS_VENDOR:
    return "reconstructed by the vendor's runtime";
  default:
    /* The sentence that keeps "available" from being read as "upscaling": what the player will
     * actually see is the scene at its size, stretched to the screen. */
    return "nothing reconstructs it in this build: the scene is drawn at its size and stretched";
  }
}

// Determines the availability and configuration details for a specific upscaling mode.
struct iw4x32_upscale_caps iw4x32_upscale_probe(int mode)
{
  struct iw4x32_upscale_caps caps;
  const struct iw4x32_upscale_row* row;
  const char* missing;

  memset(&caps, 0, sizeof(caps));
  caps.mode = mode;
  caps.fallback = "off";
  caps.why = "no such upscaler";
  caps.resolve = IW4X32_UPSCALE_PASS_NONE;
  caps.resolves = iw4x32_resolve_words(IW4X32_UPSCALE_PASS_NONE);

  if (mode < 0 || mode >= IW4X32_UPSCALE_MODE_COUNT)
  {
    return caps;
  }

  row = &iw4x32_upscale_rows[mode];
  caps.tested = row->tested;
  caps.fallback = row->fallback;

  if (mode == IW4X32_UPSCALE_OFF)
  {
    caps.available = 1;
    caps.why = "";
    caps.resolve = iw4x32_upscale_pass_source(mode);
    caps.resolves = iw4x32_resolve_words(caps.resolve);
    return caps;
  }

  /* The inputs, both ways, before anything else: a player who asks for dlss on a renderer that has no
   * scene reads the sentence that is true for them, not one about NVIDIA. */
  missing = iw4x32_missing_input(mode);
  if (missing)
  {
    caps.available = 0;
    caps.why = missing;
    return caps;
  }

  switch (mode)
  {
  case IW4X32_UPSCALE_DLSS:
  {
    /* NVIDIA's runtime, met by name (upscale_streamline.c). Three answers and not one: nothing
     * NVIDIA here, the DLSS library present with nothing to drive it, and a runtime that does not
     * export what a super-resolution path needs, are three different things a player can fix - so
     * they are three different sentences, taken from the probe rather than written here. */
    struct iw4x32_sl_probe sl = iw4x32_sl_probe();

    if (sl.state != IW4X32_SL_DISCOVERED)
    {
      caps.available = 0;
      caps.why = sl.why;
      return caps;
    }

    /* A runtime that answered and exports what we need IS the reconstruction: recorded, so the next
     * question - iw4x32_upscale_pass_source() - answers VENDOR without asking the loader twice. */
    iw4x32_upscale_register_pass(mode, IW4X32_UPSCALE_PASS_VENDOR);
    break;
  }
  case IW4X32_UPSCALE_XESS:
    if (!iw4x32_dll_present(iw4x32_xess_dlls, 2))
    {
      caps.available = 0;
      caps.why = "no Intel XeSS runtime (libxess.dll) found on this machine";
      return caps;
    }
    iw4x32_upscale_register_pass(mode, IW4X32_UPSCALE_PASS_VENDOR);
    break;
  default:
    break;
  }

  caps.available = 1;
  caps.why = "";
  caps.resolve = iw4x32_upscale_pass_source(mode);
  caps.resolves = iw4x32_resolve_words(caps.resolve);
  return caps;
}

// Determines and formats a status message about the upscaling mode used by the application.
void iw4x32_upscale_status(int asked_mode, char* out, int out_size)
{
  struct iw4x32_upscale_caps caps = iw4x32_upscale_probe(asked_mode);
  const char* asked_why = caps.why; /* the sentence about the mode the player chose, not the last
                                     * stop of the fallback chain */
  int in_use = asked_mode;
  int steps = 0;

  if (!out || out_size <= 0)
  {
    return;
  }

  out[0] = 0;

  /* Follow the fallback chain to the mode that really runs, and count the stops so a chain that goes
   * nowhere is visible instead of silent. Every step is a mode that was asked for and could not run. */
  while (!caps.available && steps < IW4X32_UPSCALE_MODE_COUNT)
  {
    int next = 0;
    for (next = 0; next < IW4X32_UPSCALE_MODE_COUNT; ++next)
    {
      if (strcmp(iw4x32_upscale_mode_names[next], caps.fallback) == 0)
      {
        break;
      }
    }
    if (next >= IW4X32_UPSCALE_MODE_COUNT || next == in_use)
    {
      break; /* a fallback that names nothing, or a loop: stop where we are rather than spin */
    }
    in_use = next;
    caps = iw4x32_upscale_probe(in_use);
    steps++;
  }

  if (!caps.available)
  {
    snprintf(out, (size_t)out_size, "%s: r_upscaler %s unavailable here (%s) - drawing native",
             IW4X32_UPSCALE_MARKER, iw4x32_upscale_mode_name(asked_mode), caps.why);
    return;
  }

  if (in_use == asked_mode)
  {
    struct iw4x32_upscale_bound bound;

    iw4x32_upscale_inputs_bound(&bound);

    if (asked_mode == IW4X32_UPSCALE_OFF)
    {
      snprintf(out, (size_t)out_size, "%s: r_upscaler off: the scene is drawn at the screen's size; %s",
               IW4X32_UPSCALE_MARKER, iw4x32_resolve_words(caps.resolve));
      return;
    }

    /* Three claims in one line, because a reader who gets one of them will read the other two into it:
     * what is WIRED (and at what size, so a 0.67 that silently became 1.0 is visible), whether it has
     * EVER RUN on this project's hardware, and who reconstructs the frame. "Available" and "has ever
     * run here" are separate claims, and on hardware that is an AMD card the second is what a reader of
     * this log most needs: a DLSS or XeSS mode can answer available on a machine it has never once been
     * run on, and the line must not let anyone read that as tested. */
    snprintf(out, (size_t)out_size,
             "%s: r_upscaler %s inputs wired at %ux%u on %s%s%s; %s",
             IW4X32_UPSCALE_MARKER, iw4x32_upscale_mode_name(asked_mode), bound.width, bound.height,
             iw4x32_probe_env,
             iw4x32_upscale_rows[asked_mode].tested
                 ? "" : " (built, probed, and never run on this hardware)",
             iw4x32_scene_reactive && bound.present[IW4X32_UPSCALE_REACTIVE]
                 ? "" : " (no reactive mask: particles blend on the generic rule)",
             caps.resolves);
    return;
  }

  /* The honest sentence: what you asked for, what it fell back to, and why - the fallback chain is
   * walked to its end above, so this never blames the last mode in the chain for the first one. */
  snprintf(out, (size_t)out_size, "%s: r_upscaler %s is not available here (%s), drawing %s instead; %s",
           IW4X32_UPSCALE_MARKER, iw4x32_upscale_mode_name(asked_mode), asked_why,
           iw4x32_upscale_mode_name(in_use), caps.resolves);
}

/* ---------------------------------------------------------------------------- the frame generators
 * The generator's own table, in the shape iw4x32_upscale_rows above already uses, because the two
 * questions a reader has about a generator are the two this table answers: what has to be true before
 * it can run (`needs`), and whether it has EVER put a frame on this project's test hardware
 * (`tested`). For `mvfg` that answer is 0, and the reason is the line below it rather than a quiet
 * green: the seven compute passes are built and the probe runs them on llvmpipe with no window
 * (iw4x32/vkrender/tools/check_mvfg.py), and the renderer that would hand them a frame of the game
 * does not have one of its own yet. `per_render` is the latency promise in one digit: 2 means a
 * generated frame waits at most one rendered frame, which is what task item 4 of the frame-generation
 * task holds the shipping ratio to. Nothing in this file counts up to IW4X32_MVFG_MOST: 3x and up
 * wait longer than one rendered frame, so they are not offered by a setting whose promise is the one
 * frame. */
struct iw4x32_framegen_row
{
  int per_render;
  int tested;
  const char* needs;
};

static const struct iw4x32_framegen_row iw4x32_framegen_rows[IW4X32_FRAMEGEN_COUNT] = {
    /* off  */ {1, 1, "nothing"},
    /* mvfg */ {2, 0, "the Vulkan renderer's own frames, two of each of its picture, depth and motion-vector targets"}
};

/* The renderer's own two answers (upscale.h). Both start at 0, which is what step 1 of the x64
 * renderer means: no Vulkan swap chain of ours showing the game, one target of each kind at most. A
 * generator asked for on top of that is refused by name below, and the player keeps the frames the
 * game drew. */
static int iw4x32_framegen_vulkan;
static int iw4x32_framegen_two_targets;

/* Said in the DLL's bytes, so check_upscale.py can find the frame generator's line the same way it
 * finds the upscaler's: one marker, one sentence, reachable from the status call. */
#define IW4X32_FRAMEGEN_MARKER "IW4x32-framegen"

// Sets two boolean flags based on the input integer arguments.
void iw4x32_framegen_scene(int vulkan, int two_scene_targets_of_each)
{
  iw4x32_framegen_vulkan = vulkan ? 1 : 0;
  iw4x32_framegen_two_targets = two_scene_targets_of_each ? 1 : 0;
}

// Returns the name of a frame generation method, providing a default name if the input index is out of bounds.
const char* iw4x32_framegen_name(int which)
{
  if (which < 0 || which >= IW4X32_FRAMEGEN_COUNT)
  {
    return iw4x32_framegen_names[IW4X32_FRAMEGEN_OFF];
  }

  return iw4x32_framegen_names[which];
}

// Returns the index of a frame generation name string, or -1 if the name is null or not found.
int iw4x32_framegen_index(const char* name)
{
  int i;

  if (!name)
  {
    return -1;
  }

  for (i = 0; i < IW4X32_FRAMEGEN_COUNT; ++i)
  {
    if (strcmp(name, iw4x32_framegen_names[i]) == 0)
    {
      return i;
    }
  }

  return -1;
}

// Retrieves the per-render value for a specified frame generation index, returning a default if the index is out of
// bounds.
int iw4x32_framegen_per_render(int which)
{
  if (which < 0 || which >= IW4X32_FRAMEGEN_COUNT)
  {
    return iw4x32_framegen_rows[IW4X32_FRAMEGEN_OFF].per_render;
  }

  return iw4x32_framegen_rows[which].per_render;
}

// Checks if frame generation can run by verifying input parameters like the renderer backend and target count.
int iw4x32_framegen_can_run(int which, const char** why)
{
  if (why)
  {
    *why = NULL;
  }

  if (which < 0 || which >= IW4X32_FRAMEGEN_COUNT)
  {
    if (why)
    {
      *why = "no such frame generator";
    }
    return 0;
  }

  if (which == IW4X32_FRAMEGEN_OFF)
  {
    return 1; /* there is nothing to run */
  }

  /* Three things, asked in the order that names the one a player could act on. mvfg is Vulkan
   * compute, so a d3d9 start has no queue to record it on and no swap chain of ours to present to -
   * and this is the answer `+set r_backend d3d9` gets, whichever way the other two go. */
  if (!iw4x32_framegen_vulkan)
  {
    if (why)
    {
      *why = "the frames on screen are not the Vulkan renderer's - r_backend vulkan is the other answer";
    }
    return 0;
  }

  /* IW4x-32 (mvfg p2): the three inputs are read from the answer above, not from iw4x32_upscale_
   * inputs_bound. The pair IS the generator's picture, depth and motion vectors - VkImageViews on
   * the device it records on (mvfg_vk.h's slot contract) - while inputs_bound answers for CPU pixel
   * memory a renderer has BOUND, which is the 32-bit line's door. An x64 frame has nothing behind
   * that door and mvfg has everything behind this one. */
  if (!iw4x32_framegen_two_targets)
  {
    if (why)
    {
      *why = "one scene target of each kind: the generator reads a frame PAIR";
    }
    return 0;
  }

  return 1;
}

// Formats a status string describing the frame generation setting based on the provided integer input.
void iw4x32_framegen_status(int asked, char* out, int out_size)
{
  const char* why = NULL;

  if (!out || out_size <= 0)
  {
    return;
  }

  out[0] = 0;

  /* Out of range is not `off` in disguise: the setting side (SceneUpscale::FrameGenMode) already reads an
   * unknown word as `off`, so a number that reaches here came from somewhere else, and the line says
   * what it did not name rather than printing "off cannot run here". */
  if (asked < 0 || asked >= IW4X32_FRAMEGEN_COUNT)
  {
    snprintf(out, (size_t)out_size,
             "%s: r_framegen names no generator this build has: every frame on screen is one the game rendered",
             IW4X32_FRAMEGEN_MARKER);
    return;
  }

  if (asked == IW4X32_FRAMEGEN_OFF)
  {
    snprintf(out, (size_t)out_size, "%s: r_framegen off: every frame on screen is one the game rendered",
             IW4X32_FRAMEGEN_MARKER);
    return;
  }

  if (!iw4x32_framegen_can_run(asked, &why))
  {
    /* The player asked for generated frames and is not getting them. Say so, say why, and say what
     * they get instead - the same three-part sentence iw4x32_upscale_status() makes for a mode that
     * cannot run, for the same reason: a silent fallback reads like a feature that worked. */
    snprintf(out, (size_t)out_size, "%s: r_framegen %s cannot run here (%s) - showing every rendered frame as it is",
             IW4X32_FRAMEGEN_MARKER, iw4x32_framegen_name(asked), why ? why : "nothing more to say");
    return;
  }

  snprintf(out, (size_t)out_size,
           "%s: r_framegen %s: %d presented frames per rendered one, the UI drawn after generation on every one%s",
           IW4X32_FRAMEGEN_MARKER, iw4x32_framegen_name(asked), iw4x32_framegen_per_render(asked),
           iw4x32_framegen_rows[asked].tested ? "" : " (built, probed, and never run on this hardware)");
}
