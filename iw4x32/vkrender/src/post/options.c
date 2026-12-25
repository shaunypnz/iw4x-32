// IW4x-32: the phase-g option table in use - defaults, +set parsing, and what the pass may claim.
//
//
// Everything a switch is - its name, its range, its default, whether it is an effect, whether this
// build can run it - comes out of iw4x32/reference/graphics_options.json through options_gen.h. This
// file only walks that table; it holds no numbers of its own, so a dvar cannot mean one thing in the
// build and another in the check that grades it.
//
// The one rule worth stating twice: an option the build does not have is still SWITCHABLE (a player's
// config may name it before the effect exists) but is never CLAIMED. iw4x32_gfx_plan_make reports it in
// notBuilt, the run's line prints notbuilt_<key> 1, and the effect does not count as running. A silent
// "we did it" for r_postSSAO is exactly the failure this table exists to prevent.

#include "post.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

// The generated table has to fit the settings array; a mismatch is a build error, not a runtime one.
_Static_assert(IW4X32_GFX_OPTION_COUNT <= IW4X32_GFX_MAX_OPTIONS, "graphics options overflow the settings array");

// Is this option one of the pass's stages, in which stage position? -1 when it is not a stage.
static int plan_stage_position(int id)
{
  unsigned int k;

  for (k = 0; k < IW4X32_GFX_STAGE_COUNT; k++)
  {
    if ((int)iw4x32_gfx_stage_ids[k] == id)
    {
      return (int)k;
    }
  }
  return -1;
}

// Retrieves a graphics option structure by checking the provided index against a defined count.
const struct iw4x32_gfx_option* iw4x32_gfx_option_at(unsigned int index)
{
  if (index >= IW4X32_GFX_OPTION_COUNT)
  {
    return NULL;
  }
  return &iw4x32_gfx_option_table[iw4x32_gfx_order[index]];
}

// Returns the total number of graphics options available in the system.
unsigned int iw4x32_gfx_option_count(void)
{
  return IW4X32_GFX_OPTION_COUNT;
}

// Returns an integer ID for a given graphics option name or key, returning -1 if not found.
int iw4x32_gfx_option_id(const char* name)
{
  unsigned int i;

  if (!name || !name[0])
  {
    return -1;
  }
  for (i = 0; i < IW4X32_GFX_OPTION_COUNT; i++)
  {
    if (strcasecmp(name, iw4x32_gfx_option_table[i].name) == 0 || strcasecmp(name, iw4x32_gfx_option_table[i].key) == 0)
    {
      return (int)i;
    }
  }
  return -1;
}

// Finds and returns a graphics quality row matching the given level, updating an output index if provided.
const struct iw4x32_gfx_quality_row* iw4x32_gfx_quality_row(int level, unsigned int* index)
{
  unsigned int i = 0;

  if (index)
  {
    i = *index;
  }
  for (; iw4x32_gfx_quality_rows[i].level >= 0; i++)
  {
    if (iw4x32_gfx_quality_rows[i].level == level)
    {
      if (index)
      {
        *index = i + 1; // the caller walks on from the row after this one
      }
      return &iw4x32_gfx_quality_rows[i];
    }
  }
  return NULL;
}

// Counts the number of valid graphics quality rows available for a given level.
unsigned int iw4x32_gfx_quality_count(int level)
{
  unsigned int n = 0, i = 0;

  while (iw4x32_gfx_quality_row(level, &i))
  {
    n++;
  }
  return n;
}

// Returns a string label for a given graphics quality level by looking up the corresponding row.
const char* iw4x32_gfx_quality_label(int level)
{
  unsigned int i = 0;
  const struct iw4x32_gfx_quality_row* row = iw4x32_gfx_quality_row(level, &i);

  return row ? row->label : "";
}

// Initializes all graphics settings options to their predefined default values.
void iw4x32_gfx_defaults(struct iw4x32_gfx_settings* out)
{
  unsigned int i;

  memset(out, 0, sizeof(*out));
  for (i = 0; i < IW4X32_GFX_OPTION_COUNT; i++)
  {
    out->value[i] = iw4x32_gfx_option_table[i].defaultValue;
  }
}

// Sets a graphics setting value after validating the option name and ensuring the value is within its defined
// range.
int iw4x32_gfx_set(struct iw4x32_gfx_settings* s, const char* name, int value, char* err, size_t errSize)
{
  int id = iw4x32_gfx_option_id(name);
  const struct iw4x32_gfx_option* o;

  if (!s)
  {
    return 0;
  }
  if (id < 0)
  {
    if (err && errSize)
    {
      snprintf(err, errSize, "'%s' is not a graphics option in the table", name ? name : "");
    }
    return 0;
  }
  o = &iw4x32_gfx_option_table[id];
  if (value < o->min || value > o->max)
  {
    if (err && errSize)
    {
      snprintf(err, errSize, "%s is %d, outside its own %d..%d", o->name, value, o->min, o->max);
    }
    return 0; // never clamped: a config the player did not write is not a config we fix silently
  }
  s->value[id] = value;
  if (err && errSize)
  {
    err[0] = '\0';
  }
  return 1;
}

// Parses a string pair to extract a name and an integer value for setting graphics settings.
int iw4x32_gfx_set_text(struct iw4x32_gfx_settings* s, const char* pair, char* err, size_t errSize)
{
  char buf[128];
  char* sep;
  int value;

  if (!pair || !pair[0])
  {
    if (err && errSize)
    {
      snprintf(err, errSize, "an empty --gfx pair");
    }
    return 0;
  }
  snprintf(buf, sizeof(buf), "%s", pair);
  sep = strchr(buf, '=');
  if (!sep)
  {
    sep = strchr(buf, ' ');
  }
  if (!sep)
  {
    if (err && errSize)
    {
      snprintf(err, errSize, "'%s' is not a name value pair", pair);
    }
    return 0;
  }
  *sep++ = '\0';
  while (*sep == ' ')
  {
    sep++;
  }
  if (!*sep)
  {
    if (err && errSize)
    {
      snprintf(err, errSize, "'%s' has no value", pair);
    }
    return 0;
  }
  value = (int)strtol(sep, NULL, 0);
  return iw4x32_gfx_set(s, buf, value, err, errSize);
}

// Retrieves a specific graphics setting value from a structure using a provided name.
int iw4x32_gfx_value(const struct iw4x32_gfx_settings* s, const char* name)
{
  int id;

  if (!s || (id = iw4x32_gfx_option_id(name)) < 0)
  {
    return 0;
  }
  return s->value[id];
}

// Populates a graphics plan structure based on provided settings, determining which post-processing effects are
// active and built.
void iw4x32_gfx_plan_make(const struct iw4x32_gfx_settings* s, struct iw4x32_gfx_plan* out)
{
  unsigned int i;
  int notBuilt = 0;

  memset(out, 0, sizeof(*out));
  if (!s)
  {
    return;
  }
  out->post = s->value[IW4X32_GFX_POST_SWITCH] != iw4x32_gfx_option_table[IW4X32_GFX_POST_SWITCH].min;
  for (i = 0; i < IW4X32_GFX_OPTION_COUNT; i++)
  {
    const struct iw4x32_gfx_option* o = &iw4x32_gfx_option_table[i];
    int on = s->value[i] != o->min;

    if (!o->effect || (int)i == IW4X32_GFX_POST_SWITCH)
    {
      continue;
    }
    if (!o->builtIn)
    {
      // Asked for, not built: reported, never claimed. An external option (the AI upscale) is not a
      // pass stage at all, so it never counts as something the pass was asked to do.
      out->notBuilt[i] = on && !o->external ? 1 : 0;
      notBuilt += out->notBuilt[i];
      continue;
    }
    if (!on)
    {
      continue;
    }
    if (plan_stage_position((int)i) < 0)
    {
      continue; // an effect that is built but not one of this pass's stages is someone else's job
    }
    out->stage[i] = out->post; // no resolve pass, so no stage runs, whatever a config asked for
    out->effectsOn += out->stage[i];
  }
  out->notBuilt[0] = notBuilt; // the count, printed in the run's line; the per-option bits stay above
  if (!out->post)
  {
    out->effectsOn = 0;
  }
}

// Formats a string detailing graphics post-processing options based on provided settings and a plan.
size_t iw4x32_gfx_line(const struct iw4x32_gfx_settings* s, const struct iw4x32_gfx_plan* plan, char* dst,
                       size_t size)
{
  unsigned int i;
  int n = 0;

  if (!dst || !size)
  {
    return 0;
  }
  dst[0] = '\0';
  if (!s || !plan)
  {
    return 0;
  }
  n = snprintf(dst, size, "gfx post %d effects %d notbuilt %d", plan->post, plan->effectsOn, plan->notBuilt[0]);
  if (n < 0 || (size_t)n >= size)
  {
    dst[0] = '\0';
    return 0;
  }
  for (i = 0; i < IW4X32_GFX_OPTION_COUNT; i++)
  {
    int used = snprintf(dst + n, size - (size_t)n, " %s %d", iw4x32_gfx_option_table[i].name, s->value[i]);
    if (used < 0 || (size_t)used >= size - (size_t)n)
    {
      dst[0] = '\0';
      return 0;
    }
    n += used;
  }
  return (size_t)n;
}

// Formats a string listing graphics quality settings for a given level.
size_t iw4x32_gfx_quality_line(int level, char* dst, size_t size)
{
  unsigned int i = 0;
  const struct iw4x32_gfx_quality_row* row;
  int n = 0;

  if (!dst || !size)
  {
    return 0;
  }
  dst[0] = '\0';
  if (!iw4x32_gfx_quality_count(level))
  {
    return 0;
  }
  n = snprintf(dst, size, "quality %d %s:", level, iw4x32_gfx_quality_label(level));
  if (n < 0 || (size_t)n >= size)
  {
    dst[0] = '\0';
    return 0;
  }
  i = 0;
  while ((row = iw4x32_gfx_quality_row(level, &i)) != NULL)
  {
    int used = snprintf(dst + n, size - (size_t)n, " +set %s %s", row->dvar, row->value);
    if (used < 0 || (size_t)used >= size - (size_t)n)
    {
      dst[0] = '\0';
      return 0;
    }
    n += used;
  }
  return (size_t)n;
}
