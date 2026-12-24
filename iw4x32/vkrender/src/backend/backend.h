#ifndef IW4X32_BACKEND_H
#define IW4X32_BACKEND_H
// IW4x-32: the renderer backend contract - which renderer is in the process, what it has to
// prove about itself, and how it moves through init / failure / recreation.
//
//
// The ids, the evidence bits and the rules that turn evidence into a backend are the ones in
// iw4x32/reference/renderer_status.json - the same single source that generates
// src/renderer_status.h (the loader<->DLL query ABI) and the DLL's Options -> Video table.
// The rule table below is GENERATED from that json by iw4x32/native/tools/gen_backend_rules.py;
// nobody hand-writes it.
//
// What this file is NOT: a renderer. It draws nothing and loads nothing. It holds the identity
// a backend claims plus the evidence the backend recorded while it was running, and it refuses
// an identity the evidence does not support. A D3D9 -> DXVK-native backend records
// device + loader_dxvk_native and is named D3D9DxvkNative; nothing it does can produce the
// Vulkan id, because the rule that names Vulkan requires vk_active and forbids every D3D9 bit.

#include "../renderer_status.h"

#include <stddef.h>

// Where a backend slot is in its lifecycle. IW4x32_BACKEND_PENDING is the state before any
// backend has been chosen: the status still answers, and it names Unknown.
enum
{
  IW4X32_BACKEND_PENDING = 0,      // named, not started yet
  IW4X32_BACKEND_INITIALIZING = 1, // init entered, not finished: identity is not claimed yet
  IW4X32_BACKEND_ACTIVE = 2,       // initialized and drawing
  IW4X32_BACKEND_FAILED = 3,       // init failed; the report names the fallback
  IW4X32_BACKEND_RETIRED = 4       // torn down (vid_restart path), a replacement may follow
};

// Calls a backend reports itself. The point of counting them is a check that can tell a direct
// Vulkan frame from a DXVK frame: VK_* only ever moves in a direct backend, D3D9_* only in one
// that answers d3d9.dll. A backend that never reports a call cannot claim a frame.
enum iw4x32_backend_call
{
  IW4X32_CALL_VK_INSTANCE = 0,   // a Vulkan instance the backend made itself
  IW4X32_CALL_VK_DEVICE = 1,     // a logical device of its own
  IW4X32_CALL_VK_SURFACE = 2,    // a surface on the native window
  IW4X32_CALL_VK_SWAPCHAIN = 3,  // a swapchain it presents through
  IW4X32_CALL_VK_PRESENT = 4,    // a frame it presented itself
  IW4X32_CALL_VK_DRAW = 5,       // a draw call it issued
  IW4X32_CALL_VK_CLEAR = 6,      // a clear it issued
  IW4X32_CALL_VK_READBACK = 7,   // a frame it read back out of its own swapchain
  IW4X32_CALL_D3D9_CREATE = 8,   // Direct3DCreate9 / Ex was called
  IW4X32_CALL_D3D9_DEVICE = 9,   // an IDirect3DDevice9 exists
  IW4X32_CALL_D3D9_PRESENT = 10, // a frame went to the screen through a D3D9 device
  IW4X32_CALL_DXVK_LOAD = 11,    // a DXVK library was loaded for rendering
  IW4X32_CALL_COUNT
};

// What a backend says about itself before the evidence is looked at. name is what the command
// line and the logs use; label is the player-facing wording, and for a backend that is not
// finished it stays "(Beta)".
struct iw4x32_backend
{
  const char* name;    // "direct_vulkan", "d3d9_dxvk" - stable, machine-readable
  unsigned int id;     // IW4X32_RS_BACKEND_* it wants to be
  const char* label;   // the Options -> Video wording
  unsigned int init;     // IW4X32_RS_EV_* it must have recorded before its init can succeed
  unsigned int runCalls; // (1 << IW4X32_CALL_*) bits: it is only believed while it reports these
                         // calls itself - a backend that stopped drawing stops being credited
};

// The answer to "which renderer is in this process right now, and what proves it".
struct iw4x32_backend_report
{
  unsigned int state;                                    // IW4X32_BACKEND_*
  unsigned int backendId;                                // IW4X32_RS_BACKEND_* proven by the evidence
  unsigned int claimedId;                                // the id the selected backend asked for
  int claimOk;                                           // 0 when the evidence does not support it
  unsigned int evidence;                                 // IW4X32_RS_EV_* seen in this run
  char name[32];                                         // selected backend name, empty when pending
  char label[IW4X32_RS_QUERY_DXVK_CHARS];                // wording of backendId
  char vkDevice[IW4X32_RS_QUERY_DXVK_CHARS];             // the Vulkan device that answered, empty if none
  char dxvk[IW4X32_RS_QUERY_DXVK_CHARS];                 // what was loaded as DXVK, empty when nothing was
  unsigned int calls[IW4X32_CALL_COUNT];
};

#define IW4X32_BACKEND_MAX 8

// Register the backends this tree knows about: the one the loader runs today (d3d9.dll answered
// by DXVK-native) and the direct Vulkan backend under construction. Registering one is not
// selecting one - see iw4x32_backend_select. Returns how many are registered, or -1 if the table
// could not take them all.
int iw4x32_backend_register_builtins(void);

// The backend table. Registration is not a claim: it says a backend exists in this build.
// Returns the slot, or -1 when the table is full or the entry is not a complete name/id pair.
int iw4x32_backend_register(const struct iw4x32_backend* backend);
const struct iw4x32_backend* iw4x32_backend_find(const char* name);
int iw4x32_backend_count(void);

// Pick the backend for this process (default: the one built into the loader, or the fallback
// when the player asked for a backend this build does not have). Leaves the slot PENDING - a
// name on the command line is not evidence, so the status still says Unknown until it inits.
// Returns 0 on a match, -1 when neither the name nor the fallback exists.
int iw4x32_backend_select(const char* name, const char* fallbackName);
const char* iw4x32_backend_selected(void);

// The name a slot fell back to when its init failed ("" when there is none). The caller starts
// that backend after a failure - it is not started by itself.
const char* iw4x32_backend_fallback(void);

// The lifecycle. init_begin moves PENDING/RETIRED -> INITIALIZING and clears the evidence of
// the run that just ended (per-run evidence: a recreated backend has to prove itself again).
// init_done(ok) is the contract's gate: on ok it checks the selected backend's `init` bits and
// only then goes ACTIVE; on failure it goes FAILED and names a fallback, so a failed Vulkan
// init can be reported as "the D3D9/DXVK path is what is drawing" instead of a blank screen.
// Both write a report when `out` is given. Returns 0 when the backend initialized, 1 when it
// failed but a fallback is registered (the caller starts that one - iw4x32_backend_fallback
// names it), -1 when nothing was selected or the step came out of order.
int iw4x32_backend_init_begin(struct iw4x32_backend_report* out);
int iw4x32_backend_init_done(int ok, struct iw4x32_backend_report* out);
// vid_restart: tear the old one down and start the same backend again. The evidence and the
// counters start empty; the identity is only re-claimed when the new device answers.
int iw4x32_backend_recreate_begin(struct iw4x32_backend_report* out);

// Evidence and counters, called by the backend while it works. iw4x32_backend_note_dxvk keeps
// the file name of what was loaded as DXVK (the path stays out of it), so the status can say
// DXVK rather than guess it. A call note for a backend that is not ACTIVE still counts (it
// happened), it just cannot make the identity claim.
void iw4x32_backend_evidence(unsigned int bit);
void iw4x32_backend_call(unsigned int call);
void iw4x32_backend_note_dxvk(const char* file);
void iw4x32_backend_note_vk_device(const char* name);

// The current status. backendId is the rule table's answer for the evidence seen so far - a
// selected backend that cannot prove itself is reported as what the evidence says, not as what
// it asked to be called (that is the case that used to let a DXVK frame be called Vulkan).
void iw4x32_backend_report(struct iw4x32_backend_report* out);

// The same status as one log line: "backend name direct_vulkan state active id 0 ...".
// Returns the line length, 0 when the buffer is too small.
size_t iw4x32_backend_line(char* dst, size_t size);

// The rule table from the reference json: which backend do these evidence bits name?
unsigned int iw4x32_backend_rule(unsigned int evidence);
// One row of that table, for the report and the checks (index past the table -> 0). The row's
// reason, the bits it needs, the bits it forbids and the backend it names.
int iw4x32_backend_rule_at(unsigned int index, char* what, size_t whatSize, unsigned int* all,
                           unsigned int* notBits, unsigned int* backendId);
// How many rows / backend ids that table holds, so a check can walk it instead of trusting a count
// compiled into itself.
unsigned int iw4x32_backend_rule_count(void);
unsigned int iw4x32_backend_label_count(void);
// The wording of a backend id, from the same json.
const char* iw4x32_backend_label(unsigned int backendId);

#endif
