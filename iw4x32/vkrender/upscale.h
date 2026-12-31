/* IW4x-32: upscale.h - what every temporal upscaler is handed, written down once.
 *
 * FSR 2, FSR 3, DLSS (through NVIDIA's own Streamline DLLs) and XeSS all want the SAME frame data:
 * a colour buffer rendered at less than display size, the depth of that buffer, a per-pixel motion
 * vector, the sub-pixel camera jitter that was applied to the projection while it was rendered, the
 * exposure the colour buffer was authored at, and a mask of the pixels that change without moving
 * (particles, smoke, a scope's edge). They disagree about the UNITS of that data - AMD reads motion
 * vectors in framebuffer UV, NVIDIA and Intel read them in clip/NDC space - and about nothing else
 * that we control. So this header holds our one definition of the inputs plus the table that answers
 * each backend's units, and the renderer produces the inputs once.
 *
 * It is deliberately not a "call the upscaler" API on its own: an upscaler with no scene pass behind
 * it is a settings screen. The rule of this file is that everything in it is either (a) math a check
 * can run without a GPU (the jitter sequence, the projection, the vector encode) or (b) a claim about
 * a backend that is answered by probing at run time, never assumed. iw4x32/vkrender/tools/check_mvec.py
 * runs (a) on this tree and reads (b) out of the built DLL.
 *
 */
#ifndef IW4X32_UPSCALE_H
#define IW4X32_UPSCALE_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The answers of r_upscaler, IN THIS ORDER. src/Components/Modules/SceneUpscale.cpp spells the same words
 * twice - in its CVAR_SPECS row ("r_upscaler off|bilinear|... off") and in SceneUpscale::Upscalers[] - and
 * check_mvec.py's `modes` gate compares all three lists, so a mode can be added but cannot quietly
 * mean two different things in two places. The default stays "off": every mode here must cost nothing
 * and change nothing until a player asks for it. */
#define IW4X32_UPSCALE_MODE_COUNT 7

static const char* const iw4x32_upscale_mode_names[IW4X32_UPSCALE_MODE_COUNT] =
    {"off", "bilinear", "fsr1", "fsr2", "fsr3", "dlss", "xess"};

enum iw4x32_upscale_mode
{
  IW4X32_UPSCALE_OFF = 0,      /* native resolution, no extra pass */
  IW4X32_UPSCALE_BILINEAR = 1, /* spatial: no inputs but the colour buffer */
  IW4X32_UPSCALE_FSR1 = 2,     /* spatial: EASU + RCAS, AMD's MIT code */
  IW4X32_UPSCALE_FSR2 = 3,     /* temporal: the whole input set below */
  IW4X32_UPSCALE_FSR3 = 4,     /* FSR 2's upscaler plus frame generation */
  IW4X32_UPSCALE_DLSS = 5,     /* through Streamline: NVIDIA's own DLLs, loaded at run time */
  IW4X32_UPSCALE_XESS = 6      /* Intel: licence verdict in reference/upscaler_licences.json */
};

/* Temporal means "it remembers the last frame". Anything in this table is handed the inputs below,
 * and only these modes may ask for them: charging a player for a depth or motion buffer nothing
 * reads is exactly what "costs nothing when off" rules out. */
int iw4x32_upscale_is_temporal(int mode);

#define IW4X32_MVEC_UV  0
#define IW4X32_MVEC_NDC 1

/* Where one backend wants its motion vectors, and with which sign. The two answers are what the
 * vendors document: AMD's FSR 2 takes the vector in framebuffer UV (a point that moved 0.01 of the
 * screen to the right carries x = 0.01), NVIDIA's DLSS and Intel's XeSS take it in normalized device
 * coordinates, x and y each spanning the viewport (-1..1). `sign` is +1 for "current minus previous"
 * and -1 for "previous minus current": handing AMD a DLSS-signed vector is an error per frame that
 * walks in one direction, and it is the easiest way to make a temporal upscaler smear. */
struct iw4x32_mvec_convention
{
  int space; /* IW4X32_MVEC_UV or IW4X32_MVEC_NDC */
  int sign;  /* +1 or -1, applied to (current - previous) */
  float scale;
};

struct iw4x32_mvec_convention iw4x32_upscale_mvec_convention(int mode);

/* The name of a mode, "off" for anything out of range: the word the console line and the config
 * file use, from the same table as the numbers. */
const char* iw4x32_upscale_mode_name(int mode);

/* ------------------------------------------------------------------------- the frame generator (r_framegen)
 * An upscaler fills the pixels of a frame; a frame generator fills the gap BETWEEN two of them. They
 * are two settings rather than one value of the same setting because they need different data and
 * fail differently: the worst an upscaler can do is a soft frame, while a generator that is handed a
 * frame pair it should not have joined shows the player a moment that never happened - across a
 * camera cut, a map load or a killcam. Keeping them apart is also what lets `r_upscaler fsr1` (which
 * needs nothing but the picture) run without ever making the player pay for motion vectors.
 *
 * `mvfg` is the generator every card can run: our own Vulkan compute passes, ported from larp
 * (github.com/gamingwithhomie/larp, GPL-3.0-or-later), needing no vendor's runtime - so the test
 * host's RX 570 gets frame generation on the same day `fsr3`'s and DLSS's remain vendor-gated.
 * The module is src/post/mvfg_vk.h, which says what it reads and in which layout; this table is only
 * the setting's side of the same list.
 *
 * The default is `off`, and it is the whole first value rather than a flag on another setting: a
 * presented frame the game did not render has to be something the player asks for. */
#define IW4X32_FRAMEGEN_COUNT 2

static const char* const iw4x32_framegen_names[IW4X32_FRAMEGEN_COUNT] = {"off", "mvfg"};

enum iw4x32_framegen
{
  IW4X32_FRAMEGEN_OFF = 0,  /* one presented frame per rendered one: what the game always did */
  IW4X32_FRAMEGEN_MVFG = 1  /* ours: one generated frame between every two rendered ones */
};

/* The name of a generator, "off" for anything out of range, and the number a name means (-1 when the
 * table does not carry it). One list, so the dvar's value list, SceneUpscale::FrameGenerators[] and this
 * table cannot mean three different things in a player's config file - the same trick as the modes
 * above, and tied the same way: a static_assert in src/Components/Modules/SceneUpscale.cpp compares the
 * two enums at compile time. */
const char* iw4x32_framegen_name(int which);
int iw4x32_framegen_index(const char* name);

/* Presented frames per rendered one: 2 for `mvfg` (the ratio this ships - one generated frame between
 * every two rendered), 1 for a generator that generates nothing. It is a number and not a comment
 * because it is the latency promise in one digit: at 2x a generated frame waits at most one rendered
 * frame, and every ratio above that waits longer than one, which is what task item 4 rules out. */
int iw4x32_framegen_per_render(int which);

/* What the renderer says about itself for the generator's sake, set by the renderer and by nobody
 * else: whether the frames on screen are the Vulkan renderer's (`vulkan`; a d3d9 start answers 0 and
 * no generator can run on it, whatever else is bound) and whether it owns TWO of each scene target,
 * which is the slot model iw4x32_mvfg_vk_inputs() needs - one being drawn while one is being shown.
 * Both default to 0 because step 1 of the renderer draws nothing: the honest answer about a frame
 * generator that has no frames is "no", printed as the thing that is missing. */
void iw4x32_framegen_scene(int vulkan, int two_scene_targets_of_each);

/* 1 when the generator can really run here, and the first thing that stops it when it cannot, in
 * words. Asked of the same bound inputs the upscaler probe asks (iw4x32_upscale_inputs_bound), so the
 * answer is about the frame this renderer has and not about the setting the player typed. */
int iw4x32_framegen_can_run(int which, const char** why);

/* One line for the console, in the same shape as iw4x32_upscale_status(): what was asked, whether it
 * runs, what the player sees when it does not. Never silent about the third one. */
void iw4x32_framegen_status(int asked, char* out, int out_size);

/* Clamp with NaN handled: a plain `if (v < lo)` lets a NaN through untouched, and a NaN that reaches
 * a projection takes the whole draw with it. Every range in this file goes through here. */
float iw4x32_clamp(float value, float lo, float hi);

/* --------------------------------------------------------------------------------- the frame inputs
 * One struct, filled by the renderer every frame, read by the backend. A field a renderer cannot
 * fill says so in its `valid` flag rather than lying with zeroes: a motion vector buffer that is all
 * zeroes tells the upscaler "nothing moved", which it believes, and the frame ghosts. The flags are
 * why this is not a bag of pointers.
 *
 * Sizes: `render_*` is the internal buffer the colour and the vectors were made at, `display_*` the
 * size the swap chain and the HUD are at. jitter is in INTERNAL pixels (it is applied to the
 * projection of the internal buffer), and it is the camera jitter only - an object's own motion
 * belongs in the vectors, never in the jitter. */
struct iw4x32_upscale_frame
{
  unsigned int render_width;
  unsigned int render_height;
  unsigned int display_width;
  unsigned int display_height;

  float jitter_x, jitter_y;           /* this frame, internal pixels */
  float prev_jitter_x, prev_jitter_y; /* the frame before, same units: the vectors must cancel it */
  float mip_bias;                     /* negative: iw4x32_mip_bias() below */
  float exposure;                     /* EV100 of the colour buffer; 0 = authored as-is */
  int exposure_valid;

  const void* colour;   /* render_width x render_height */
  const void* depth;    /* same size; the DEPTH of the internal frame, not of the display frame */
  const void* motion;   /* same size; iw4x32_mvec_format() */
  const void* reactive; /* same size; one float per pixel, see iw4x32_reactive_mask_for() */

  int depth_valid;
  int motion_valid;
  int reactive_valid;

  /* The frame index of THIS frame and of the one the vectors point back to. A map change, a respawn
   * or a load leaves `prev_frame` behind and every vector in the buffer is then a lie: the backend
   * has to be told to drop its history rather than accumulate a smear. `history_valid` says it; a
   * renderer that forgets is the classic "ghosting after a level load" bug. */
  unsigned int frame_index;
  unsigned int prev_frame_index;
  int history_valid;
};

/* What `motion` points at. One format inside the renderer (R16G16 half-float, UV units), converted
 * per backend on the way out: converting on the way in would mean keeping three vector buffers. */
#define IW4X32_MVEC_FORMAT_R16G16_FLOAT_UV 0
int iw4x32_mvec_format(void);

/* The largest value the storage can carry, and what iw4x32_mvec_pack() clamps to. Half-float tops out
 * at 65504, which is far more screen than any frame: the clamp exists so that an overflowed vector
 * can never read as a pixel that moved the OTHER way. */
#define IW4X32_MVEC_MAX 65504.0f

/* Half-float pair, the bits a texture of that format holds. Kept here because the checker has to
 * read the same bits the GPU does, and because a motion vector has to be able to say "this pixel
 * crossed the whole screen" - the range cap in iw4x32_mvec_pack() is what makes the format honest
 * instead of silently wrapping at 65504/2048. */
unsigned int iw4x32_mvec_pack(float x, float y);
void iw4x32_mvec_unpack(unsigned int packed, float out[2]);

/* The halves themselves, IEEE 754 binary16 with the round-to-nearest-even tie a GPU uses. Public
 * because a CPU-side pass that writes vectors (a UI layer with no shader of its own, or the checker
 * driving this file directly) needs to write the same bits the sampling hardware reads. */
unsigned int iw4x32_f32_to_f16(float value);
float iw4x32_f16_to_f32(unsigned short half);

/* -------------------------------------------------------------------- the math a check can run now
 * All of it is host-side arithmetic on the renderer's own matrices: no GPU, no Vulkan device, no
 * game. It is the part that can be WRONG in a way no single screenshot shows - a vector with the
 * wrong sign still gives you a picture, it just smears when you turn - which is why check_mvec.py
 * drives it through known camera moves and compares an independent Python answer with this one.
 *
 * Matrices are the engine's: column-major 4x4, row r of column c at m[c * 4 + r], a point multiplied
 * as p' = M * p. `view` is world -> camera, `proj` is camera -> clip with the jitter already inside
 * it (the renderer applies the jitter to the projection, not to the vertices). */
struct iw4x32_upscale_camera
{
  float view[16];        /* world -> camera, THIS frame */
  float proj[16];        /* camera -> clip, THIS frame */
  float prev_view[16];   /* world -> camera, the frame before */
  float prev_proj[16];   /* camera -> clip, the frame before, its jitter inside it */
};

/* Framebuffer UV of a world point, this frame and the frame before, perspective divide done.
 * Returns 0 when either side is behind the camera (w <= 0): the point has no vector then, and the
 * renderer must not write one - an unchecked divide answers a wrapped value that looks plausible and
 * drags half the frame with it. */
int iw4x32_upscale_point_uv(const struct iw4x32_upscale_camera* cam, const float world[3],
                            float cur[2], float prev[2]);

/* The motion vector of one world point in the units `mode` wants, from the same camera (so a static
 * world and a moving camera: the camera's own motion is the vector). */
int iw4x32_upscale_point_mvec(const struct iw4x32_upscale_camera* cam, const float world[3],
                              int mode, float out[2]);

/* A moving object's vector at a point on it: where that point is in the world NOW and where it was
 * LAST frame. Skinned and rotating geometry cannot come from the camera matrices alone - the bone
 * transform of the previous frame is the only record of where the hand was. */
int iw4x32_upscale_motion_mvec(const float world_now[3], const float world_prev[3],
                               const struct iw4x32_upscale_camera* cam, int mode, float out[2]);

/* The last step of both of the above, on its own because it is the step a renderer can get wrong
 * while its matrices are fine: given the two UVs of one point, hand out the vector in the units
 * `mode` wants. Splitting it out is what lets a check feed a known pair through the conversion table
 * without building a camera to make it. */
void iw4x32_upscale_put_mvec(const float cur_uv[2], const float prev_uv[2], int mode, float out[2]);

/* Jitter, from pixels of the INTERNAL buffer to the clip-space offset the projection carries. One
 * pixel of a buffer W pixels wide is 2/W of NDC - the field of view cancels, because the jitter is
 * stated in the pixels of that buffer and not in the world. Sizes of 0 answer a jitter of zero: a
 * guessed one shifts the frame in a direction nobody asked for, and the upscaler then reconstructs
 * toward it. */
void iw4x32_jitter_pixels_to_ndc(float render_width, float render_height, const float pixels[2],
                                 float ndc[2]);

/* Put the jitter INTO a projection, in the one place it can go so that it shifts the frame by the
 * same sub-pixel amount at every depth: the z column of the clip x/y rows. A constant added to the
 * translation instead (m[12], m[13]) shifts near pixels more than far ones, which looks like a lens
 * that breathes and makes every motion vector in the frame wrong by an amount that depends on where
 * the pixel is. Needs the usual perspective projection, the one with w = -z (m[14] = -1). */
void iw4x32_jitter_apply(float proj[16], const float ndc[2]);

/* The sub-pixel jitter sequence: Halton(2, 3) off the frame's own index, so consecutive frames land
 * on different sub-pixel positions and the temporal pass has samples to reconstruct from. Answered
 * in INTERNAL pixels and re-centred on zero so the camera does not drift by half a pixel. `samples`
 * is the length of the repeating sequence (8 is what the upscalers use, 16 at 4x). One full internal
 * pixel of jitter would shimmer; the cap here is what keeps that from being a shader bug. */
void iw4x32_jitter_sequence(unsigned int frame_index, int samples, float jitter[2]);

/* The largest jitter this file will hand out, in internal pixels - the cap the sentence above means,
 * in one place so the checker can read it instead of copying the number. */
#define IW4X32_JITTER_MAX_PIXELS 0.5f

/* The mip bias an internal buffer needs: sampling a 0.67-scaled scene at display size has to pull
 * mips DOWN or every texture loses a third of its resolution before the upscaler ever sees it. log2
 * of the ratio, so 0.67 gives about -0.66. The upscalers add their own bias on top; this is the part
 * that is ours, and it is negative whenever the internal buffer is smaller than the display. */
float iw4x32_mip_bias(float render_dimension, float display_dimension);

/* The reactive mask, in the words the backends agree on: 0 = this pixel is opaque and its motion is
 * real; 1 = it changes without moving (an additive particle, smoke, a scope overlay, a screen-space
 * effect), so the temporal blend should let the new frame in fast.
 *
 * NO VISIBILITY ADVANTAGE (owner rule, 2026-10-29 / 2026-11-29): a reactive pixel makes the upscaler
 * trust the CURRENT frame more, which can only make smoke, fog, flashbang and killstreak overlays
 * look more like the current frame, never less. Nothing here may dim them: the mask changes how fast
 * a pixel forgets, not how opaque a thing is. iw4x32_reactive_opaque_ok() is the guard the checker
 * runs - it refuses any answer that dims what the stock frame drew. */
float iw4x32_reactive_mask_for(int tagged_particle, int tagged_scope, float own_alpha);

/* The guard above as one question about a pair of alphas: is what the upscaled frame shows at least
 * as opaque as what the stock frame drew? Anything else is a visibility change and is refused. */
int iw4x32_reactive_opaque_ok(float stock_alpha, float upscaled_alpha);

/* ---------------------------------------------------------------------------------- the backends
 * What a backend can be used for RIGHT NOW on this machine, asked once, answered with a reason.
 * Nothing here assumes a vendor: FSR needs a compute queue, DLSS needs NVIDIA's Streamline DLLs and
 * an NVIDIA driver, XeSS needs Intel's own. A mode that is not available degrades to `fallback` and
 * logs one line naming what was missing - the player gets a frame either way, and the log says which.
 *
 * The DLSS path is BUILT BUT UNTESTED on this project's hardware (an RX 570): it compiles, it probes,
 * and on a machine with no NVIDIA driver it says so and falls back. Never report it as working. */
struct iw4x32_upscale_caps
{
  int mode;             /* the mode these answers are about */
  int available;        /* 1 = its inputs are bound as one frame and it runs on this machine. NOT a
                         * statement about what reconstructs the frame: read `resolve` beside it. */
  const char* why;      /* what is missing when available == 0 */
  int tested;           /* 1 = this project's test hardware has actually run it */
  const char* fallback; /* the mode it degrades to, by name (never a crash, never a black frame) */
  int resolve;          /* who reconstructs: IW4X32_UPSCALE_PASS_NONE / OURS / VENDOR */
  const char* resolves; /* the same in the words the log carries: "reconstructed by us", "reconstructed
                         * by the vendor's runtime", or "NOT reconstructed in this build: the scene is
                         * drawn at its size and stretched" */
};

struct iw4x32_upscale_caps iw4x32_upscale_probe(int mode);

/* What the renderer has told us it can actually feed. Step 1 of the x64 renderer (the device, the
 * IDirect3D9, nothing drawn) has no scene of its own, so nothing is bound and every temporal mode
 * answers unavailable with the sentence that names the missing input. Step 2 - and, on the D3D9 frame
 * path, the client's SceneUpscale component - binds what it has, and the same probe starts answering
 * differently without a line of this file changing: which is also what makes a check able to plant the
 * other answer.
 *
 * Four flags, not one, because a real renderer gets them one at a time: an internal colour buffer
 * first, depth with the first world frame, camera motion vectors with the previous frame's matrices,
 * object vectors with the previous bone transforms, the reactive mask last.
 *
 * This is the COARSE form of the answer, and a renderer that has real memory behind its inputs uses
 * iw4x32_upscale_bind() below instead: a flag is a promise, a bound buffer is a fact. The flags stay
 * because a renderer can honestly have the flag before it has the buffer - the Vulkan path's step 2
 * will know it writes vectors before it has a frame to write them into - and iw4x32_upscale_probe()
 * still asks for the buffers, so a flag alone is enough for the log and never enough for a mode. */
void iw4x32_upscale_scene_pass(int have_colour, int have_depth, int have_motion, int have_reactive);

/* -------------------------------------------------------------------------------- the scene buffers
 * The four inputs above held as the memory a scene pass really drew into, so that "the renderer has an
 * internal frame" has an answer that can be caught lying. The formats are fixed HERE and are not
 * negotiated, because an upscaler indexes colour, depth and motion with ONE pixel coordinate:
 *
 *   colour    R8G8B8A8       the scene at the internal size, before any reconstruction
 *   depth     R32_FLOAT      window depth of THAT frame, not of the display frame
 *   motion    iw4x32_mvec_format() - R16G16_FLOAT, framebuffer UV, current minus previous
 *   reactive  R32_FLOAT      one 0..1 value per pixel, iw4x32_reactive_mask_for()
 *
 * The renderer owns the allocation, never this file: an upscaler that freed a caller's buffer is a
 * double free waiting for the next vid_restart. Releasing is the same call with a NULL pointer, and a
 * renderer that frees WITHOUT releasing first leaves a dangling pointer in here - which is why the
 * frame path releases before every free (the client's SceneUpscale::SyncSceneBuffers does it in order).
 */
enum iw4x32_upscale_buffer
{
  IW4X32_UPSCALE_COLOUR = 0,
  IW4X32_UPSCALE_DEPTH = 1,
  IW4X32_UPSCALE_MOTION = 2,
  IW4X32_UPSCALE_REACTIVE = 3,
  IW4X32_UPSCALE_BUFFER_COUNT = 4
};

/* Bytes per texel of one kind - four for every one of them, which is exactly why the PITCH and not a
 * `width * 4` done at the call site decides where a row ends. 0 for a kind that does not exist. */
int iw4x32_upscale_buffer_bpp(int kind);

/* Bind one buffer, or release it by binding NULL. `pitch_bytes` is the stride between rows as the
 * allocation really has it: a padded or tiled allocation has a pitch WIDER than width * bpp, and a
 * reader that assumed the tight one walks off the end of every row. Refused, with the broken rule
 * named in `why` when `why` is given:
 *
 *   - a kind that does not exist;
 *   - width or height 0 (an empty input is not an input);
 *   - a pitch narrower than width * bpp (a stride that cannot hold the row it describes);
 *   - two kinds bound at two different sizes: colour, depth and motion are ONE frame or nothing.
 *
 * 1 = accepted. A refusal leaves the bindings exactly as they were, so a renderer that misjudges one
 * size keeps the frame it had instead of losing four inputs at once. */
int iw4x32_upscale_bind(int kind, const void* pixels, unsigned int width, unsigned int height,
                        unsigned int pitch_bytes, const char** why);

/* What is bound, and at what size. width/height are the size the bound kinds agree on, and 0 when
 * nothing is bound. */
struct iw4x32_upscale_bound
{
  int present[IW4X32_UPSCALE_BUFFER_COUNT];
  unsigned int width, height;
};
void iw4x32_upscale_inputs_bound(struct iw4x32_upscale_bound* out);

/* The question the probe asks before it calls a mode available: are the buffers that mode needs bound
 * as one frame of one size? `needs` is a mask with one bit per kind (1 << iw4x32_upscale_buffer): a
 * spatial mode asks for colour, a temporal one for colour, depth and motion.
 *
 * The reactive mask is never in the mask. It makes particles, smoke and a scope blend right, and a
 * renderer without it still has a reconstructable frame - so it is a line in the status, not a mode
 * turned off. */
int iw4x32_upscale_inputs_ok(unsigned int needs);

/* --------------------------------------------------------------------- the pass that USES the inputs
 * Inputs are not an upscaler. The thing that turns colour + depth + vectors + jitter into a resolved
 * frame is a pass, and the two questions are asked and answered SEPARATELY:
 *
 *   iw4x32_upscale_probe().available  - does a frame path here have the inputs this mode wants?
 *   iw4x32_upscale_pass_source(mode)  - does THIS build contain the reconstruction?
 *
 * Collapsing them is what makes a log line say "available" to a player whose game stretches a small
 * frame, so a mode can be answerable on both and only mean "upscaling" when both say the same thing -
 * and iw4x32_upscale_status() prints both, every time, whatever they say.
 *
 * `pass_source` says where the work is done when there is a pass: OURS is code compiled into this
 * DLL (bilinear, fsr1, and AMD's MIT FSR code when it lands), VENDOR is a runtime of somebody
 * else's that the loader found (dlss, xess). NONE means: nothing. */
#define IW4X32_UPSCALE_PASS_NONE 0
#define IW4X32_UPSCALE_PASS_OURS 1
#define IW4X32_UPSCALE_PASS_VENDOR 2

/* Who does the reconstruction for `mode` in THIS build: one of the three above. Two answers come from
 * the build itself - bilinear and fsr1 are OURS because the code is in the DLL (bilinear is
 * arithmetic, fsr1 is UpscaleShaders/fsr1_ps_3_0.hlsl plus AMD's own constants, both compiled here) -
 * and dlss / xess are VENDOR while the loader has found their runtime. fsr2 and fsr3 answer through
 * iw4x32_upscale_fsr2_reconstruction() below. */
int iw4x32_upscale_pass_source(int mode);

/* AMD's FSR 2 reconstruction as compiled into THIS build: 1 = its code is in here, 0 = it is not.
 * It answers 0 today, and nothing outside this file can make it answer otherwise: it is a compile-time
 * fact, the only form of the answer that cannot be talked into yes by a caller that would like it to
 * be so. FSR 3's upscaler IS FSR 2's, so fsr3 asks the same question.
 *
 * The function exists because the word `available` had two questions living in it and one was being
 * answered with the other. A mode can have its whole input set wired and still have nothing that
 * reconstructs from it - which is this build, for FSR 2, exactly - and a status line that said
 * "available" there tells a player their game upscales while it stretches a small frame. So:
 *
 *   available   = the renderer feeds this mode's inputs, as one frame of one size, on this machine,
 *                 and the frame path honours the mode's scale. A fact about the machine, nothing more.
 *   pass_source = who turns those inputs into the resolved frame. A fact about the BUILD.
 *
 * iw4x32_upscale_status() prints both, in one line: the second one is the sentence that stops "the
 * inputs check passes" from being read, by anyone, as "FSR 2 runs on the RX 570". */
int iw4x32_upscale_fsr2_reconstruction(void);

/* The renderer registers a pass when it has one (the same seam as iw4x32_upscale_scene_pass(), and
 * for the same reason: a check must be able to plant the other answer). Only a VENDOR registration is
 * believed - `iw4x32_upscale_pass_source()` answers OURS from the build and not from a caller, so a
 * renderer cannot register its way into claiming AMD's code. Registering a pass for a mode whose
 * inputs are missing changes nothing: both questions are asked. */
void iw4x32_upscale_register_pass(int mode, int pass_source);

/* One line for the console: the mode asked for, the mode in use, and why, in the plain words the log
 * is read in. It never names a path, a host or a serial number. */
void iw4x32_upscale_status(int asked_mode, char* out, int out_size);

/* ------------------------------------------------------------------- NVIDIA Streamline, met by name
 * DLSS is not a library we link and not an algorithm we own: it is NVIDIA's own runtime
 * (`sl.interposer.dll`, or the thin `slim.dll` loader), which the player has and which we may not
 * re-publish (the DLSS code inside it is NGX, not MIT - reference/upscaler_backends.json says so
 * with the texts beside it). What IS MIT is the SDK's interface, and that interface is a list of
 * plain C export names (every entry of include/sl_core_api.h is `extern "C"`), which is the whole
 * reason going through Streamline is what the task asks for: a newer DLSS that adds a feature
 * arrives as a name we can look up and a DLL we already ask for, not as a rebuild of our client.
 *
 * So this is discovery, and nothing else. It loads the runtime the mode was asked for, resolves the
 * export names, and says what it found. It does not CALL any of them: every entry point that would
 * be worth calling here takes NVIDIA's tagged C++ structs (sl::Preferences, sl::AdapterInfo,
 * sl::FeatureVersion) and this tree compiles nothing against those headers, so any layout we handed
 * them would be our guess at their ABI, written on hardware that can never run it to find out. A
 * guess of that kind is not shipped as working code: the call belongs to step 2 of the renderer,
 * which is the first moment there is a device and a scene to init against, and it will take the
 * vendor's own headers with it. `iw4x32_sl_probe().calls_made` is 0 and stays 0 until then, so a
 * claim of a call is visible in the same number that says nothing was called.
 *
 * The names themselves are recorded verbatim, with the commit they came from and its sha256, in
 * reference/streamline_exports.txt; check_mvec.py's `streamline` gate reads that file and refuses
 * our list the moment the two disagree. */
#define IW4X32_SL_MAX_MISSING 128

enum iw4x32_sl_state
{
  IW4X32_SL_NO_LOADER = 0,   /* not a Win32 build: the question was never asked of a loader */
  IW4X32_SL_NO_RUNTIME = 1,  /* no Streamline runtime of NVIDIA's is installed here */
  IW4X32_SL_DLSS_ONLY = 2,   /* nvngx_dlss.dll is there, but nothing to drive it is */
  IW4X32_SL_MISSING_EXPORTS = 3, /* a runtime answered, and these names are not in it */
  IW4X32_SL_DISCOVERED = 4   /* a runtime answered and every export we need is in it */
};

struct iw4x32_sl_probe
{
  int state;                /* enum iw4x32_sl_state */
  const char* runtime;      /* which DLL answered, "" when none did */
  int exports_found;        /* how many of iw4x32_sl_export_count() resolved in it */
  int required_missing;     /* how many of the REQUIRED ones did not (0 when none) */
  int nvidia_adapter;       /* 1 / 0 seen by the display adapter probe, -1 = not askable here */
  int calls_made;           /* 0, always, until the note above is overtaken: see the header */
  char missing[IW4X32_SL_MAX_MISSING]; /* the required names that did not resolve, comma list */
  const char* why;          /* one plain sentence: what is missing, or what was found */
};

/* The exports the discovery asks for and which of them a DLSS super-resolution path cannot run
 * without. Index by iw4x32_sl_export_count(); a name out of range answers "" / 0. */
int iw4x32_sl_export_count(void);
const char* iw4x32_sl_export_name(int index);
int iw4x32_sl_export_required(int index);

/* Ask the loader. Never loads anything else, never keeps the module (the handle is handed back, so
 * a status command leaves the machine exactly as it found it), and never fails: a machine with no
 * NVIDIA anything answers IW4X32_SL_NO_RUNTIME and the mode falls back. Called only when a player
 * asks for `r_upscaler dlss` or asks the renderer what it can do - a default start never touches
 * it, which is what "costs nothing when off" means for a loader probe. */
struct iw4x32_sl_probe iw4x32_sl_probe(void);

/* That answer as one plain sentence, for `upscaleStatus` and for the fallback log line - one place,
 * so "DLSS is not available" cannot mean two things in one log. No path, no host, no serial number. */
void iw4x32_sl_describe(const struct iw4x32_sl_probe* probe, char* out, int out_size);

/* The DLL names themselves: the two that are a RUNTIME (something that can drive a feature) and the
 * one that is only the DLSS library. Spelled in one file so the loader probe, the console line and
 * the licence record cannot each carry their own list - check_mvec.py compares the three. */
const char* const* iw4x32_sl_runtime_dll_names(int* count);
const char* iw4x32_sl_dlss_library_name(void);

#ifdef __cplusplus
}
#endif

#endif /* IW4X32_UPSCALE_H */
