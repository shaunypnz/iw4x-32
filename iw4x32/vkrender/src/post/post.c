// IW4x-32: the post pass's policy - what a frame runs, what the run may claim, and the evidence the
// claim travels with.
//
//
// This file draws nothing: it decides. The table (options_gen.h) says which switches exist; the plan
// (options.c) says which of them this frame runs; this file holds the frame's pattern, the sabotage hook
// the CHECK uses to prove its own gates have teeth, and the capture that turns a look-gain claim into a
// picture a judge measures off the pixels.
//
// The pattern is deliberately not "some pixels are lit": one flat backdrop, a ground checker of a known
// pixel size under everything (antialiasing and sharpening are only measurable on detail of a known
// size), and flat colour cells at fixed places. tests/graphics_toggles.sh states the same centres and
// colours in the expectation it carries to the test host, so a run that flips, scales or offsets the
// frame fails a geometry gate instead of passing as "an effect happened".

#include "post.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>

// ---- the sabotage hook (a test hook; nothing else in this tree passes a name) ----

// More than one stage can be off at a frame: the live CHECK sabotages the whole math of the pass
// (cas AND tonemap) while its switches stay on. One bit per stage POSITION (iw4x32_gfx_stage_ids).
static unsigned int g_sabotaged;
static char g_sabotage[64]; // what the run asked for, echoed back in its own words; "" = nothing

// Processes a comma-separated string to enable or disable rendering stages based on provided stage names.
int iw4x32_post_sabotage(const char* what)
{
  unsigned int k, hits = 0;
  const char* p = what;

  if (!p || !p[0])
  {
    return 0;
  }
  // "cas" or "cas,tonemap": every name the table knows is turned off; an unknown name is refused (a
  // check that typos a stage would otherwise measure a pass that ran everything).
  while (p && *p)
  {
    const char* comma = strchr(p, ',');
    size_t len = comma ? (size_t)(comma - p) : strlen(p);

    for (k = 0; k < IW4X32_GFX_STAGE_COUNT; k++)
    {
      const struct iw4x32_gfx_option* o = &iw4x32_gfx_option_table[iw4x32_gfx_stage_ids[k]];

      if (len == strlen(o->key) && strncasecmp(p, o->key, len) == 0)
      {
        g_sabotaged |= 1u << k;
        hits++;
        break;
      }
    }
    p = comma ? comma + 1 : NULL;
  }
  if (hits)
  {
    snprintf(g_sabotage, sizeof(g_sabotage), "%s", what);
  }
  return (int)hits;
}

// Returns the string pointer for the sabotage name.
const char* iw4x32_post_sabotage_name(void)
{
  return g_sabotage;
}

// Checks if a given key corresponds to a sabotaged graphic stage and returns its sabotage status.
int iw4x32_post_sabotaged(const char* key)
{
  unsigned int k;

  if (!key || !g_sabotaged)
  {
    return 0;
  }
  for (k = 0; k < IW4X32_GFX_STAGE_COUNT; k++)
  {
    const struct iw4x32_gfx_option* o = &iw4x32_gfx_option_table[iw4x32_gfx_stage_ids[k]];

    if (strcasecmp(o->key, key) == 0)
    {
      return (int)((g_sabotaged >> k) & 1u);
    }
  }
  return 0;
}

// Retrieves a string key from an array based on a provided index, returning an empty string if the index is out of
// bounds.
const char* iw4x32_post_stage(unsigned int index)
{
  if (index >= IW4X32_GFX_STAGE_COUNT)
  {
    return "";
  }
  return iw4x32_gfx_option_table[iw4x32_gfx_stage_ids[index]].key;
}

// ---- the test frame ----

// The centres the CHECK's expectation states (its build_expect() cells), as the fraction of the image.
// Cell size is stated here once: the probe draws what the gate samples.
struct test_cell
{
  const char* name;
  float u, v;
  unsigned char rgb[3];
};

static const struct test_cell g_testCells[] = {
  { "cell_red", 0.150f, 0.175f, { 220, 30, 30 } },   { "cell_green", 0.850f, 0.175f, { 30, 200, 60 } },
  { "cell_blue", 0.150f, 0.825f, { 40, 90, 220 } },  { "cell_yellow", 0.850f, 0.825f, { 230, 210, 40 } },
  { "checker_dark", 0.402f, 0.325f, { 70, 70, 70 } }, { "checker_bright", 0.484f, 0.325f, { 190, 190, 190 } },
};

#define TEST_CELL_HALF_U 0.120f // the flat cells' size, as a fraction of the image
#define TEST_CELL_HALF_V 0.100f
#define TEST_CHECKER_PX 8.0f // the checker's cell size IN PIXELS: the detail SMAA/CAS are graded on

// The ground also carries a smooth luma ramp band: a gradient is the one detail shape an antialiasing
// pass must NOT touch (its edge measure has a floor exactly for this), and it is what gives a captured
// frame the distinct levels the "this is a frame, not a fill" gate counts.

// Initializes a structure with background, checkerboard, and ramp color data, and then populates cell data from
// global test cell definitions.
void iw4x32_post_pattern_test(struct iw4x32_post_pattern* out)
{
  unsigned int i;

  memset(out, 0, sizeof(*out));
  out->background[0] = 10.0f / 255.0f;
  out->background[1] = 10.0f / 255.0f;
  out->background[2] = 10.0f / 255.0f;
  out->background[3] = 1.0f;
  out->checkerSize = TEST_CHECKER_PX;
  // The two checker sides. index 0 is the side on an EVEN cell (floor(x/size)+floor(y/size), counted
  // from the TOP LEFT, which is the way the capture and the gate count it), index 1 the odd one. The
  // gate samples the dark side at (0.402, 0.325) and the bright one at (0.484, 0.325) of a 1280x720
  // frame: cell (64,29) and cell (77,29) - odd and even - so the bright side is the even one.
  out->checker[0][0] = 190.0f / 255.0f;
  out->checker[0][1] = 190.0f / 255.0f;
  out->checker[0][2] = 190.0f / 255.0f;
  out->checker[0][3] = 1.0f;
  out->checker[1][0] = 70.0f / 255.0f;
  out->checker[1][1] = 70.0f / 255.0f;
  out->checker[1][2] = 70.0f / 255.0f;
  out->checker[1][3] = 1.0f;

  // the four colour cells sit ON TOP of the checker; the two checker centres are already the checker,
  // so they get no rectangle of their own - the gate reads them off the ground it drew.
  out->rampCount = 1;
  out->ramp[0].u0 = 0.020f;
  out->ramp[0].u1 = 0.300f;
  out->ramp[0].v0 = 0.560f;
  out->ramp[0].v1 = 0.700f;
  out->ramp[0].from[0] = out->ramp[0].from[1] = out->ramp[0].from[2] = 12.0f / 255.0f;
  out->ramp[0].from[3] = 1.0f;
  out->ramp[0].to[0] = out->ramp[0].to[1] = out->ramp[0].to[2] = 238.0f / 255.0f;
  out->ramp[0].to[3] = 1.0f;

  out->cellCount = 0;
  for (i = 0; i < sizeof(g_testCells) / sizeof(g_testCells[0]); i++)
  {
    const struct test_cell* c = &g_testCells[i];

    if (strncmp(c->name, "checker", 7) == 0)
    {
      continue;
    }
    if (out->cellCount >= IW4X32_POST_MAX_CELLS)
    {
      break;
    }
    out->cell[out->cellCount].u0 = c->u - TEST_CELL_HALF_U;
    out->cell[out->cellCount].u1 = c->u + TEST_CELL_HALF_U;
    out->cell[out->cellCount].v0 = c->v - TEST_CELL_HALF_V;
    out->cell[out->cellCount].v1 = c->v + TEST_CELL_HALF_V;
    out->cell[out->cellCount].from[0] = c->rgb[0] / 255.0f;
    out->cell[out->cellCount].from[1] = c->rgb[1] / 255.0f;
    out->cell[out->cellCount].from[2] = c->rgb[2] / 255.0f;
    out->cell[out->cellCount].from[3] = 1.0f;
    memcpy(out->cell[out->cellCount].to, out->cell[out->cellCount].from,
           sizeof(out->cell[out->cellCount].from));
    out->cellCount++;
  }
}

// ---- the capture: the picture a look-gain claim travels with ----

// Writes captured frame data to a PPM file, checking for invalid inputs and file access issues.
int iw4x32_post_capture_ppm(const char* path, const struct iw4x32_post_capture* frame, char* err, size_t errSize)
{
  FILE* f;
  unsigned int y;
  const int setErr = err && errSize;

  if (setErr)
  {
    err[0] = '\0';
  }
  if (!path || !path[0] || !frame || !frame->pixels || !frame->width || !frame->height)
  {
    if (setErr)
    {
      snprintf(err, errSize, "nothing to capture");
    }
    return 0;
  }
  if (frame->pitch < (size_t)frame->width * 4u)
  {
    if (setErr)
    {
      snprintf(err, errSize, "the captured row is %zu bytes for %u pixels", frame->pitch, frame->width);
    }
    return 0;
  }
  // unlink-then-write, never through a symlink: a capture path a previous run left as a link must not
  // become a write into somebody else's file (AGENTS.md, the hard-linked game copies).
  if (remove(path) != 0 && errno != ENOENT)
  {
    if (setErr)
    {
      snprintf(err, errSize, "%s could not be replaced", path);
    }
    return 0;
  }
  f = fopen(path, "wb");
  if (!f)
  {
    if (setErr)
    {
      snprintf(err, errSize, "%s could not be written", path);
    }
    return 0;
  }
  fprintf(f, "P6\n%u %u\n255\n", frame->width, frame->height);
  for (y = 0; y < frame->height; y++)
  {
    const unsigned char* row = frame->pixels + (size_t)y * frame->pitch;
    unsigned int x;

    for (x = 0; x < frame->width; x++)
    {
      // the image is BGRA the way a Vulkan B8G8R8A8 swapchain holds it; a PPM is RGB
      fputc(row[x * 4u + 2], f);
      fputc(row[x * 4u + 1], f);
      fputc(row[x * 4u + 0], f);
    }
  }
  fclose(f);
  return 1;
}

// Returns the current time in milliseconds using the monotonic clock for consistent time measurement.
double iw4x32_time_ms(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1.0e6;
}
