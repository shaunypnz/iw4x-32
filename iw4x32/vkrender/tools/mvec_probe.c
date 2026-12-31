/* IW4x-32: mvec_probe.c - the upscaler-input math, answerable from a command line.

   check_mvec.py compiles this with the host C compiler against ../src/upscale.c and ../upscale.h and
   reads what the real code answers; the Python side of the check computes the same answers a second,
   independent way. It is the same trick check_upscale.py plays with fsr_con_probe.c: a checker that
   re-derives an answer in the language it is written in proves only its own agreement, so the number
   has to come out of the source that ships.

   Conventions, stated once because both halves of the check depend on them and neither can see the
   other's mind: right-handed camera looking down -Z, perspective projection with the usual
   (near,far) -> (-1,1) depth, clip -> framebuffer UV as (ndc * 0.5 + 0.5) with y growing downward
   through the viewport (the flip lives in the projection, so nothing after it needs a second one).

   Not compiled into iw4x.dll: this file lives in tools/, outside the renderer's C source glob.

     mvec_probe names
     mvec_probe temporal <mode>
     mvec_probe conv <mode>
     mvec_probe pan <mode> <dx> <px> <py> <pz>          camera slides +X by dx
     mvec_probe yaw <mode> <deg> <px> <py> <pz>         camera turns left by deg about +Z
     mvec_probe jitpan <mode> <dx> <px> <py> <pz>           pan, both projections jittered
     mvec_probe uv <px> <py> <pz>                       UV this frame and the last (identity cameras)
     mvec_probe put <mode> <curu> <curv> <prevu> <prevv>
     mvec_probe move <mode> <nx> <ny> <nz> <ox> <oy> <oz>  a point that moved in the world
     mvec_probe jitter <frame> <samples>                the jitter sequence, in internal pixels
     mvec_probe jitroundtrip <frame> <samples> <w> <h>  jitter -> proj -> UV: the round trip
     mvec_probe bias <render> <display>
     mvec_probe pack <x> <y>                            the 32 bits of one R16G16_FLOAT texel
     mvec_probe unpack <hex>
     mvec_probe reactive <particle> <scope> <alpha>
     mvec_probe opaque <stock> <shown>
     mvec_probe caps <mode>
     mvec_probe scene <colour> <depth> <motion> <reactive> <mode> [pass]
     mvec_probe bind <kind> <w> <h> [pitch] [null]     one binding, and the rule it broke
     mvec_probe bindchain <bad kind>                   colour+motion, then a bad size, then depth
     mvec_probe bpp                                    bytes per texel of each input kind
     mvec_probe fsr2inbuild                            is AMD's FSR 2 reconstruction compiled in?
     mvec_probe sl                                      the Streamline discovery, in fields
     mvec_probe slnames                                 every export we look up, required or not
*/

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../upscale.h"

/* Not M_PI: the platform headers do not agree on whether it exists (MSVC hides it behind
 * _USE_MATH_DEFINES), and a probe that fails to compile for want of a constant is a probe that
 * teaches a run to pass -Dsomething. */
#define PROBE_PI 3.14159265358979323846

static const float NEAR_PLANE = 0.125f; /* the engine's value: REND_NEARZ_PLANE in src/Game */
static const float FAR_PLANE = 8192.0f;
static const float FOV_DEG = 65.0f;   /* the mp default fov of a 16:9 screen */
/* The internal buffer jitpan and jitroundtrip jitter: the jitter is stated in ITS pixels. */
static const float RENDER_W = 1280.0f, RENDER_H = 720.0f;
static const float ASPECT = 16.0f / 9.0f;

/* The scene buffers the `scene`, `bind` and `bindchain` commands hand to the interface: the probe is
 * asked about BINDINGS now, so it has to hold what a real renderer holds - separate allocations of one
 * size, so a binding that mixes two frames shows as two pointers rather than as a flag that says yes.
 * 64x32 is not a resolution anybody plays at; it is enough to hold a row of every format. */
#define SCENE_W 64
#define SCENE_H 32
static unsigned char scene_colour_mem[SCENE_W * SCENE_H * 4];
static unsigned char scene_depth_mem[SCENE_W * SCENE_H * 4];
static unsigned char scene_motion_mem[SCENE_W * SCENE_H * 4];
static unsigned char scene_reactive_mem[SCENE_W * SCENE_H * 4];
static unsigned char scene_other_mem[128 * 64 * 4]; /* the wrong size, for bindchain */

static void mat_identity(float m[16])
{
  memset(m, 0, 16 * sizeof(float));
  m[0] = m[5] = m[10] = m[15] = 1.0f;
}

/* Column-major: row r of column c at m[c * 4 + r]. */
static void mat_translate(float m[16], float x, float y, float z)
{
  mat_identity(m);
  m[12] = x;
  m[13] = y;
  m[14] = z;
}

static void mat_rot_z(float m[16], float radians)
{
  const float c = cosf(radians), s = sinf(radians);

  mat_identity(m);
  m[0] = c;  m[1] = s;
  m[4] = -s; m[5] = c;
}

/* view = Rz(-yaw) * T(-eye): point the camera by turning the world, then bring the eye to the origin. */
static void mat_view(float out[16], const float eye[3], float yaw_radians)
{
  float rot[16], tra[16], t[16];
  int c, r;

  mat_rot_z(rot, -yaw_radians);
  mat_translate(tra, -eye[0], -eye[1], -eye[2]);

  for (c = 0; c < 4; ++c)
  {
    for (r = 0; r < 4; ++r)
    {
      t[c * 4 + r] = tra[r] * rot[c * 4 + 0] + tra[4 + r] * rot[c * 4 + 1] +
                     tra[8 + r] * rot[c * 4 + 2] + tra[12 + r] * rot[c * 4 + 3];
    }
  }

  memcpy(out, t, sizeof(t));
}

static void mat_persp(float p[16], float aspect)
{
  const float f = 1.0f / tanf(FOV_DEG * 0.5f * PROBE_PI / 180.0f);

  memset(p, 0, 16 * sizeof(float));
  p[0] = f / aspect;
  p[5] = f;
  p[10] = (FAR_PLANE + NEAR_PLANE) / (NEAR_PLANE - FAR_PLANE);
  p[11] = -1.0f;
  p[14] = (2.0f * FAR_PLANE * NEAR_PLANE) / (NEAR_PLANE - FAR_PLANE);
}

static void print_uv(const char* label, const float uv[2])
{
  printf("%s %.9g %.9g\n", label, uv[0], uv[1]);
}

int main(int argc, char** argv)
{
  const char* cmd = argc > 1 ? argv[1] : "";

  if (!strcmp(cmd, "slnames"))
  {
    int i;
    for (i = 0; i < iw4x32_sl_export_count(); ++i)
    {
      printf("slexport %d %s %d\n", i, iw4x32_sl_export_name(i), iw4x32_sl_export_required(i));
    }
    return 0;
  }

  if (!strcmp(cmd, "sl"))
  {
    struct iw4x32_sl_probe sl = iw4x32_sl_probe();
    char line[256];
    int count = 0;
    const char* const* names = iw4x32_sl_runtime_dll_names(&count);
    int i;

    printf("sl_state %d\n", sl.state);
    printf("sl_runtime %s\n", sl.runtime && sl.runtime[0] ? sl.runtime : "none");
    printf("sl_exports %d %d\n", sl.exports_found, iw4x32_sl_export_count());
    printf("sl_required_missing %d\n", sl.required_missing);
    printf("sl_missing %s\n", sl.missing[0] ? sl.missing : "none");
    printf("sl_adapter %d\n", sl.nvidia_adapter);
    printf("sl_calls %d\n", sl.calls_made);
    /* One line, comma-joined: the probe's answer format is `key value...` and the checker reads it
     * into a map, so a key printed twice would keep only the last name - a list that loses every
     * name but one is exactly the kind of silent wrong answer a check should not be built on. */
    {
      char list[128];
      int n = 0;

      list[0] = '\0';
      for (i = 0; i < count; ++i)
      {
        int len = (int)strlen(names[i]);

        if (n + len + 2 >= (int)sizeof(list))
        {
          break;
        }
        if (n)
        {
          list[n++] = ',';
        }
        memcpy(list + n, names[i], (size_t)len);
        n += len;
        list[n] = '\0';
      }
      printf("sl_runtime_dlls %s\n", list);
    }
    printf("sl_dlss_dll %s\n", iw4x32_sl_dlss_library_name());
    iw4x32_sl_describe(&sl, line, (int)sizeof(line));
    printf("sl_describe %s\n", line);
    return 0;
  }

  if (!strcmp(cmd, "names"))
  {
    int i;
    for (i = 0; i < IW4X32_UPSCALE_MODE_COUNT; ++i)
    {
      printf("name %d %s\n", i, iw4x32_upscale_mode_names[i]);
    }
    return 0;
  }

  if (!strcmp(cmd, "temporal"))
  {
    printf("temporal %d\n", iw4x32_upscale_is_temporal(atoi(argv[2])));
    return 0;
  }

  if (!strcmp(cmd, "conv"))
  {
    struct iw4x32_mvec_convention c = iw4x32_upscale_mvec_convention(atoi(argv[2]));
    printf("conv %d %d %d %.9g\n", c.space, c.sign, c.space == IW4X32_MVEC_NDC ? 1 : 0, c.scale);
    return 0;
  }

  if (!strcmp(cmd, "uv") && argc == 5)
  {
    struct iw4x32_upscale_camera cam;
    float world[3], cur[2], prev[2];

    mat_identity(cam.view);
    mat_identity(cam.prev_view);
    mat_persp(cam.proj, ASPECT);
    memcpy(cam.prev_proj, cam.proj, sizeof(cam.proj));

    world[0] = (float)atof(argv[2]);
    world[1] = (float)atof(argv[3]);
    world[2] = (float)atof(argv[4]);

    if (!iw4x32_upscale_point_uv(&cam, world, cur, prev))
    {
      printf("uv none\n");
      return 0;
    }
    print_uv("uv", cur);
    print_uv("prev", prev);
    return 0;
  }

  if ((!strcmp(cmd, "pan") || !strcmp(cmd, "yaw") || !strcmp(cmd, "jitpan")) && argc == 7)
  {
    const int mode = atoi(argv[2]);
    struct iw4x32_upscale_camera cam;
    float eye_now[3] = {0.0f, 0.0f, 0.0f};
    float eye_was[3] = {0.0f, 0.0f, 0.0f};
    float yaw_now = 0.0f, yaw_was = 0.0f, world[3], out[2] = {0.0f, 0.0f};

    if (!strcmp(cmd, "pan"))
    {
      eye_now[0] = (float)atof(argv[3]);
    }
    else if (!strcmp(cmd, "yaw"))
    {
      yaw_now = (float)atof(argv[3]) * PROBE_PI / 180.0f;
    }
    else
    {
      eye_now[0] = (float)atof(argv[3]);
    }

    world[0] = (float)atof(argv[4]);
    world[1] = (float)atof(argv[5]);
    world[2] = (float)atof(argv[6]);

    mat_view(cam.view, eye_now, yaw_now);
    mat_view(cam.prev_view, eye_was, yaw_was);
    mat_persp(cam.proj, ASPECT);
    memcpy(cam.prev_proj, cam.proj, sizeof(cam.proj));

    if (!strcmp(cmd, "jitpan"))
    {
      /* Both projections carry their own frame's jitter off the sequence - frame 2 and frame 1, so
       * the pair is fixed and a check can reproduce it without knowing anything about how frames are
       * counted. This is the case a wrong sign shows up in: the vector of a STATIC point is the
       * camera's motion plus the difference of the two jitters, and getting the difference backwards
       * costs exactly twice the jitter. */
      float j[2], ndc[2];

      iw4x32_jitter_sequence(2u, 8, j);
      iw4x32_jitter_pixels_to_ndc(RENDER_W, RENDER_H, j, ndc);
      iw4x32_jitter_apply(cam.proj, ndc);

      iw4x32_jitter_sequence(1u, 8, j);
      iw4x32_jitter_pixels_to_ndc(RENDER_W, RENDER_H, j, ndc);
      iw4x32_jitter_apply(cam.prev_proj, ndc);
    }

    if (!iw4x32_upscale_point_mvec(&cam, world, mode, out))
    {
      printf("mvec none\n");
      return 0;
    }

    print_uv("mvec", out);
    return 0;
  }

  if (!strcmp(cmd, "put") && argc == 7)
  {
    float cur[2] = {(float)atof(argv[3]), (float)atof(argv[4])};
    float prev[2] = {(float)atof(argv[5]), (float)atof(argv[6])};
    float out[2] = {0.0f, 0.0f};

    iw4x32_upscale_put_mvec(cur, prev, atoi(argv[2]), out);
    print_uv("mvec", out);
    return 0;
  }

  if (!strcmp(cmd, "move") && argc == 9)
  {
    struct iw4x32_upscale_camera cam;
    float now[3], was[3], out[2] = {0.0f, 0.0f};
    int i;

    mat_identity(cam.view);
    mat_identity(cam.prev_view);
    mat_persp(cam.proj, ASPECT);
    memcpy(cam.prev_proj, cam.proj, sizeof(cam.proj));

    for (i = 0; i < 3; ++i)
    {
      now[i] = (float)atof(argv[3 + i]);
      was[i] = (float)atof(argv[6 + i]);
    }

    if (!iw4x32_upscale_motion_mvec(now, was, &cam, atoi(argv[2]), out))
    {
      printf("mvec none\n");
      return 0;
    }
    print_uv("mvec", out);
    return 0;
  }

  if (!strcmp(cmd, "jitter") && argc == 4)
  {
    float j[2];
    iw4x32_jitter_sequence((unsigned int)atoi(argv[2]), atoi(argv[3]), j);
    printf("jitter %.9g %.9g\n", j[0], j[1]);
    return 0;
  }

  if (!strcmp(cmd, "jitroundtrip") && argc == 6)
  {
    struct iw4x32_upscale_camera cam;
    const float w = (float)atof(argv[4]), h = (float)atof(argv[5]);
    float world[3] = {0.0f, 0.0f, -8.0f}; /* dead ahead, 8 units out: on screen, off any edge */
    float clean[2], moved[2], j[2], ndc[2];

    mat_identity(cam.view);
    mat_identity(cam.prev_view);
    mat_persp(cam.proj, w / h);
    memcpy(cam.prev_proj, cam.proj, sizeof(cam.proj));

    iw4x32_upscale_point_uv(&cam, world, clean, moved);
    iw4x32_jitter_sequence((unsigned int)atoi(argv[2]), atoi(argv[3]), j);
    iw4x32_jitter_pixels_to_ndc(w, h, j, ndc);
    iw4x32_jitter_apply(cam.proj, ndc);
    iw4x32_upscale_point_uv(&cam, world, moved, clean);

    printf("jitter %.9g %.9g\n", j[0], j[1]);
    printf("uv_delta %.9g %.9g\n", moved[0] - clean[0], moved[1] - clean[1]);
    printf("px_delta %.9g %.9g\n", (moved[0] - clean[0]) * w, (moved[1] - clean[1]) * h);
    return 0;
  }

  if (!strcmp(cmd, "bias") && argc == 4)
  {
    printf("bias %.9g\n", iw4x32_mip_bias((float)atof(argv[2]), (float)atof(argv[3])));
    return 0;
  }

  if (!strcmp(cmd, "pack") && argc == 4)
  {
    printf("pack 0x%08X\n", iw4x32_mvec_pack((float)atof(argv[2]), (float)atof(argv[3])));
    return 0;
  }

  if (!strcmp(cmd, "unpack") && argc == 3)
  {
    float out[2] = {0.0f, 0.0f};
    iw4x32_mvec_unpack((unsigned int)strtoul(argv[2], NULL, 0), out);
    printf("unpack %.9g %.9g\n", out[0], out[1]);
    return 0;
  }

  if (!strcmp(cmd, "reactive") && argc == 5)
  {
    printf("reactive %.9g\n",
           iw4x32_reactive_mask_for(atoi(argv[2]), atoi(argv[3]), (float)atof(argv[4])));
    return 0;
  }

  if (!strcmp(cmd, "opaque") && argc == 4)
  {
    printf("opaque %d\n",
           iw4x32_reactive_opaque_ok((float)atof(argv[2]), (float)atof(argv[3])));
    return 0;
  }

  if (!strcmp(cmd, "caps"))
  {
    struct iw4x32_upscale_caps c = iw4x32_upscale_probe(atoi(argv[2]));
    char line[512];

    iw4x32_upscale_status(atoi(argv[2]), line, (int)sizeof(line));
    printf("caps %d %d %d %s\n", c.mode, c.available, c.tested, c.why);
    printf("status %s\n", line);
    return 0;
  }

  if (!strcmp(cmd, "scene") && argc >= 7)
  {
    /* argv: scene <colour> <depth> <motion> <reactive> <mode> [pass] - then a caps line, so a check
     * can plant the other half of the story without touching the source. `pass` is the pass source
     * registered for that mode (0 none, 1 ours, 2 vendor's); left out, the build's own answer.
     *
     * A flag of 1 BINDS a real buffer of that input, not a flag: the probe has to answer the question a
     * renderer asks (is there memory behind this), and a check that could only set words could never
     * tell words from buffers. The four pools are distinct, so a mode that reads two frames as one is
     * visible here as two pointers of one size rather than as four ones. */
    const int mode = atoi(argv[6]);
    const void* pools[IW4X32_UPSCALE_BUFFER_COUNT];
    int kind;

    iw4x32_upscale_scene_pass(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));

    pools[IW4X32_UPSCALE_COLOUR] = scene_colour_mem;
    pools[IW4X32_UPSCALE_DEPTH] = scene_depth_mem;
    pools[IW4X32_UPSCALE_MOTION] = scene_motion_mem;
    pools[IW4X32_UPSCALE_REACTIVE] = scene_reactive_mem;

    for (kind = 0; kind < IW4X32_UPSCALE_BUFFER_COUNT; ++kind)
    {
      const int want = atoi(argv[2 + kind]);

      iw4x32_upscale_bind(kind, want ? pools[kind] : NULL, SCENE_W, SCENE_H,
                          (unsigned int)(SCENE_W * 4), NULL);
    }

    if (argc >= 8)
    {
      iw4x32_upscale_register_pass(mode, atoi(argv[7]));
    }
    {
      struct iw4x32_upscale_caps c = iw4x32_upscale_probe(mode);
      struct iw4x32_upscale_bound b;

      iw4x32_upscale_inputs_bound(&b);
      printf("caps %d %d %d %s\n", c.mode, c.available, c.tested, c.why);
      printf("pass %d\n", iw4x32_upscale_pass_source(mode));
      printf("bound %d %d %d %d %ux%u\n", b.present[IW4X32_UPSCALE_COLOUR],
             b.present[IW4X32_UPSCALE_DEPTH], b.present[IW4X32_UPSCALE_MOTION],
             b.present[IW4X32_UPSCALE_REACTIVE], b.width, b.height);
      printf("resolve %d %s\n", c.resolve, c.resolves);
    }
    return 0;
  }

  if (!strcmp(cmd, "bind") && argc >= 5)
  {
    /* argv: bind <kind> <w> <h> <pitch> [null] - one binding, answered as accepted or refused with the
     * rule a refusal broke. `null` releases instead of binding. The pitch defaults to the tight one. */
    const char* why = NULL;
    const int kind = atoi(argv[2]);
    const unsigned int w = (unsigned int)atoi(argv[3]);
    const unsigned int h = (unsigned int)atoi(argv[4]);
    const unsigned int pitch = (argc >= 6) ? (unsigned int)atoi(argv[5]) : w * 4u;
    const int accepted = iw4x32_upscale_bind(kind, argc >= 7 ? NULL : (const void*)scene_colour_mem,
                                            w, h, pitch, &why);

    printf("bind %d %s\n", accepted, why ? why : "accepted");
    return 0;
  }

  if (!strcmp(cmd, "bindchain") && argc >= 3)
  {
    /* argv: bindchain <bad kind> - colour, then motion, then the SAME kind at a DIFFERENT size, then
     * depth at the right one. Answers the four verdicts and the size the frame ended up with: a
     * refusal has to leave the frame the renderer already had, not erase four inputs at once. */
    const char* why = NULL;
    const int bad = atoi(argv[2]);
    const int v1 = iw4x32_upscale_bind(IW4X32_UPSCALE_COLOUR, scene_colour_mem, 64, 32, 64 * 4, NULL);
    const int v2 = iw4x32_upscale_bind(IW4X32_UPSCALE_MOTION, scene_motion_mem, 64, 32, 64 * 4, NULL);
    const int v3 = iw4x32_upscale_bind(bad, scene_other_mem, 128, 64, 128 * 4, &why);
    const int v4 = iw4x32_upscale_bind(IW4X32_UPSCALE_DEPTH, scene_depth_mem, 64, 32, 64 * 4, NULL);
    struct iw4x32_upscale_bound b;

    iw4x32_upscale_inputs_bound(&b);
    printf("chain %d %d %d %d %ux%u %d\n", v1, v2, v3, v4, b.width, b.height,
           iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_COLOUR));
    printf("why %s\n", why ? why : "clean");
    return 0;
  }

  if (!strcmp(cmd, "needs") && argc == 3)
  {
    /* argv: needs <mask> - the raw answer of iw4x32_upscale_inputs_ok(), with nothing bound. A mask of
     * 0 is a mode that requires no input at all, and the answer before any frame exists is no: the
     * caller that asks it is asking about a mode that draws nothing, and "yes" there is how a half-
     * built renderer looks ready. A mask of 1 asks the same about the colour buffer alone. */
    const unsigned int mask = (unsigned int)atoi(argv[2]);
    const int ok = iw4x32_upscale_inputs_ok(mask);

    printf("needs %u %d %s\n", mask, ok, ok ? "a frame is behind it" : "no frame is behind it");
    return 0;
  }

  if (!strcmp(cmd, "bpp"))
  {
    printf("bpp %d %d %d %d %d\n", iw4x32_upscale_buffer_bpp(IW4X32_UPSCALE_COLOUR),
           iw4x32_upscale_buffer_bpp(IW4X32_UPSCALE_DEPTH),
           iw4x32_upscale_buffer_bpp(IW4X32_UPSCALE_MOTION),
           iw4x32_upscale_buffer_bpp(IW4X32_UPSCALE_REACTIVE), iw4x32_upscale_buffer_bpp(99));
    return 0;
  }

  if (!strcmp(cmd, "fsr2inbuild"))
  {
    printf("fsr2inbuild %d\n", iw4x32_upscale_fsr2_reconstruction());
    return 0;
  }

  fprintf(stderr, "mvec_probe: unknown or incomplete command '%s'\n", cmd);
  return 2;
}
