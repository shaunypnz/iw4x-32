/* IW4x-32: vkrender_hook.c - the exe's Direct3DCreate9 import, taken over for r_backend=vulkan.
 *
 * x64_boundary.json records WHICH import the renderer takes over, in WHICH exe (its sha256), and the
 * original bytes at the slot and at the thunk the engine's calls actually reach: the x64 linker routes
 * every imported function through a `jmp [rip+..]` thunk, so the exe holds one pointer for both of its
 * call sites and replacing that pointer answers both of them. Nothing is patched into the game's code,
 * which is why step 1 can be reverted by a plain process restart.
 *
 * This file does the handover and nothing else. It does not decide on a backend at startup: the
 * component that takes the import (IW4x32Vk.cpp) installs a policy, and the stub below asks it each
 * time the game asks for its renderer - a start with r_backend d3d9 therefore gets the runtime's own
 * Direct3DCreate9, through one jmp thunk of ours. And it does not fall back once asked: when the
 * Vulkan device cannot be opened the answer is NULL, the game's own "Couldn't initialize Direct3D 9"
 * path runs, and the reason is the log line above it. A renderer that quietly turned into a different
 * one is how a broken build ships.
 */
#include "vkrender.h"

#include <stdio.h>
#include <string.h>

/* what the exe's Direct3DCreate9 looks like to us: one UINT in, one interface pointer out. On x64
 * there is one calling convention, so this is the whole signature - no WINAPI, no arity. */
typedef void* (*vkrender_create9)(u32 sdk_version);

/* the slot we took and what it held: kept so vkrender_uninstall() can put the runtime back, and so a
 * second install of the same slot is a no-op rather than a chain through ourselves */
static void** vkrender_slot;
static vkrender_create9 vkrender_previous;
static vkrender_policy_fn vkrender_policy;
/* IW4x-32: the r_shadowQuality ask, installed by the component and clamped on this side too: the
 * level indexes lighting_math.h's tables, which stop at 3, and nothing that reaches this C half
 * gets to index past them. */
static vkrender_shadow_quality_fn vkrender_shadow_quality_policy;
/* IW4x-32: who answered the game's Direct3DCreate9 - -1 nobody yet, 0 the runtime (D3D9 / DXVK),
 * 1 our IDirect3D9. The main menu says it out loud (UpscalePass.cpp), so "which renderer am I on" is
 * what happened, not what r_backend asked for. */
static volatile long vkrender_answer = -1;

// Returns what the last Direct3DCreate9 call was answered with.
int vkrender_answered(void)
{
  return (int)vkrender_answer;
}

// Sets the global policy function used by the rendering module.
void vkrender_set_policy(vkrender_policy_fn policy)
{
  vkrender_policy = policy;
}

/* IW4x-32: the r_shadowQuality level, asked the way r_backend is: at the call, from the dvar the
 * component holds, so a `+set r_shadowQuality N` the game applies after this DLL was loaded is
 * answered without anybody pushing a copy of it. 0 with no policy: the stock look. */
void vkrender_set_shadow_quality_policy(vkrender_shadow_quality_fn policy)
{
  vkrender_shadow_quality_policy = policy;
}

// Retrieves the shadow quality level, clamping the result between 0 and 3 if a policy is set.
int vkrender_shadow_quality(void)
{
  int level;

  if (!vkrender_shadow_quality_policy)
    return 0;

  level = vkrender_shadow_quality_policy();

  return level < 0 ? 0 : (level > 3 ? 3 : level);
}

// Intercepts calls to Direct3DCreate9, routing them to a previous function or a custom implementation based on a
// policy check.
static void* vkrender_create9_stub(u32 sdk_version)
{
  void* renderer;

  /* r_backend says d3d9 (or nobody said anything): hand the call to the function the slot held
   * before we took it, which is the one the game would have called. Asked at the call, not at
   * startup, because the game applies its own command line after this DLL was loaded. */
  if (!vkrender_policy || !vkrender_policy())
  {
    vkrender_log("vkrender: r_backend d3d9, Direct3DCreate9(%u) answered by the runtime", sdk_version);
    vkrender_answer = 0;
    return vkrender_previous ? vkrender_previous(sdk_version) : NULL;
  }

  renderer = vkrender_direct3d_create9(sdk_version);
  vkrender_answer = renderer ? 1 : 0;

  vkrender_log("vkrender: Direct3DCreate9(%u) %s", sdk_version,
               renderer ? "answered with our IDirect3D9" : "refused, see the line above");
  return renderer;
}

/* The renderer's own name. check_x64_vk.py's dll gate searches the built binary for this string, so
 * "the DLL built" can never quietly mean "the renderer was left out of the build" - and this is the
 * one function whose address nothing takes, which is why it is also printed by vkrender_install. */
const char* vkrender_version(void)
{
  return IW4X32_VKRENDER_MARKER;
}

// Hooks an import address table entry to redirect a function call to a custom stub.
int vkrender_take_import(void** iat_slot, void** previous, char* why, size_t why_length)
{
  DWORD old;

  if (!iat_slot)
  {
    if (why && why_length)
    {
      why[0] = '\0';
    }
    return 0;
  }
  if (vkrender_slot == iat_slot)
  {
    if (previous)
    {
      *previous = (void*)vkrender_previous;
    }
    return 1;
  }

  /* The import table lives in a read-only page: the loader wrote it once when it bound the image and
   * nothing since may. Take the protection off, write, put it back - leaving the page writable would
   * keep it dirty (and copy-on-write per process) for the life of the game. */
  if (!VirtualProtect(iat_slot, sizeof(void*), PAGE_READWRITE, &old))
  {
    if (why && why_length)
    {
      snprintf(why, why_length, "VirtualProtect(%p) failed (%lu)", (void*)iat_slot,
               (unsigned long)GetLastError());
    }
    return 0;
  }
  vkrender_previous = (vkrender_create9)(uintptr_t)*iat_slot;
  *iat_slot = (void*)vkrender_create9_stub;
  VirtualProtect(iat_slot, sizeof(void*), old, &old);
  vkrender_slot = iat_slot;

  if (previous)
  {
    *previous = (void*)vkrender_previous;
  }
  vkrender_log("%s: took d3d9.dll!Direct3DCreate9 at %p (was %p)", IW4X32_VKRENDER_MARKER,
               (void*)iat_slot, (void*)vkrender_previous);
  return 1;
}

// Restores the original memory protection and pointer value for the vkrender_slot.
void vkrender_release_import(void)
{
  DWORD old;

  if (!vkrender_slot)
  {
    return;
  }
  if (VirtualProtect(vkrender_slot, sizeof(void*), PAGE_READWRITE, &old))
  {
    *vkrender_slot = (void*)vkrender_previous;
    VirtualProtect(vkrender_slot, sizeof(void*), old, &old);
    vkrender_log("%s: gave d3d9.dll!Direct3DCreate9 back to %p", IW4X32_VKRENDER_MARKER,
                 (void*)vkrender_previous);
  }
  vkrender_slot = NULL;
  vkrender_previous = NULL;
}
