// IW4x-32: the renderer backend contract - selection, identity, the init / failure / recreation
// lifecycle, and the evidence a backend has to leave behind before it may be named.
//
//
// It renders nothing. It is the thing that decides, and can be asked, which renderer is drawing:
// the row set from iw4x32/reference/renderer_status.json (see rules_gen.h) names a backend from
// what the process PROVED, so a backend is never named because the command line asked for it.
// The evidence of every registered backend is OR-ed together before the rules run: a D3D9 device
// anywhere in the process forbids the Vulkan row, even when a Vulkan device exists next to it.
//
// The default game renderer keeps its behaviour: nothing here changes what the loader answers
// d3d9.dll with. It only makes the answer sayable.

#include "backend.h"
#include "rules_gen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(IW4X32_RS_BACKEND_UNKNOWN < IW4X32_RS_LABEL_COUNT, "the labels table must cover Unknown");

struct backend_slot
{
  struct iw4x32_backend backend; // a copy: the name/label strings must outlive the registration
  unsigned int state;            // IW4X32_BACKEND_*
  unsigned int evidence;         // IW4X32_RS_EV_* proved by the run that is running now
  unsigned int calls[IW4X32_CALL_COUNT];
  char dxvk[IW4X32_RS_QUERY_DXVK_CHARS]; // what this backend loaded as DXVK ("" = nothing)
  char vkDevice[IW4X32_RS_QUERY_DXVK_CHARS]; // the Vulkan device that answered
};

static struct backend_slot g_slots[IW4X32_BACKEND_MAX];
static unsigned int g_used;
static int g_selected = -1; // the backend this process is running (or tried to run)
static int g_fallback = -1; // what to fall back to when the selected one fails to init

// Returns a string name corresponding to a given backend state enumeration value.
static const char* state_name(unsigned int state)
{
  switch (state)
  {
  case IW4X32_BACKEND_INITIALIZING: return "initializing";
  case IW4X32_BACKEND_ACTIVE: return "active";
  case IW4X32_BACKEND_FAILED: return "failed";
  case IW4X32_BACKEND_RETIRED: return "retired";
  default: return "pending";
  }
}

// Retrieves a pointer to a backend slot at a given index, returning NULL if the index is out of bounds.
static struct backend_slot* slot(int index)
{
  return (index >= 0 && index < (int)g_used) ? &g_slots[index] : NULL;
}

// Returns a pointer to the currently selected backend slot.
static struct backend_slot* selected(void)
{
  return slot(g_selected);
}

// Registers a backend, returning an error if the backend is invalid, already exists, or if the maximum number of
// backends is reached.
int iw4x32_backend_register(const struct iw4x32_backend* backend)
{
  if (!backend || !backend->name || !*backend->name || !backend->label || !*backend->label)
    return -1;
  if (g_used >= IW4X32_BACKEND_MAX)
    return -1;

  // A name twice is a bug, not a second backend: the second registration would shadow the first.
  for (unsigned int i = 0; i < g_used; i++)
    if (strcmp(g_slots[i].backend.name, backend->name) == 0)
      return -1;

  struct backend_slot* s = &g_slots[g_used];
  memset(s, 0, sizeof(*s));
  s->backend = *backend;
  s->state = IW4X32_BACKEND_PENDING;
  g_used++;
  return (int)(g_used - 1);
}

// Searches an array of registered backends by name and returns a pointer to the matching backend structure.
const struct iw4x32_backend* iw4x32_backend_find(const char* name)
{
  if (!name)
    return NULL;
  for (unsigned int i = 0; i < g_used; i++)
    if (strcmp(g_slots[i].backend.name, name) == 0)
      return &g_slots[i].backend;
  return NULL;
}

// The two backends this tree knows about. Registering them is not selecting one: it says the
// build can run them, and gives the status something to name.
static const struct iw4x32_backend g_builtins[] =
{
  // What the loader runs today: d3d9.dll answered by DXVK-native, Vulkan under a D3D9 device.
  // Its identity says exactly that - the Vulkan row of the rule table forbids the D3D9 bits it
  // has to record, so no evidence can make this one read as native Vulkan.
  { "d3d9_dxvk", IW4X32_RS_BACKEND_D3D9DXVKNATIVE, "DX9 -> Vulkan (DXVK-native)",
    IW4X32_RS_EV_NATIVE_LOADER | IW4X32_RS_EV_LOADER_DXVK_NATIVE | IW4X32_RS_EV_DEVICE,
    1u << IW4X32_CALL_D3D9_PRESENT },
  // The backend this epic is building. It claims Vulkan only with a Vulkan instance, device,
  // surface and swapchain of its own recorded, and the rule table still refuses the name if any
  // D3D9 device showed up in the same process. Beta wording until its acceptance is met.
  { "direct_vulkan", IW4X32_RS_BACKEND_VULKAN, "Native Vulkan (Beta)",
    IW4X32_RS_EV_NATIVE_LOADER | IW4X32_RS_EV_VULKAN_ACTIVE,
    1u << IW4X32_CALL_VK_PRESENT },
};

// Registers every built-in backend and stops with an error if one is refused.
int iw4x32_backend_register_builtins(void)
{
  for (unsigned int i = 0; i < sizeof(g_builtins) / sizeof(g_builtins[0]); i++)
    if (iw4x32_backend_register(&g_builtins[i]) < 0)
      return -1;
  return (int)g_used;
}

// Retrieves the name of the fallback backend slot, returning an empty string if the slot is not set.
const char* iw4x32_backend_fallback(void)
{
  struct backend_slot* s = slot(g_fallback);
  return s ? s->backend.name : "";
}

// Returns the current count of used backends.
int iw4x32_backend_count(void)
{
  return (int)g_used;
}

// Determines a backend by checking if the provided evidence matches any defined rule.
unsigned int iw4x32_backend_rule(unsigned int evidence)
{
  for (unsigned int r = 0; r < IW4X32_RS_RULE_COUNT; r++)
  {
    const struct iw4x32_rs_rule* rule = &iw4x32_rs_rules[r];
    if ((evidence & rule->all) == rule->all && (evidence & rule->notBits) == 0)
      return rule->backend;
  }
  return IW4X32_RS_BACKEND_UNKNOWN; // no row matched: say nothing rather than guess
}

// Populates output parameters with rule data from a specified index if the index is valid.
int iw4x32_backend_rule_at(unsigned int index, char* what, size_t whatSize, unsigned int* all,
                           unsigned int* notBits, unsigned int* backendId)
{
  if (index >= IW4X32_RS_RULE_COUNT)
    return 0;
  const struct iw4x32_rs_rule* rule = &iw4x32_rs_rules[index];
  if (what)
    snprintf(what, whatSize, "%s", rule->what);
  if (all)
    *all = rule->all;
  if (notBits)
    *notBits = rule->notBits;
  if (backendId)
    *backendId = rule->backend;
  return 1;
}

// Returns the total number of rule types defined for the backend.
unsigned int iw4x32_backend_rule_count(void)
{
  return IW4X32_RS_RULE_COUNT;
}

// Returns the total count of render labels defined for the backend.
unsigned int iw4x32_backend_label_count(void)
{
  return IW4X32_RS_LABEL_COUNT;
}

// Returns the label string for a given backend ID, defaulting to an unknown label if the ID is out of range.
const char* iw4x32_backend_label(unsigned int backendId)
{
  return backendId < IW4X32_RS_LABEL_COUNT ? iw4x32_rs_labels[backendId] : iw4x32_rs_labels[IW4X32_RS_BACKEND_UNKNOWN];
}

// Selects a backend slot, prioritizing a specified name and falling back to another if the first is unavailable.
int iw4x32_backend_select(const char* name, const char* fallbackName)
{
  const struct iw4x32_backend* want = iw4x32_backend_find(name);
  const struct iw4x32_backend* fallback = fallbackName ? iw4x32_backend_find(fallbackName) : NULL;
  int wantSlot = -1, fallbackSlot = -1;

  for (unsigned int i = 0; i < g_used; i++)
  {
    if (want && strcmp(g_slots[i].backend.name, want->name) == 0)
      wantSlot = (int)i;
    if (fallback && strcmp(g_slots[i].backend.name, fallback->name) == 0)
      fallbackSlot = (int)i;
  }

  // Asking for a backend this build does not have is not an error the player should feel: the
  // fallback runs instead, and its own init decides what the status will say.
  if (wantSlot < 0 && fallbackSlot < 0)
    return -1;
  g_selected = wantSlot >= 0 ? wantSlot : fallbackSlot;
  g_fallback = fallbackSlot;

  // A name on a command line proves nothing: the report keeps naming Unknown until the backend
  // initializes, and it stays PENDING so an init that never ran is visible as such.
  struct backend_slot* s = selected();
  if (s && s->state != IW4X32_BACKEND_ACTIVE)
    s->state = IW4X32_BACKEND_PENDING;
  return 0;
}

// Returns the name of the currently selected backend slot.
const char* iw4x32_backend_selected(void)
{
  struct backend_slot* s = selected();
  return s ? s->backend.name : "";
}

// Clear the run: the CALL counters belong to the device that is up now, not to the last one.
// The evidence bits do NOT: they are facts about this process, observed once. Clearing them when a
// backend (re)initializes hid the D3D9 device the engine had already made (the game makes its device
// long before a Vulkan attach runs), so the loader's own line was one step from naming a run
// "Native Vulkan (Beta)" while a D3D9 device was still drawing it - the exact hole the rule table
// exists to close (2026-11-13, read off the r_backend vulkan run's evidence 0xA0).
static void reset_run(struct backend_slot* s)
{
  memset(s->calls, 0, sizeof(s->calls));
  s->vkDevice[0] = '\0'; // the device name is re-read from the device that answers now
}

// Checks if the current backend state matches the expected state, returning an error if the lifecycle step is out
// of order.
static int begin_run(struct iw4x32_backend_report* out, unsigned int from)
{
  struct backend_slot* s = selected();
  if (!s)
    return -1;
  if (s->state != from)
    return -1; // a lifecycle step out of order is a caller bug; say so by refusing it

  reset_run(s);
  s->state = IW4X32_BACKEND_INITIALIZING;
  if (out)
    iw4x32_backend_report(out);
  return 0;
}

// Initializes the backend report structure by calling begin_run with a pending status.
int iw4x32_backend_init_begin(struct iw4x32_backend_report* out)
{
  return begin_run(out, IW4X32_BACKEND_PENDING);
}

// Resets the backend state to retired because the device may have been removed and needs reinitialization.
int iw4x32_backend_recreate_begin(struct iw4x32_backend_report* out)
{
  // vid_restart: the old device is gone before the new one is made. The backend being recreated
  // retires where it needs to be - an init that failed is retried, and the game keeps its screen
  // by falling back to the default renderer. Whatever the old one proved stops counting, so a
  // recreated backend has to bring its own device, surface and swapchain up again.
  struct backend_slot* s = selected();
  if (!s)
    return -1;
  if (s->state == IW4X32_BACKEND_ACTIVE || s->state == IW4X32_BACKEND_FAILED)
    s->state = IW4X32_BACKEND_RETIRED;
  return begin_run(out, IW4X32_BACKEND_RETIRED);
}

// Updates the backend state based on initialization success and reports the current drawing evidence.
int iw4x32_backend_init_done(int ok, struct iw4x32_backend_report* out)
{
  struct backend_slot* s = selected();
  if (!s || s->state != IW4X32_BACKEND_INITIALIZING)
    return -1;

  if (ok && (s->evidence & s->backend.init) != s->backend.init)
    ok = 0; // it claimed success without proving what its own contract asks for

  if (!ok)
  {
    // A failed init is a state, not a lost status: the report still answers with what the
    // evidence says is drawing. If a fallback exists, the caller is pointed at it (PENDING -
    // the fallback has to initialize and prove itself too).
    s->state = IW4X32_BACKEND_FAILED;
    if (out)
      iw4x32_backend_report(out);
    return (g_fallback >= 0 && g_fallback != g_selected) ? 1 : -1;
  }

  s->state = IW4X32_BACKEND_ACTIVE;
  if (out)
    iw4x32_backend_report(out);
  return 0;
}

// Sets a specific bit in the evidence field of the currently selected backend slot.
void iw4x32_backend_evidence(unsigned int bit)
{
  struct backend_slot* s = selected();
  if (s)
    s->evidence |= bit;
}

// Increments a counter for a specific call index if a backend slot is selected and the call index is within the
// defined count.
void iw4x32_backend_call(unsigned int call)
{
  struct backend_slot* s = selected();
  if (s && call < IW4X32_CALL_COUNT)
    s->calls[call]++;
}

// The DXVK file name only, never its path - the status has to say "DXVK" without leaking where
// it lives (the same rule the renderer status report already follows).
static void copy_short(char* dst, size_t size, const char* src)
{
  if (!src)
  {
    dst[0] = '\0';
    return;
  }
  const char* base = strrchr(src, '/');
  snprintf(dst, size, "%s", base ? base + 1 : src);
}

// Records that the given DXVK file was loaded, counts the load and marks it as evidence for the selected backend.
void iw4x32_backend_note_dxvk(const char* file)
{
  struct backend_slot* s = selected();
  if (!s)
    return;
  copy_short(s->dxvk, sizeof(s->dxvk), file);
  iw4x32_backend_call(IW4X32_CALL_DXVK_LOAD);
  iw4x32_backend_evidence(IW4X32_RS_EV_LOADER_DXVK_NATIVE);
}

// Copies a provided string to the vkDevice field of the currently selected backend slot.
void iw4x32_backend_note_vk_device(const char* name)
{
  struct backend_slot* s = selected();
  if (s)
    copy_short(s->vkDevice, sizeof(s->vkDevice), name);
}

// Aggregates evidence and call counts from all backends and determines the final backend ID and claim status.
void iw4x32_backend_report(struct iw4x32_backend_report* out)
{
  if (!out)
    return;

  memset(out, 0, sizeof(*out));
  out->backendId = IW4X32_RS_BACKEND_UNKNOWN;
  out->claimedId = IW4X32_RS_BACKEND_UNKNOWN;
  out->claimOk = 0;

  // Evidence and calls are the whole process's: a D3D9 device left by any backend - including
  // one that is not selected any more - keeps the Vulkan row out of reach.
  for (unsigned int i = 0; i < g_used; i++)
  {
    out->evidence |= g_slots[i].evidence;
    for (unsigned int c = 0; c < IW4X32_CALL_COUNT; c++)
      out->calls[c] += g_slots[i].calls[c];
    if (g_slots[i].dxvk[0] && !out->dxvk[0])
      snprintf(out->dxvk, sizeof(out->dxvk), "%s", g_slots[i].dxvk);
    if (g_slots[i].vkDevice[0] && !out->vkDevice[0])
      snprintf(out->vkDevice, sizeof(out->vkDevice), "%s", g_slots[i].vkDevice);
  }

  struct backend_slot* s = selected();
  if (s)
  {
    out->state = s->state;
    out->claimedId = s->backend.id;
    snprintf(out->name, sizeof(out->name), "%s", s->backend.name);
  }
  else
    out->state = IW4X32_BACKEND_PENDING;

  out->backendId = iw4x32_backend_rule(out->evidence);

  // A claim stands only when the evidence names exactly what the backend asked to be called: the
  // state is ACTIVE, it is reporting its own drawing calls, and the rule table agrees. A
  // backend that asks for a name the evidence forbids (Vulkan over a D3D9 device) is reported as
  // what the evidence says instead, with claim 0 - which is what the checks read.
  int claim = s && s->state == IW4X32_BACKEND_ACTIVE && out->backendId == s->backend.id;
  for (unsigned int c = 0; claim && c < IW4X32_CALL_COUNT; c++)
    if ((s->backend.runCalls & (1u << c)) && !s->calls[c])
      claim = 0; // it claims a backend it is not currently drawing for
  out->claimOk = claim ? 1 : 0;
  if (!out->claimOk)
    out->claimedId = out->backendId; // nothing is being claimed: the evidence is the answer
  snprintf(out->label, sizeof(out->label), "%s", iw4x32_backend_label(out->backendId));
}

// Formats and returns a string detailing the backend's name, state, and various call counts.
size_t iw4x32_backend_line(char* dst, size_t size)
{
  struct iw4x32_backend_report r;
  iw4x32_backend_report(&r);

  char name[40];
  snprintf(name, sizeof(name), "%s", r.name[0] ? r.name : "none");

  int n = snprintf(dst, size,
                   "backend name %s state %s id %d claimed %d claim %d evidence 0x%X "
                   "label \"%s\" vkdevice \"%s\" dxvk \"%s\" "
                   "vk_instance %u vk_device %u vk_surface %u vk_swapchain %u vk_present %u "
                   "vk_draw %u vk_clear %u vk_readback %u d3d9_create %u d3d9_device %u "
                   "d3d9_present %u dxvk_load %u",
                   name, state_name(r.state), r.backendId, r.claimedId, r.claimOk, r.evidence, r.label,
                   r.vkDevice, r.dxvk,
                   r.calls[IW4X32_CALL_VK_INSTANCE], r.calls[IW4X32_CALL_VK_DEVICE],
                   r.calls[IW4X32_CALL_VK_SURFACE], r.calls[IW4X32_CALL_VK_SWAPCHAIN],
                   r.calls[IW4X32_CALL_VK_PRESENT], r.calls[IW4X32_CALL_VK_DRAW],
                   r.calls[IW4X32_CALL_VK_CLEAR], r.calls[IW4X32_CALL_VK_READBACK],
                   r.calls[IW4X32_CALL_D3D9_CREATE], r.calls[IW4X32_CALL_D3D9_DEVICE],
                   r.calls[IW4X32_CALL_D3D9_PRESENT], r.calls[IW4X32_CALL_DXVK_LOAD]);
  return (n > 0 && (size_t)n < size) ? (size_t)n : 0;
}
