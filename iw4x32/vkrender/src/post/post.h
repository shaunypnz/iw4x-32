#ifndef IW4X32_POST_H
#define IW4X32_POST_H
// IW4x-32: the phase-g graphics options and the post-process pass they switch (GRAPHICS.md g1/g2).
//
//
// One table decides what a player can turn on: iw4x32/reference/graphics_options.json, generated into
// options_gen.h by iw4x32/native/tools/gen_graphics_options.py. The loader, the checks and (later) the
// DLL's console dvars read that one table, so `r_postCAS 0` in a config file, `+set r_postCAS 0` on a
// test's command line and the gate that grades the result name the same switch.
//
// Two rules the table enforces, not this file:
//   * every effect is an on/off switch (min 0, max >= 1) and ships default ON and MILD, except the ones
//     this build cannot run;
//   * an effect the build does not have is never claimed. r_postSSAO / r_postHDR / r_postUpscale are
//     switchable today and report builtIn 0: the run says "asked for, not built" instead of drawing as
//     though it ran them.
//
// The pass itself (post.c / post_vk.c) is one resolve of the frame the backend drew and one full-screen
// pass that writes it to the screen: tonemap, then SMAA, then CAS (GRAPHICS.md g2). The sharpening runs
// LAST so it sharpens the antialiased image and not the jaggies. Nothing here reads the game's depth
// buffer: SSAO (g4) and HDR output (g5) are not built.
//
// The AI upscale (g6) is NOT a shader and is not in this process: it is an offline tool
// (iw4x32/native/tools/upscale_textures.sh) that calls a realesrgan-ncnn-vulkan the PLAYER installed.
// No model ships in this repo and nothing is downloaded (owner 2026-10-23); r_postUpscale stays off.
//
// Phase 8 (2026-11-20) puts the three switches that are NOT part of this pass into their own folder,
// iw4x32/native/graphics/: texture_quality.c (r_texture_quality: the LOD bias / anisotropy the loader
// forces on the samplers IT answers for - the D3D9 device of a live client, on the path the game
// really draws on), texture_cache.c (r_texture_cache: the on-disk decoded-texture cache) and
// ai_upscale.c (r_ai_upscale: the player's own realesrgan, run after the resolve pass). They read the
// same table this file describes, so a dvar means one thing in the build and in the check.

#include <stddef.h>

#include "options_gen.h" // the capacity limits, the stage order and the measure thresholds

// One row of the table. `name` is the console dvar a player types; `key` is what the code calls it;
// `effect` says it changes the picture; `builtIn` says this build can actually run it; `external` says
// the switch drives a tool outside this process (never a shader, never a download).
struct iw4x32_gfx_option
{
  unsigned int id;
  const char* name;
  const char* key;
  int defaultValue;
  int min;
  int max;
  int effect;
  int builtIn;
  int external;
  const char* label;
};

// One r_iw4xQuality level's dvars (g1): what the launcher hands the game's own dvars. Flat rows with a
// level -1 terminator, walkable in either direction.
struct iw4x32_gfx_quality_row
{
  int level;
  const char* label;
  const char* dvar;
  const char* value;
};

// What this run draws with: one value per option, indexed by id.
struct iw4x32_gfx_settings
{
  int value[IW4X32_GFX_MAX_OPTIONS];
};

// IW4x-32 phase 8: one r_texture_quality level (g1's other half). The bias is in THOUSANDTHS of a
// texel because a D3D9 sampler carries it as a float and the table must not hold a float; aniso 0 (or
// 1) means "do not touch anisotropy", and a level with both at 0 forces nothing at all.
struct iw4x32_gfx_texq_row
{
  int level;
  const char* label;
  int lodBiasMilli;
  int aniso;
};

// What the pass decided to run this frame, derived from the settings - never from what the caller hoped.
struct iw4x32_gfx_plan
{
  int post;                            // the resolve pass runs at all (r_post)
  int stage[IW4X32_GFX_MAX_OPTIONS];   // by option id: 1 = run its math this frame
  int effectsOn;                       // how many effects are on AND built - the claim a check reads
  int notBuilt[IW4X32_GFX_MAX_OPTIONS];// by option id: asked for, but this build cannot run it
};

// ---- the table (generated) ----

#include "options_tables_gen.h" // the rows, which need the struct types above

extern const struct iw4x32_gfx_option iw4x32_gfx_option_table[IW4X32_GFX_OPTION_COUNT];
extern const unsigned int iw4x32_gfx_order[IW4X32_GFX_OPTION_COUNT];
extern const struct iw4x32_gfx_quality_row iw4x32_gfx_quality_rows[];
// IW4x-32 phase 8: the r_texture_quality levels (level -1 ends it) and the cache folders, in the order
// the loader prefers them (NULL ends that list).
extern const struct iw4x32_gfx_texq_row iw4x32_gfx_texq_rows[];
extern const char* const iw4x32_gfx_cache_dirs[];

// The table's rows, in the order the pass walks them (the stage order first).
const struct iw4x32_gfx_option* iw4x32_gfx_option_at(unsigned int index);
unsigned int iw4x32_gfx_option_count(void);
// id of a dvar by its console name or its key, -1 when the table has no such switch.
int iw4x32_gfx_option_id(const char* name);
// The row of a quality level (NULL when the level is not in the table).
const struct iw4x32_gfx_quality_row* iw4x32_gfx_quality_row(int level, unsigned int* index);
// How many dvars this quality level sets, and the level's wording.
unsigned int iw4x32_gfx_quality_count(int level);
const char* iw4x32_gfx_quality_label(int level);

// ---- the settings a run uses ----

// The shipped defaults, straight from the table: "default on, mild" is the table's, not a copy.
void iw4x32_gfx_defaults(struct iw4x32_gfx_settings* out);
// One +set / --gfx pair. Returns 0 and fills `err` when the name is not in the table or the value is
// outside its own range - a value silently clamped is a config error the player never hears about.
int iw4x32_gfx_set(struct iw4x32_gfx_settings* s, const char* name, int value, char* err, size_t errSize);
// The same pair as the game's own command line has it: "r_postCAS" "0". Handles `name value` and
// `name=value`. Returns 0 when the pair is not one switch.
int iw4x32_gfx_set_text(struct iw4x32_gfx_settings* s, const char* pair, char* err, size_t errSize);
int iw4x32_gfx_value(const struct iw4x32_gfx_settings* s, const char* name);

// What the pass runs with these settings. An effect that is on but not built is reported in notBuilt
// and does NOT count as an effect that ran.
void iw4x32_gfx_plan_make(const struct iw4x32_gfx_settings* s, struct iw4x32_gfx_plan* out);
// One line for the run's report: every switch, what the pass will run, and what it was asked for but
// cannot do. The checks read this line; it is the only place the option set becomes evidence.
size_t iw4x32_gfx_line(const struct iw4x32_gfx_settings* s, const struct iw4x32_gfx_plan* plan, char* dst,
                       size_t size);
// The g1 half, as the launcher's command line: "+set r_picmip 0 +set r_texFilterAnisoMax 8 ...".
// Returns the length, 0 when the buffer is too small or the level is not in the table.
size_t iw4x32_gfx_quality_line(int level, char* dst, size_t size);

// The frame a graphics check draws: a flat backdrop, a ground checker over all of it (antialiasing and
// sharpening are only measurable on detail that has a known size), and flat colour cells on top. Fixed
// colours at fixed places, because the check samples the captured frame at the same places and calls a
// frame that landed elsewhere a failure ("an effect happened" is not a result).
#define IW4X32_POST_MAX_CELLS 8

struct iw4x32_post_cell
{
  float u0, u1, v0, v1; // the rectangle, in normalised image space (0,0 = top left)
  float from[4];        // its colour, or the ramp's start colour when this is a ramp
  float to[4];          // the ramp's end colour (a flat cell copies `from` and ignores this)
};

#define IW4X32_POST_MAX_RAMPS 2

struct iw4x32_post_pattern
{
  float background[4];      // the flat backdrop under the checker
  float checkerSize;        // the checker's cell size, in pixels
  float checker[2][4];      // the two checker colours: index 0 the even cell, 1 the odd one
  unsigned int cellCount;
  struct iw4x32_post_cell cell[IW4X32_POST_MAX_CELLS];
  unsigned int rampCount;   // smooth gradients: detail AA must leave alone
  struct iw4x32_post_cell ramp[IW4X32_POST_MAX_RAMPS];
};

// The test frame the graphics CHECK draws: the centres and colours its expectation states, in one place
// so a probe and a gate cannot drift from each other.
void iw4x32_post_pattern_test(struct iw4x32_post_pattern* out);

// ---- the pass ----

// What the pass did, counted while it ran. resolve is the number of full-screen passes: r_post 0 must
// make it 0, which is how "the pass is an addition, not something that always runs" is checked.
struct iw4x32_post_stats
{
  unsigned int draws;    // draws the backend issued (the test pattern's rectangles)
  unsigned int resolve;  // full-screen post passes that ran (0 while r_post is 0)
  unsigned int present;  // frames handed to the window
  unsigned int effects;  // effects the pass reported running this frame
  unsigned int notBuilt; // effects asked for that this build cannot run
  double msMean;         // the frame time the pass costs, measured over the run's frames
  double msMax;
  double msLast;
};

// The test hook tests/graphics_toggles.sh uses: turn one effect's MATH off while still REPORTING it on.
// A metric that moves anyway measures nothing, and the sabotage profiles are how the gate is shown to
// have teeth. Returns 0 when `what` names no effect; nothing else in this tree passes a name.
int iw4x32_post_sabotage(const char* what);
const char* iw4x32_post_sabotage_name(void); // "" when no effect is sabotaged
// Is this effect's MATH off this frame while it is still reported on? The pass asks this
// once per stage when it builds its push constants - the claim stays the plan's.
int iw4x32_post_sabotaged(const char* key);

// The frame the backend drew, in the order the pass runs its effects (tonemap, SMAA, CAS). One entry
// per stage, "" for a stage this run does not run; a check reads this to see the order it graded.
const char* iw4x32_post_stage(unsigned int index);

// An RGBA8 row-major image in memory -> a PPM. The capture is the EVIDENCE a look-gain claim travels
// with (GRAPHICS.md's screenshot plan): the pixels the pass wrote, re-read here and measured by the
// judge, not the numbers this file printed. Returns 1 when the file was written.
struct iw4x32_post_capture
{
  unsigned int width, height;
  size_t pitch; // bytes per row in `pixels` (>= width * 4)
  const unsigned char* pixels;
};

int iw4x32_post_capture_ppm(const char* path, const struct iw4x32_post_capture* frame, char* err, size_t errSize);

// A monotonic clock in milliseconds, for the frame time a look-gain claim carries next to it.
double iw4x32_time_ms(void);

#endif
