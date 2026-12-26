// IW4x-32: vk_d3d9.c - our own IDirect3D9 + IDirect3DDevice9: the answer a run with
// `r_backend vulkan` gives the engine's Direct3DCreate9 (phase 5.1a).
//
// Why an object and not a library: iw4x.exe imports exactly one D3D9 function (Direct3DCreate9, IAT
// 0x006D74D0, call sites 0x004EEF86 / 0x0050740B) and reaches everything else through COM calls on
// the objects it keeps (iw4x32/reference/vulkan_boundary.json). So "no D3D9 in the frame path" is an
// object question, not a loader trick: the engine's 0x066DEF84 / 0x066DEF88 hold THESE objects, and
// its vtable calls land here. No d3d9.dll, no DXVK, no wined3d, no proxy.
//
// What every slot does in this step: it counts its call and answers. The slots the renderer must
// believe before it will create a device - the adapter probe (adapter count, mode list, display
// mode, format support, MSAA, depth/stencil match, device caps, monitor, card name) are answered for
// real, from the loader's Vulkan physical device and the display state the game itself asked for.
// The device answers the resource and state calls with objects of the interface the call names
// (nothing sits behind them yet: no VkImage, no buffer), which is what lets the engine get as far as
// its menu with a black frame instead of dying on a NULL. A slot the boundary file names no method
// for answers E_NOTIMPL and logs `vkdev unimplemented <Interface>.<Method>`.
//
// The table, the per-slot answers and the vtables are GENERATED from that file
// (iw4x32/native/tools/gen_vk_d3d9_slots.py): the object cannot drift from the boundary, and a slot
// the file adds later shows up in the vtable by itself. Every generated entry is an x86 stdcall
// function with the arity the file's signature carries - a wrong argument count would pop the
// game's stack. The three COM base methods of EVERY interface are the hand-written ones below, so
// the sub-objects the device hands out are refcounted and named like the two the engine keeps.
//
// What is deliberately NOT recorded: the backend contract's D3D9 evidence bits
// (IW4X32_CALL_D3D9_CREATE / _DEVICE / _PRESENT). Those say "a frame went through a Direct3D 9
// device", and a call answered here never does. The contract has no bit yet for "a COM device object
// of our own answers" - 5.1b adds one, and until then the honest reading is the one the loader's own
// Vulkan counters give (src/vkrun.c), not a D3D9 bit borrowed to make a line print.
//

#include "vk_d3d9.h"

#include "vk_d3d9_slots.h"

#include "../vkwin_display.h"   // IW4x-32 step 2: the display state, answered off Windows (a d3d9.h
                                 // in this folder would shadow the SDK's whole header set)
#include "../vkwin_frame.h" // IW4x-32: vsync, for the swap chain
#include "../vkrun.h"  // the engine's presents drive the loader's own Vulkan half (vkrun_on_present)
#include "backend.h"   // iw4x32_backend_note_vk_device: name the card the run draws on
#include "vk_res.h"    // 5.1b: the VkImage / VkBuffer behind the objects this file hands out
#include "vk_shader.h" // 5.1c: the byte code the Create*Shader calls hand us, read for real
#include "vk_draw.h"   // 5.1c: the draw state, recorded, and the pipeline each draw resolves to
#include "../vk_present_framegen.h" // IW4x-32: the MVFG ring opens with the target, the present asks it
#include "vk_target.h" // 5.1d: the render pass, the recorded draws, the present, the frame read-back

#include <vulkan/vulkan.h> // the types + PFN typedefs of the adapter probe (no link-time Vulkan)

#include "vk_sys.h" // IW4x-32 step 2: dlopen/pthread on both lines (vk_port.h here, POSIX there)
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* IW4x-32 step 2: three places where a D3D9 struct this file answers is laid out by POINTER SIZE:
 * D3DLOCKED_RECT::pBits (the engine's texture-upload copy destination), D3DLOCKED_BOX::pBits, and
 * D3DPRESENT_PARAMETERS::hDeviceWindow with its Windowed / EnableAutoDepthStencil neighbours. On
 * the 32-bit line all of them were plain adjacent words; here a word read of the present params
 * lands on the HIGH half of the window handle and a word write of pBits leaves the copy's
 * destination null - fault t1796941998 wrote DXT5 rows through exactly such a null. The helpers
 * below are shared by both lines: the branch is the compile-time pointer size, and on Windows the
 * chosen branch is checked against the SDK's own header, so a struct that ever moves out from
 * under this file stops the build instead of the run. The types stay words: the 32-bit line
 * compiles this source with no DirectX headers at all. */
#ifdef _WIN32
#include <d3d9.h> /* the layout, for the compile-time checks only */
typedef char vk_d3d9_lock_bits_guard[(offsetof(D3DLOCKED_RECT, pBits) == (sizeof(void*) == 8 ? 8 : 4)) ? 1
                                     : -1];
typedef char vk_d3d9_pp_guard[(offsetof(D3DPRESENT_PARAMETERS, hDeviceWindow) ==
                                            (sizeof(void*) == 8 ? 32 : 28)) &&
                                      offsetof(D3DPRESENT_PARAMETERS, EnableAutoDepthStencil) ==
                                            (sizeof(void*) == 8 ? 44 : 36)
                                  ? 1
                                  : -1];
#endif

/* pBits: the pointer-sized word after Pitch (the second word on the 32-bit line, +8 here). */
static void vk_d3d9_lock_bits(void* lockedRect, void* bits)
{
  *(void**)((char*)lockedRect + (sizeof(void*) == 8 ? 8 : 4)) = bits;
}

/* hDeviceWindow / EnableAutoDepthStencil, the two present-parameter words this file reads. */
static void* vk_d3d9_pp_window(const u32* presentParams)
{
  return *(void* const*)((const char*)presentParams + (sizeof(void*) == 8 ? 32 : 28));
}

// Extracts a specific 32-bit value from the provided presentation parameters array.
static u32 vk_d3d9_pp_auto_depth(const u32* presentParams)
{
  return *(const u32*)((const char*)presentParams + (sizeof(void*) == 8 ? 44 : 36));
}

// ---- the small part of the D3D9 ABI this object speaks ----
//
// Only the values a stub has to answer with. The layouts are the engine's own: it hands us pointers
// to its D3DDISPLAYMODE / D3DCAPS9 / D3DPRESENT_PARAMETERS and reads the fields back.

#define VK_OK 0L // S_OK / D3D_OK
#define VK_E_NOTIMPL ((HRESULT)0x80004001L)
#define VK_E_NOINTERFACE ((HRESULT)0x80004002L)
#define VK_E_INVALIDARG ((HRESULT)0x80070057L)
#define VK_D3DERR_INVALIDCALL ((HRESULT)0x8876086CL)

// Format ids, taken from deps/dxsdk/Include/d3d9types.h - the header the fork's D3D9 hook table
// builds against, and the one the engine's own bytes follow. The numbers this block carried before
// came from somewhere else: D3DFMT_D24S8 was 103 where that header says 75, D24X8 was 91 where it
// says 77 and D24FS8 was 89 where it says 83, so the depth/stencil question below refused the very
// format the engine named. The compressed formats are fourcc values, not small integers - the engine
// asks about DXT5 as 0x35545844 (its own Create2DTexture line printed that number).
#define VK_D3DFMT_R8G8B8 20
#define VK_D3DFMT_A8R8G8B8 21
#define VK_D3DFMT_X8R8G8B8 22
#define VK_D3DFMT_R5G6B5 23
#define VK_D3DFMT_X1R5G5B5 24
#define VK_D3DFMT_A1R5G5B5 25
#define VK_D3DFMT_A4R4G4B4 26
#define VK_D3DFMT_A8 28
#define VK_D3DFMT_L8 50
#define VK_D3DFMT_A8L8 51
#define VK_D3DFMT_A4L4 52
#define VK_D3DFMT_P8 41
#define VK_D3DFMT_A2B10G10R10 31
#define VK_D3DFMT_A2R10G10B10 35
#define VK_D3DFMT_A16B16G16R16 36
#define VK_D3DFMT_G16R16 34
#define VK_D3DFMT_R16F 111
#define VK_D3DFMT_G16R16F 112
#define VK_D3DFMT_A16B16G16R16F 113
#define VK_D3DFMT_R32F 114
#define VK_D3DFMT_G32R32F 115
#define VK_D3DFMT_A32B32G32R32F 116
#define VK_D3DFMT_Q16W16V16U16 110
#define VK_D3DFMT_X8L8V8U8 62
#define VK_D3DFMT_Q8W8V8U8 63
#define VK_D3DFMT_V8U8 60
#define VK_D3DFMT_D16_LOCKABLE 70
#define VK_D3DFMT_D32 71
#define VK_D3DFMT_D24S8 75
#define VK_D3DFMT_D24X8 77
#define VK_D3DFMT_D16 80
#define VK_D3DFMT_L16 81
#define VK_D3DFMT_D32F_LOCKABLE 82
#define VK_D3DFMT_D24FS8 83
#define VK_D3DFMT_DXT1 0x31545844u // MAKEFOURCC('D','X','T','1')
#define VK_D3DFMT_DXT2 0x32545844u
#define VK_D3DFMT_DXT3 0x33545844u
#define VK_D3DFMT_DXT4 0x34545844u
#define VK_D3DFMT_DXT5 0x35545844u
#define VK_D3DFMT_INTZ 0x5A544E49u // MAKEFOURCC('I','N','T','Z')
#define VK_D3DFMT_DF24 0x34324644u // MAKEFOURCC('D','F','2','4')

// D3DRESOURCETYPE, the same header: SURFACE 1, VOLUME 2, TEXTURE 3, VOLUMETEXTURE 4, CUBETEXTURE 5,
// VERTEXBUFFER 6, INDEXBUFFER 7. Here too the old numbers were shifted (TEXTURE 1, SURFACE 5), which
// sent the engine's format questions down the wrong branch and answered a GetDesc with the Type of
// another resource.
#define VK_D3DRTYPE_SURFACE 1
#define VK_D3DRTYPE_VOLUME 2
#define VK_D3DRTYPE_TEXTURE 3
#define VK_D3DRTYPE_VOLUME_TEXTURE 4
#define VK_D3DRTYPE_CUBE_TEXTURE 5
#define VK_D3DRTYPE_VERTEXBUFFER 6
#define VK_D3DRTYPE_INDEXBUFFER 7

// A D3DDISPLAYMODE { Width, Height, RefreshRate, Format }, as the engine lays it out.
struct vk_display_mode
{
  u32 width, height, refresh, format;
};

// The monitor the loader hands out for an adapter - the same handle shape src/window.c gives
// MonitorFromWindow / GetMonitorInfo, so the engine's "which adapter is the primary one" loop finds
// the one it is drawing on.
#define VK_MONITOR_BASE 0x4D000000u

// The engine's two object globals in the reference exe (the boundary file's `objects` section): the
// IDirect3D9 and the device it keeps. Reading them from inside the run says, in the run's own words,
// that the objects the engine holds are ours - which is the claim of this step.
#define VK_GLOBAL_D3D9 0x066DEF84u
#define VK_GLOBAL_DEVICE 0x066DEF88u

// ---- the objects ----

static struct vk_d3d9_cost g_cost; // what the buffer Unlocks cost (vk_d3d9_cost)

// A buffer this big keeps a copy of what its VkBuffer holds (see `shadow`).
#ifndef VK_D3D9_SHADOW_MIN
#define VK_D3D9_SHADOW_MIN (256u * 1024u)
#endif

struct vk_d3d9_obj
{
  void** vtable; // COM: the first word, the engine calls through it
  u32 ref;
  u32 iface; // index into vk_d3d9_iface_names
  u32 alive; // 1 while the slot is handed out
  // What the object was made with, so a GetDesc/LockRect/Lock can answer instead of leaving the
  // engine's out pointer untouched. 0 on an object no create call sized.
  u32 w, h;   // an extent (a texture, a surface); 0 for a buffer
  u32 depth;  // a volume's depth (0 for everything else)
  u32 format; // the D3DFORMAT the create call named
  u32 bytes;  // a vertex/index buffer's length
  u32 levels; // mip levels asked for (0 = the create call's answer is not known)
  // IW4x-32: a render target of the engine (D3DUSAGE_RENDERTARGET 1 / _DEPTHSTENCIL 2 at its create),
  // and for a surface out of a texture: that texture, the image it had, and which level of it.
  u32 targetUsage;
  struct vk_d3d9_obj* parent;
  VkImage parentImage;
  u32 parentLevel, parentFace;
  void* bits;    // the memory a Lock/LockRect hands back, owned by the object
  u32 capacity;  // its size
  u32 locked;    // 1 while that memory is handed out
  u32 lockLevel; // which level / face the lock handed back, so the matching Unlock uploads that one
  u32 lockFace;  // the cube face a LockRect(Face, Level) filled
  u32 lockOffset, lockSize; // a buffer Lock's range (SizeToLock 0 = the whole buffer)
  u32 wrote;     // locks of this object the loader took bytes from (the read-back picks among these)
  u32 fillBytes; // what the last one of those fills covered: a lock of half a level cannot prove a
                 // read-back of the whole first window, and a fill of 16 bytes proves 16 bytes
  u32 proved;    // its bytes already came back off the device and were compared (one read-back per
                 // object per run: each one is a queue submission)
  struct vk_d3d9_obj* wroteNext; // the objects with bytes to read back, newest first (bounded list)
  struct vk_d3d9_obj* freeNext; // while the slot is NOT handed out: the free list
  // IW4x-32 (task 556): what the VkBuffer of a big buffer already holds, so an Unlock uploads only the
  // bytes that changed (see vk_d3d9_changed_span). NULL until the first upload of such a buffer.
  void* shadow;
  // IW4x-32: `bits` of such a buffer comes from VirtualAlloc with MEM_WRITE_WATCH, so the pages the
  // engine wrote are known and an Unlock compares those instead of the whole buffer. `watchLost` says
  // an upload failed after the pages were asked for: the next one compares everything.
  u32 watched, watchLost;
  u32 occ; // IW4x-32: an occlusion query's number in the target layer; 0 = none, or another kind of query
  // 5.1b: what this object is on the loader's Vulkan device - a VkImage for a texture, surface or
  // volume, a VkBuffer for a vertex or index buffer. `made` says it exists; a lock fills the mirror
  // above and the matching Unlock copies it into this (src/backend/vk_res.c).
  struct vk_res_slot res;
};

// The objects this file hands out: slot 0 of the first block is the IDirect3D9, slot 1 the device,
// the rest are the sub-objects the device's Create*/Get* calls answer with. The engine keeps these
// pointers, so nothing may move once it was handed out - the storage grows in blocks instead of
// being one fixed pool. Measured, box run n17946698272186249: a fixed pool of 4096 ran out while the
// front end was still loading its textures (CreatePixelShader 1815, CreateTexture 1648, ...), the
// next Create2DTexture got E_NOTIMPL, and iw4x.dll ended the process at its own fatal-error line.
// Blocks are what the engine's own numbers ask for; a slot the engine releases is reused.
#define VK_D3D9_BLOCK 4096
#ifndef VK_D3D9_BLOCKS_MAX
#define VK_D3D9_BLOCKS_MAX 64 // 256k objects: past this a Create* says so out loud
#endif // a test pins it to 1 to show the pool-empty answer it exists to avoid
struct vk_d3d9_block
{
  struct vk_d3d9_block* next;
  struct vk_d3d9_obj* objs;
  u32 count;
};

static struct vk_d3d9_obj g_pool[VK_D3D9_BLOCK]; // block 0, static: the two objects the run keeps
static struct vk_d3d9_block g_block0 = { NULL, g_pool, VK_D3D9_BLOCK };
static struct vk_d3d9_block* g_blocks = &g_block0; // the blocks, oldest first
static struct vk_d3d9_block* g_fill = &g_block0;   // the block new slots come from
static u32 g_fillNext = 2;                         // the next slot in g_fill (0 and 1 are kept below)
static struct vk_d3d9_obj* g_free;                 // slots the engine released, reused first
static u32 g_blocksCount = 1;
// The fill cursor, the block list and the free list, under one lock. The front end creates its
// resources on the thread that walks the fastfiles and lets go of them from the render thread (the
// client's own console names that thread), and one slot handed to two objects is a device the run
// cannot trust. The lock covers the slot bookkeeping only: it is never held across a call into the
// resource layer, whose own lock is the inner one (see the lock in vk_res.c).
static pthread_mutex_t g_poolLock = PTHREAD_MUTEX_INITIALIZER;
static struct vk_d3d9_obj* g_d3d9;   // the object Direct3DCreate9 returns (0x066DEF84's object)
static struct vk_d3d9_obj* g_device; // CreateDevice's answer (0x066DEF88's object), NULL until it answers
// One lock's worth of memory is ceiling-bounded: a bigger request is refused out loud rather than
// answering with a buffer that will not hold the frame.
// IW4x-32: it was 32 MB: a 3072x1728 screen at 150 % render scale asks 46 for one surface, was refused, and
// the game crashed at its start on the NULL. This holds 8K at 200 %.
#define VKD9_LOCK_MAX (576u * 1024u * 1024u)
static u32 g_locks;    // locks answered from the objects' memory
static u32 g_lockPeak; // the biggest one
// What all of those mirrors add up to right now: the engine's own texture memory is what it asks us
// to mirror (no VkImage yet, so the data stays in the object), and a run that reads its front end
// full of textures says so here instead of the process dying on an allocation nobody counted.
static u32 g_mirrorBytes;
static u32 g_mirrorPeak;
static u32 g_poolOut; // objects handed out at once, for the "pool empty" line
static u32 g_calls[VK_D3D9_ROW_COUNT]; // one per (interface, slot) the boundary file lists
static u32 g_unimplemented;            // calls met on a slot the file names no method for
static u32 g_presents;                 // engine presents answered by our device
// IW4x-32 (2026-12-12, live6): the per-call lines (every Lock, every upload, every StretchRect) wrote ~1.5M console
// lines in a 3 min menu run - all printed on the main thread now that queued lines are flushed there - and held the
// menu at 11 presents a second. Each kind now prints its first 32 calls, then one call in 4096 (the counters are
// diagnostics: not atomic, a lost increment only shifts which call is sampled).
#define VK_D3D9_SAMPLE(counter) (++(counter) <= 32u || ((counter) & 4095u) == 0u)
static u32 g_sayLockTex, g_sayLockVol, g_sayLockBuf, g_sayFrame, g_sayFrameRect, g_sayWrote;
// IW4x-32: vsync, as the engine asks for it (r_vsync): D3DPRESENT_INTERVAL_IMMEDIATE = do not wait.
static void vk_d3d9_interval(const void* presentParams)
{
  u32 interval;

  memcpy(&interval, (const char*)presentParams + offsetof(D3DPRESENT_PARAMETERS, PresentationInterval),
         sizeof(interval));
  vkwin_frame_vsync(interval != 0x80000000u);
}

static u32 g_deviceWidth, g_deviceHeight; // the extent CreateDevice / Reset was asked for
static void* g_deviceWindow;           // the HWND the engine handed its device (guest handle)

// The row of an (interface, slot) pair, or -1 when the file lists no method for it.
// IW4x-32: every call of the game asks this, so the answers are kept: the search went through half the
// file's 325 rows each time. 0 = not asked yet; two threads that ask at once store the same answer.
#define VK_D3D9_IFACES 32u
#define VK_D3D9_IFACE_SLOTS 256u
// Determines the row index for a given interface and slot, using a static array for memoization if the inputs are
// valid.
static int vk_d3d9_row(u32 iface, u32 slot)
{
  static short known[VK_D3D9_IFACES][VK_D3D9_IFACE_SLOTS]; // row + 2, so 1 = the file lists none
  const int keep = iface < VK_D3D9_IFACES && slot < VK_D3D9_IFACE_SLOTS;
  int row = -1;
  u32 i;

  if (keep && known[iface][slot])
  {
    return known[iface][slot] - 2;
  }
  for (i = 0; i < VK_D3D9_ROW_COUNT; i++)
  {
    if (vk_d3d9_slot_rows[i].iface == iface && vk_d3d9_slot_rows[i].slot == slot)
    {
      row = (int)i;
      break;
    }
  }
  if (keep)
  {
    known[iface][slot] = (short)(row + 2);
  }
  return row;
}

// Which object the engine called this on. Every object this file hands out lives in one of the
// blocks, and each one names its own interface, so a call on a texture counts against the texture's
// row. The last block that answered is tried first: one frame calls on a handful of objects, and a
// long run may hold a dozen blocks.
static struct vk_d3d9_block* g_lastBlock;

// Finds and returns a specific object within a linked list of object blocks, updating the last block pointer if
// found.
static struct vk_d3d9_obj* vk_d3d9_obj_of(void* self)
{
  struct vk_d3d9_obj* o = (struct vk_d3d9_obj*)self;
  struct vk_d3d9_block* b;

  for (b = g_lastBlock ? g_lastBlock : g_blocks; b; b = b->next)
  {
    if (o >= b->objs && o < b->objs + b->count)
    {
      g_lastBlock = b;
      return o->alive ? o : NULL;
    }
  }
  for (b = g_blocks; b && b != g_lastBlock; b = b->next)
  {
    if (o >= b->objs && o < b->objs + b->count)
    {
      g_lastBlock = b;
      return o->alive ? o : NULL;
    }
  }
  return NULL;
}

static void** vk_d3d9_vtable_of(u32 iface); // the generated vtable of any interface the file names

// Add a block of objects. The engine keeps every pointer it was handed, so a block is never moved
// and never shrunk; the list is capped so a run that creates objects forever says so instead of
// eating the address space.
static struct vk_d3d9_obj* vk_d3d9_block_add(void)
{
  struct vk_d3d9_block* b, *tail;

  if (g_blocksCount >= VK_D3D9_BLOCKS_MAX)
  {
    return NULL;
  }
  b = (struct vk_d3d9_block*)calloc(1, sizeof(*b));
  if (!b)
  {
    return NULL;
  }
  b->objs = (struct vk_d3d9_obj*)calloc(VK_D3D9_BLOCK, sizeof(struct vk_d3d9_obj));
  if (!b->objs)
  {
    free(b);
    return NULL;
  }
  b->count = VK_D3D9_BLOCK;
  for (tail = g_blocks; tail->next; tail = tail->next)
  {
    ;
  }
  tail->next = b;
  g_fill = b;
  g_fillNext = 0;
  g_blocksCount++;
  printf("vkdev pool %u objects (%u blocks)\n", g_blocksCount * VK_D3D9_BLOCK, g_blocksCount);
  fflush(stdout);
  return b->objs;
}

// The next slot: a released one first (the engine releases the textures and shaders it is done with,
// and a menu run makes more objects in total than any fixed pool), then the fill cursor, then a new
// block. NULL only when the block list is at its cap or an allocation failed.
static struct vk_d3d9_obj* vk_d3d9_slot_take_locked(void)
{
  if (g_free)
  {
    struct vk_d3d9_obj* o = g_free;

    g_free = o->freeNext;
    return o;
  }
  while (g_fill)
  {
    if (g_fillNext < g_fill->count)
    {
      return &g_fill->objs[g_fillNext++];
    }
    if (!vk_d3d9_block_add())
    {
      return NULL;
    }
  }
  return NULL;
}

// Retrieves an object from a pool by locking a mutex before and after calling a locked retrieval function.
static struct vk_d3d9_obj* vk_d3d9_slot_take(void)
{
  struct vk_d3d9_obj* o;

  pthread_mutex_lock(&g_poolLock);
  o = vk_d3d9_slot_take_locked();
  pthread_mutex_unlock(&g_poolLock);
  return o;
}

// Hand out an object of that interface (vtable from the generated table, ref 1). NULL when the pool
// cannot grow - which the run says out loud, because a Create* that cannot answer is a renderer stall.
static struct vk_d3d9_obj* vk_d3d9_new(u32 iface)
{
  struct vk_d3d9_obj* o;

  if (iface >= VK_D3D9_IFACE_COUNT)
  {
    return NULL;
  }
  o = vk_d3d9_slot_take();
  if (!o)
  {
    printf("vkdev pool empty - no object left for %s (%u blocks)\n",
           vk_d3d9_iface_names[iface], g_blocksCount);
    fflush(stdout);
    return NULL;
  }
  o->alive = 1;
  o->ref = 1;
  o->iface = iface;
  o->w = o->h = 0;
  o->targetUsage = o->parentLevel = o->parentFace = 0;
  o->parent = NULL;
  o->parentImage = VK_NULL_HANDLE;
  o->depth = 0;
  o->format = 0;
  o->bytes = 0;
  o->levels = 0;
  o->capacity = 0;
  o->locked = 0;
  o->lockLevel = 0;
  o->lockFace = 0;
  o->lockOffset = 0;
  o->lockSize = 0;
  o->wrote = 0;
  o->proved = 0;
  o->wroteNext = NULL;
  o->bits = NULL; // a reused slot never inherits the old object's buffer
  o->shadow = NULL;
  o->freeNext = NULL;
  o->vtable = vk_d3d9_vtable_of(iface);
  g_poolOut++;
  return o;
}

/* ---- the sub-objects the engine fills: a size and a memory it can write into ----
 *
 * Why a counted stub is not enough here (measured, box run n17946492211840101): once CreateDevice
 * answers, the engine's first frames upload data - IDirect3DTexture9.LockRect,
 * IDirect3DVertexBuffer9.Lock, IDirect3DIndexBuffer9.Lock - and those calls answer THROUGH an out
 * pointer. A stub that returns S_OK and leaves ppbData / pLockedRect->pBits untouched hands the
 * engine an uninitialised pointer to write into; that run faulted on the next instruction
 * (exception C0000005, wrote=8, fault=00000000). So the object carries the extent or length it was
 * made with, and a lock hands back the object's own memory. No Vulkan resource is made yet (that is
 * 5.1b): this is the engine's own data, kept where the loader can upload it later.
 */

// The interface indices of the generated table (it sorts the names), for the answers below.
#define VKD9_IF_D3D9 0
#define VKD9_IF_CUBE 2
#define VKD9_IF_DEVICE 3
#define VKD9_IF_IBUFFER 4
#define VKD9_IF_QUERY 6
#define VKD9_IF_SURFACE 9
#define VKD9_IF_SWAPCHAIN 10
#define VKD9_IF_TEXTURE 11
#define VKD9_IF_VBUFFER 12
#define VKD9_IF_VOLUME 15
#define VKD9_IF_VTEXTURE 16

// 5.1b: the resource answers live below the adapter/format probe they read their VkFormat from; the
// create and lock answers above reach them through these two declarations. `write` answers the
// matching Unlock of a lock: it uploads the object's mirror and prints the bytes the engine wrote.
static void vk_d3d9_resource_make(struct vk_d3d9_obj* o);
static void* vk_d3d9_resource_write(struct vk_d3d9_obj* o, int isCube);

// The COM base methods, defined with the object table below. 5.1d's back buffer is one object handed
// out again on every GetBackBuffer, which is what D3D9 does and needs them both this early.
static u32 WINAPI vk_d3d9_AddRef(void* self);
static u32 WINAPI vk_d3d9_Release(void* self);

// 5.1b: the D3D9 geometry of a resource - bytes per pixel, the blocked row of a compressed format,
// the extent and offset of every mip, a cube face's stride - is NOT re-derived here. src/backend/
// vk_res.c owns those numbers because the same numbers decide where the engine's LockRect bytes sit
// in the mirror AND where each level goes in the staging buffer on the way into the VkImage; two
// copies of them is how an upload and a mirror come to disagree.

// A row of a locked rect or box in bytes: the compressed formats are BLOCKED. D3D9 rounds a DXT row
// up to whole 8- (DXT1) or 16-byte (DXT3/5) blocks and the engine's own copy advances by that, so the
// mirror, the staging rows and the VkImage all use the padded row. Measured the wrong way in run
// n17946537021937282 ("vkdev lock texture 64x64 ... pitch 256 bytes 16384" - four times the texture),
// which only wasted a calloc then, but 5.1b uploads that buffer and compares bytes read back out of
// the image, so the row has to be the real one.
static u32 vk_d3d9_pitch(u32 format, u32 width)
{
  return vk_res_pitch(format, width);
}

// One mip's extent: D3D9 never shifts a level below 1 (a 16x32 texture's level 5 is 1x1, not 0), and
// the engine walks the whole chain of a texture created with Levels = 0, so a lock of a small level
// must still answer. Refusing one left the engine's out struct untouched and its own copy read stack
// garbage (run n17946677042147672: a fifth IDirect3DTexture9.LockRect on a 16x32 DXT3 texture, then a
// memcpy fault reading 0x226F0010).
static u32 vk_d3d9_level_size(u32 edge, u32 level)
{
  return vk_res_level_size(edge, level);
}

// The mip levels a texture has: D3D9's rule when the create call asked for 0 ("the whole chain").
// The object table used to answer 1 there, which tells the engine a 16x32 texture has one level -
// the run then locked levels 3 and 4 of it anyway, so the engine counts its own mips and this answer
// only has to agree.
static u32 vk_d3d9_level_count(const struct vk_d3d9_obj* o)
{
  return vk_res_level_count(o->w, o->h, o->levels);
}

// The bytes one level of the object holds, its slices (cube faces, volume slices) included.
static u32 vk_d3d9_level_total(const struct vk_d3d9_obj* o, u32 level)
{
  return vk_res_level_total(&o->res, level);
}

// What the object is as a resource: its extent, chain and slice count, filled by the create answer
// before any memory is sized or any image is made. A reused slot inherits nothing (vk_d3d9_new
// zeroes the geometry), and an object that was never sized has an empty slot, which is what makes a
// lock of it refuse instead of answering with a 0-byte buffer.
static void vk_d3d9_res_geometry(struct vk_d3d9_obj* o, u32 w, u32 h, u32 depth, u32 levels,
                                 u32 arraySize, u32 format)
{
  struct vk_res_slot* s = &o->res;

  o->w = w;
  o->h = h;
  o->depth = depth;
  o->levels = levels;
  o->format = format;
  s->w = w;
  s->h = h;
  s->depth = depth;
  s->levels = vk_d3d9_level_count(o); // the levels the object REALLY has, resolved once here: a
  // create call that asked for 0 means "the whole chain", and vk_res_mip_total / vk_res_level_total
  // read THIS number to size the mirror a lock hands back. Left at 1 (the old line), a Levels = 0
  // texture got a one-level buffer while the engine walked every level of it and copied past the end.
  s->arraySize = depth ? 1u : (arraySize ? arraySize : 1u);
  s->format = format;
}

// Where a level (and, for a cube, a face) starts in the object's memory: the engine locks every mip
// of a texture it made with Levels = 0, and each level gets its own part of the buffer rather than
// all of them landing on top of each other - the loader uploads that buffer, so the chain has to be
// laid out, not smeared. A level the chain does not promise answers at the front of the buffer,
// never past it. The face matters the same way: a cube's six LockRect(Face, Level) calls used to
// write the same six bytes over each other (the run locks six faces of one cube texture).
static void* vk_d3d9_level_bits(struct vk_d3d9_obj* o, u32 level, u32 face)
{
  u32 off = vk_res_level_offset(&o->res, level, face);

  if (off + vk_d3d9_level_total(o, level) > o->capacity)
  {
    return o->bits;
  }
  return (char*)o->bits + off;
}

// The memory a lock hands back: the object's own, sized from the extent or length it was made with.
// malloc'ed because a frame's texture is bigger than the object table can hold; the object owns it
// until the object is released (the release answer frees it - the engine keeps these alive across a
// map change, so nothing here reclaims them early).
static void* vk_d3d9_object_memory(struct vk_d3d9_obj* o)
{
  u32 bytes;

  if (!o)
  {
    return NULL;
  }
  if (o->bits)
  {
    return o->bits;
  }
  if (o->w && o->h)
  {
    bytes = vk_res_mip_total(&o->res); // every mip of every face, in the layout the upload uses
  }
  else
  {
    bytes = o->bytes;
  }
  if (bytes == 0 || bytes > VKD9_LOCK_MAX)
  {
    printf("vkdev lock %s cannot answer: %ux%u format %u length %u (ceiling %u)\n",
           vk_d3d9_iface_names[o->iface], o->w, o->h, o->format, o->bytes, VKD9_LOCK_MAX);
    fflush(stdout);
    return NULL;
  }
  o->watched = 0;
  o->watchLost = 0;
  if ((o->iface == VKD9_IF_VBUFFER || o->iface == VKD9_IF_IBUFFER) && bytes >= VK_D3D9_SHADOW_MIN)
  {
    o->bits = VirtualAlloc(NULL, bytes, MEM_RESERVE | MEM_COMMIT | MEM_WRITE_WATCH, PAGE_READWRITE);
    o->watched = o->bits != NULL;
  }
  if (!o->bits)
  {
    o->bits = calloc(1, bytes);
  }
  if (!o->bits)
  {
    printf("vkdev lock %s out of memory for %u byte(s)\n", vk_d3d9_iface_names[o->iface], bytes);
    fflush(stdout);
    return NULL;
  }
  o->capacity = bytes;
  g_mirrorBytes += bytes;
  if (g_mirrorBytes > g_mirrorPeak)
  {
    g_mirrorPeak = g_mirrorBytes;
  }
  if (bytes > g_lockPeak)
  {
    g_lockPeak = bytes;
  }
  return o->bits;
}

// What a Create* call's arguments say about the object it hands out: the extent, the format or the
// buffer length. The parameter numbers are the boundary signature's order (self excluded), which is
// the order the game pushes - not a reading of the DX9 header's names. `parent` is the object the
// call was made ON, for the Get* calls that take a sub-object out of a resource.
static void vk_d3d9_size_object(u32 iface, u32 slot, void** argv, struct vk_d3d9_obj* o,
                               struct vk_d3d9_obj* parent)
{
  if (!o || !argv)
  {
    return;
  }
  // A surface or volume taken OUT of a texture IS that texture's level: same extent, same format.
  // (GetSurfaceLevel / GetCubeMapSurface / GetVolumeLevel are all slot 18 of their interface, and the
  // caller already stored the object in the parameter the signature names.) Without this a
  // GetSurfaceLevel -> LockRect chain finds an object sized 0 and the lock refuses to answer.
  if (parent && parent->w && slot == 18 &&
      (iface == VKD9_IF_TEXTURE || iface == VKD9_IF_CUBE || iface == VKD9_IF_VTEXTURE))
  {
    vk_d3d9_res_geometry(o, parent->w, parent->h, parent->depth, parent->levels,
                         parent->res.arraySize, parent->format);
    o->res.levels = parent->res.levels; // the whole chain, as the parent's: a surface of a texture
                                        // locks inside that same layout, never a smaller one
    o->parent = parent; // IW4x-32: what a SetRenderTarget or StretchRect of this surface means
    o->parentImage = parent->res.image;
    o->parentLevel = (u32)(uintptr_t)argv[iface == VKD9_IF_CUBE ? 1 : 0];
    o->parentFace = iface == VKD9_IF_CUBE ? (u32)(uintptr_t)argv[0] : 0u;
    return;
  }
  if (iface == VKD9_IF_SWAPCHAIN && slot == 5) // GetBackBuffer(iBackBuffer, Type, ppBackBuffer)
  {
    vk_d3d9_res_geometry(o, g_deviceWidth, g_deviceHeight, 0, 1, 1, VK_D3DFMT_A8R8G8B8);
    return;
  }
  if (iface == VKD9_IF_DEVICE)
  {
    switch (slot)
    {
    case 23: // CreateTexture(Width, Height, Levels, Usage, Format, Pool, ppTexture, hShared)
      vk_d3d9_res_geometry(o, (u32)(uintptr_t)argv[0], (u32)(uintptr_t)argv[1], 0,
                           (u32)(uintptr_t)argv[2], 1, (u32)(uintptr_t)argv[4]);
      break;
    case 24: // CreateVolumeTexture(Width, Height, Depth, Levels, Usage, Format, Pool, ...)
      // Run n17946677042147672 met this call (the census: CreateVolumeTexture 1, LockBox 1) and the
      // engine then copied its source data into a box the counted stub had never filled.
      vk_d3d9_res_geometry(o, (u32)(uintptr_t)argv[0], (u32)(uintptr_t)argv[1],
                           (u32)(uintptr_t)argv[2], (u32)(uintptr_t)argv[3], 1,
                           (u32)(uintptr_t)argv[5]);
      break;
    case 25: // CreateCubeTexture(EdgeLength, Levels, Usage, Format, Pool, ...)
      vk_d3d9_res_geometry(o, (u32)(uintptr_t)argv[0], (u32)(uintptr_t)argv[0], 0,
                           (u32)(uintptr_t)argv[1], 6, (u32)(uintptr_t)argv[3]);
      break;
    case 118: // CreateQuery(Type, ppQuery): D3DQUERYTYPE_OCCLUSION is 9, the engine's others are events
      o->occ = (u32)(uintptr_t)argv[0] == 9u ? vk_target_occ_new() : 0u;
      break;
    case 26: // CreateVertexBuffer(Length, Usage, FVF, Pool, ...)
      o->bytes = (u32)(uintptr_t)argv[0];
      break;
    case 27: // CreateIndexBuffer(Length, Usage, Format, Pool, ...)
      o->bytes = (u32)(uintptr_t)argv[0];
      break;
    case 28: // CreateRenderTarget(Width, Height, Format, ...)
    case 29: // CreateDepthStencilSurface(Width, Height, Format, ...)
    case 36: // CreateOffscreenPlainSurface(Width, Height, Format, Pool, ...)
      vk_d3d9_res_geometry(o, (u32)(uintptr_t)argv[0], (u32)(uintptr_t)argv[1], 0, 1, 1,
                           (u32)(uintptr_t)argv[2]);
      break;
    case 18: // GetBackBuffer(iSwapChain, iBackBuffer, Type, ppBackBuffer): the device's own size
      vk_d3d9_res_geometry(o, g_deviceWidth, g_deviceHeight, 0, 1, 1, VK_D3DFMT_A8R8G8B8);
      break;
    default:
      break;
    }
  }
}

// D3DSURFACE_DESC is EIGHT words - { Format, Type, Usage, Pool, MultiSampleType,
// MultiSampleQuality, Width, Height } (deps/dxsdk/Include/d3d9types.h, and src/d3d9_proxy.c reads
// Width at +24 / Height at +28 of the same struct against the real D3D9 today). Filling the seven
// words in the old order answered a GetDesc with Width where the engine reads Usage: the loader's
// own frame probe would have read a 0-wide back buffer.
static void vk_d3d9_fill_desc(const struct vk_d3d9_obj* o, u32* desc, u32 w, u32 h, u32 type)
{
  desc[0] = o->format;
  desc[1] = type; // D3DRESOURCETYPE: VK_D3DRTYPE_SURFACE / _TEXTURE / _CUBE_TEXTURE ...
  desc[2] = 0;   // Usage
  desc[3] = 8;   // D3DPOOL_DEFAULT
  desc[4] = 0;   // D3DMULTISAMPLE_NONE: the swap chain the loader makes has no MSAA yet
  desc[5] = 0;   // MultiSampleQuality
  desc[6] = w;
  desc[7] = h;
}

// D3DLOCKED_RECT = { INT Pitch; VOID* pBits; } - the pitch FIRST (deps/dxsdk/Include/d3d9types.h;
// src/d3d9_post.c and src/d3d9_proxy.c, which lock the real D3D9 surfaces today, lay it out the same
// way). The object answer had the two the other way round, and the engine's own texture upload
// showed it (run n17946537021937282): iw4x.exe's R_UnpackTextureDataForUpload locks the DXT5 texture
// it just made, then calls its copy with dst = the pBits word at [LR+4] - which held our pitch, so
// the SSE copy wrote to 0x100 and died (pc 0x006BDB59, `movdqa [edi],xmm0`). The line below prints
// the struct's two words after the answer so the run says which word the engine's next read used.
static void vk_d3d9_fill_lock(const struct vk_d3d9_obj* o, u32* locked, u32 w, void* bits)
{
  locked[0] = (u32)vk_d3d9_pitch(o->format, w);
  vk_d3d9_lock_bits(locked, bits); // IW4x-32 step 2: the second word there, +8 here (see above)
}

// A lock of a PART of a level answers with the first texel of that part. It used to answer with the first
// texel of the level: every glyph and every light the engine put into its place overwrote the corner.
static void* vk_d3d9_rect_bits(const struct vk_d3d9_obj* o, void* bits, u32 w, u32 h, const int* rect)
{
  if (!bits || !rect || rect[0] < 0 || rect[1] < 0 || (u32)rect[0] >= w || (u32)rect[1] >= h)
  {
    return bits;
  }
  return (char*)bits + vk_res_texel_offset(o->format, w, h, (u32)rect[0], (u32)rect[1], 0u);
}

// The same for a D3DBOX { Left, Top, Right, Bottom, Front, Back }.
static void* vk_d3d9_box_bits(const struct vk_d3d9_obj* o, void* bits, u32 w, u32 h, const u32* box)
{
  if (!bits || !box || box[0] >= w || box[1] >= h || box[4] >= (o->depth ? o->depth : 1u))
  {
    return bits;
  }
  return (char*)bits + vk_res_texel_offset(o->format, w, h, box[0], box[1], box[4]);
}

// D3DLOCKED_BOX, the volume texture's lock. Read the engine's volume copy helper (0x0054ae70) and it
// names the words it uses: it calls slot 19 (IDirect3DVolumeTexture9.LockBox, argc 4), then copies
// each slice with dst = the word AT the struct (`MOV ESI,[ESP+0x1C]` where the struct was taken with
// `LEA EDX,[ESP+0x1C]`) and advances that destination per row by the word just BELOW the struct
// (`MOV ECX,[ESP+0x14]`, `ADD ESI,dword ptr [ESP+0x28]`) - a row pitch of -4 relative to the pointer
// it locks. So pBits is the struct's first word and its row pitch sits in front of it: the shape
// this repo's d3d9types.h declares, { INT RowPitch; INT SlicePitch; D3DBOX Box; VOID* pBits; }, seen
// from pBits. What the counted stub left was stack garbage, and the run copied from it: fault
// reading 0x226F0010 inside memcpy (iw4x.exe+0x2b5f40, run n17946677042147672).
// The words past pBits are NOT touched: nothing read says what they should hold, the engine's own
// reads stop at the first word, and writing guesses past the struct reaches into its frame.
static void vk_d3d9_fill_box(const struct vk_d3d9_obj* o, u32* box, u32 w, u32 h, void* bits)
{
  if (sizeof(void*) == 8)
  {
    /* IW4x-32 step 2: x64 D3DLOCKED_BOX is the SDK's { INT RowPitch; INT SlicePitch; void* pBits }:
     * pBits at +8. Measured on the x64 exe (sha256 76218b49...): its volume upload FUN_14006a910
     * calls LockBox (vtable +0x98) with &local_48 and then copies rows to local_40 (= +8), advancing
     * by local_44 (SlicePitch, +4) per slice. The earlier layout put pBits at +32 (after a D3DBOX
     * the real struct does not have): the engine copied to the uninitialised +8 word and faulted
     * writing 0x100000001 in memcpy 0x1403260FC (run t1797006307), and the +32 write landed in the
     * caller's frame. The 32-bit layout below is unchanged. */
    box[0] = vk_d3d9_pitch(o->format, w);
    box[1] = vk_d3d9_pitch(o->format, w) * h;
    *(void**)((char*)box + 8) = bits;
    return;
  }
  box[0] = (u32)(uintptr_t)bits; // pBits: the engine's copy destination
  box[-1] = vk_d3d9_pitch(o->format, w); // the row advance it copies with
  box[-2] = vk_d3d9_pitch(o->format, w) * h; // and the slice advance (its own loop uses it too)
}

// One mip's extent: D3D9 never shifts a level below 1 (a 16x32 texture's level 5 is 1x1, not 1).
// The mip levels a texture has: D3D9's rule when the create call asked for 0 ("the whole chain").
// The answers a lock, a GetDesc or a GetLevelDesc call needs, done from the row's own arguments.
// Returning here means "answered"; NULL means the caller's answer (S_OK) stands.
static void* vk_d3d9_object_answer(u32 iface, u32 slot, void* self, void** argv)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);
  void* bits;

  if (!o || !argv)
  {
    return NULL;
  }
  // D3DLOCKED_RECT = { Pitch, pBits }, D3DSURFACE_DESC = the eight words above, D3DVERTEXBUFFER_DESC
  // = { Format, Type, Size, Usage, FVF }. Named here as words because the loader does not include the
  // DX9 headers; the offsets are the ones the engine's own calls read (its GetDesc/LockRect call
  // sites index these structs - see the two helpers above for the reading of each).
  switch (iface)
  {
  case VKD9_IF_SURFACE:
    if (slot == 12) // GetDesc(D3DSURFACE_DESC* pDesc)
    {
      u32* desc = (u32*)argv[0];

      if (!desc)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_desc(o, desc, o->w, o->h, VK_D3DRTYPE_SURFACE);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 13) // LockRect(D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags)
    {
      u32* locked = (u32*)argv[0];

      bits = vk_d3d9_object_memory(o);
      if (!locked || !bits)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_lock(o, locked, o->w, vk_d3d9_rect_bits(o, bits, o->w, o->h, (const int*)argv[1]));
      o->locked = 1;
      o->lockLevel = 0;
      o->lockFace = 0;
      g_locks++;
      printf("vkdev lock surface %ux%u format %u lr %08X pitch %u bits %08X\n", o->w, o->h,
             o->format, (u32)(uintptr_t)locked, locked[0], locked[1]);
      fflush(stdout);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 14) // UnlockRect(): the matching close of the lock above - the bytes the engine put
                    // through pBits go into the object now (5.1b), so the run can say which bytes it
                    // wrote and read them back off the device.
    {
      return vk_d3d9_resource_write(o, 0);
    }
    break;
  case VKD9_IF_TEXTURE:
    if (slot == 13) // GetLevelCount()
    {
      return (void*)(uintptr_t)vk_d3d9_level_count(o);
    }
    if (slot == 17) // GetLevelDesc(Level, D3DSURFACE_DESC* pDesc)
    {
      u32 level = (u32)(uintptr_t)argv[0];
      u32* desc = (u32*)argv[1];
      u32 w = vk_d3d9_level_size(o->w, level);
      u32 h = vk_d3d9_level_size(o->h, level);

      if (!desc)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_desc(o, desc, w, h, VK_D3DRTYPE_TEXTURE);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 19) // LockRect(Level, D3DLOCKED_RECT* pLockedRect, CONST RECT* pRect, DWORD Flags)
    {
      u32 level = (u32)(uintptr_t)argv[0];
      u32* locked = (u32*)argv[1];
      u32 w = vk_d3d9_level_size(o->w, level);

      bits = vk_d3d9_object_memory(o);
      if (!locked || !bits)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_lock(o, locked, w,
                        vk_d3d9_rect_bits(o, vk_d3d9_level_bits(o, level, 0), w, vk_d3d9_level_size(o->h, level),
                                          (const int*)argv[2]));
      o->locked = 1;
      o->lockLevel = level;
      o->lockFace = 0;
      g_locks++;
      if (VK_D3D9_SAMPLE(g_sayLockTex))
      printf("vkdev lock texture %ux%u level %u format %u lr %08X pitch %u bits %08X bytes %u\n",
             o->w, o->h, level, o->format, (u32)(uintptr_t)locked, locked[0], locked[1],
             o->capacity);
      fflush(stdout);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 20) // UnlockRect(Level) - the level comes back in the call, and an engine that
                    // forgets to close a level leaves the loader guessing which one it filled.
    {
      o->lockLevel = (u32)(uintptr_t)argv[0];
      return vk_d3d9_resource_write(o, 0);
    }
    break;
  case VKD9_IF_CUBE:
    if (slot == 17) // GetLevelDesc(Level, D3DSURFACE_DESC* pDesc)
    {
      u32* desc = (u32*)argv[1];

      if (!desc)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_desc(o, desc, o->w, o->h, VK_D3DRTYPE_CUBE_TEXTURE);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 19) // LockRect(FaceType Face, UINT Level, D3DLOCKED_RECT* pLockedRect, ...)
    {
      u32 face = (u32)(uintptr_t)argv[0];
      u32 level = (u32)(uintptr_t)argv[1];
      u32* locked = (u32*)argv[2];
      u32 w = vk_d3d9_level_size(o->w, level);

      bits = vk_d3d9_object_memory(o);
      if (!locked || !bits)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_lock(o, locked, w,
                        vk_d3d9_rect_bits(o, vk_d3d9_level_bits(o, level, face), w, vk_d3d9_level_size(o->h, level),
                                          (const int*)argv[3]));
      o->locked = 1;
      o->lockLevel = level;
      o->lockFace = face;
      g_locks++;
      printf("vkdev lock cube face %u level %u format %u lr %08X pitch %u bits %08X\n",
             face, level, o->format, (u32)(uintptr_t)locked, locked[0], locked[1]);
      fflush(stdout);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 20) // UnlockRect(FaceType Face, UINT Level)
    {
      u32 face = (u32)(uintptr_t)argv[0];
      u32 level = (u32)(uintptr_t)argv[1];

      if (face < 6u)
      {
        o->lockFace = face;
      }
      o->lockLevel = level;
      return vk_d3d9_resource_write(o, 1);
    }
    break;
  case VKD9_IF_VTEXTURE:
    if (slot == 13) // GetLevelCount() of the volume texture
    {
      return (void*)(uintptr_t)vk_d3d9_level_count(o);
    }
    if (slot == 19) // LockBox(Level, D3DLOCKED_BOX* pLockedBox, CONST D3DBOX* pBox, DWORD Flags)
    {
      u32 level = (u32)(uintptr_t)argv[0];
      u32* box = (u32*)argv[1];
      u32 w = vk_d3d9_level_size(o->w, level);
      u32 h = vk_d3d9_level_size(o->h, level);

      bits = vk_d3d9_object_memory(o);
      if (!box || !bits)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      vk_d3d9_fill_box(o, box, w, h,
                       vk_d3d9_box_bits(o, vk_d3d9_level_bits(o, level, 0), w, h, (const u32*)argv[2]));
      o->locked = 1;
      o->lockLevel = level;
      o->lockFace = 0;
      g_locks++;
      /* IW4x-32: the pitch and the pointer are read where fill_box put them on THIS line (x64:
       * box[0] and +8; 32-bit: box[-1] and box[0]) - box[-1] on x64 read outside the struct */
      if (VK_D3D9_SAMPLE(g_sayLockVol))
      printf("vkdev lock volume %ux%ux%u level %u format %u box %p rowpitch %u bits %p\n",
             o->w, o->h, o->depth, level, o->format, (void*)box,
             sizeof(void*) == 8 ? box[0] : box[-1],
             sizeof(void*) == 8 ? *(void**)((char*)box + 8) : (void*)(uintptr_t)box[0]);
      fflush(stdout);
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 20) // UnlockBox(Level)
    {
      o->lockLevel = (u32)(uintptr_t)argv[0];
      return vk_d3d9_resource_write(o, 0);
    }
    break;
  case VKD9_IF_QUERY: // IW4x-32: an unanswered count reads as "nothing visible", and the sun lost its glare
    if (o->occ && slot == 6) // Issue(Flags): D3DISSUE_BEGIN 2, D3DISSUE_END 1
    {
      vk_target_occ_issue(o->occ, ((u32)(uintptr_t)argv[0] & 2u) != 0);
      return (void*)(uintptr_t)VK_OK;
    }
    if (o->occ && slot == 7 && argv[0] && (u32)(uintptr_t)argv[1] >= 4u) // GetData(pData, dwSize, Flags)
    {
      *(u32*)argv[0] = vk_target_occ_pixels(o->occ);
      return (void*)(uintptr_t)VK_OK;
    }
    break;
  case VKD9_IF_VBUFFER:
  case VKD9_IF_IBUFFER:
    if (slot == 11) // Lock(OffsetToLock, SizeToLock, void** ppbData, DWORD Flags)
    {
      void** out = (void**)argv[2];
      u32 offset = (u32)(uintptr_t)argv[0];
      u32 size = (u32)(uintptr_t)argv[1];

      bits = vk_d3d9_object_memory(o);
      if (!out || !bits)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      *out = (char*)bits + (offset < o->capacity ? offset : 0);
      o->locked = 1;
      o->lockOffset = offset;
      o->lockSize = size; // 0 = the whole buffer, which is what D3D9's Lock means by that
      g_locks++;
      if (VK_D3D9_SAMPLE(g_sayLockBuf))
      {
        printf("vkdev lock %s %u byte(s) offset %u asked %u\n", vk_d3d9_iface_names[o->iface],
               o->capacity, offset, size);
        fflush(stdout);
      }
      return (void*)(uintptr_t)VK_OK;
    }
    if (slot == 12) // Unlock(): the vertex / index data the engine wrote through *ppbData goes into
                    // the VkBuffer here.
    {
      const u64 from = vk_target_now_us();
      void* r = vk_d3d9_resource_write(o, 0);

      g_cost.uploadUs += vk_target_now_us() - from;
      return r;
    }
    if (slot == 13) // GetDesc(D3DVERTEXBUFFER_DESC* / D3DINDEXBUFFER_DESC*)
    {
      u32* desc = (u32*)argv[0];

      if (!desc)
      {
        return (void*)(uintptr_t)VK_E_INVALIDARG;
      }
      desc[0] = o->format;
      desc[1] = (iface == VKD9_IF_VBUFFER) ? VK_D3DRTYPE_VERTEXBUFFER : VK_D3DRTYPE_INDEXBUFFER;
      desc[2] = o->capacity ? o->capacity : o->bytes;
      desc[3] = 0;
      desc[4] = 0;
      return (void*)(uintptr_t)VK_OK;
    }
    break;
  default:
    break;
  }
  return NULL;
}

// Count one call on a row and answer it. `real` marks the answers 5.1a means (a value from the
// loader's device); the census reads the row's own label, so this only records the fact that the
// slot was reached.
static void* vk_d3d9_count(unsigned int row, int real)
{
  if (row < VK_D3D9_ROW_COUNT)
  {
    g_calls[row]++;
  }
  (void)real;
  return (void*)(uintptr_t)VK_OK;
}

// The answer of a generated counted stub: the call counted, and an object handed out when the
// boundary file's signature says this call leaves one behind (row.obj / row.outIdx). The object has
// nothing behind it yet - no image, no buffer - which is why the census still calls the row `stub`.
// The resource calls the engine fills: they take the object out through a parameter the generated
// table's obj column could not see - the parameter is named ppSharedHandle/ pSharedHandle in some,
// and for the shader and declaration calls the out pointer is the LAST argument while the signature
// carries an unnamed one. Handled here, counted and answered, with the same object table.
static HRESULT WINAPI vk_d3d9_CreateTexture(void* self, u32 w, u32 h, u32 levels, u32 usage,
                                            u32 format, u32 pool, void* ppTexture, void* shared)
{
  struct vk_d3d9_obj* o;

  (void)self;
  (void)pool;
  (void)shared;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 23), 0);
  if (!ppTexture)
  {
    return VK_E_INVALIDARG;
  }
  
  o = vk_d3d9_new(VKD9_IF_TEXTURE);
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  vk_d3d9_res_geometry(o, w, h, 0, levels, 1, format);
  o->targetUsage = usage & 3u;
  *(void**)ppTexture = o;
  printf("vkdev give texture %ux%u levels %u format %u\n", w, h, levels, format);
  fflush(stdout);
  vk_d3d9_resource_make(o); // 5.1b: the VkImage behind it, or a `refused` line naming the reason
  return VK_OK;
}

// Answers D3D9 CreateCubeTexture with a six-layer cube image.
static HRESULT WINAPI vk_d3d9_CreateCubeTexture(void* self, u32 edge, u32 levels, u32 usage,
                                                u32 format, u32 pool, void* ppCube, void* shared)
{
  struct vk_d3d9_obj* o;

  (void)self;
  (void)pool;
  (void)shared;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 25), 0);
  if (!ppCube)
  {
    return VK_E_INVALIDARG;
  }
  
  o = vk_d3d9_new(VKD9_IF_CUBE);
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  vk_d3d9_res_geometry(o, edge, edge, 0, levels, 6, format);
  o->targetUsage = usage & 3u;
  *(void**)ppCube = o;
  printf("vkdev give cube %u levels %u format %u\n", edge, levels, format);
  fflush(stdout);
  vk_d3d9_resource_make(o); // a 6-layer cube-compatible VkImage, or a refusal by name
  return VK_OK;
}

// Creates a vertex buffer resource and returns a pointer to it.
static HRESULT WINAPI vk_d3d9_CreateVertexBuffer(void* self, u32 length, u32 usage, u32 fvf, u32 pool,
                                                 void* ppBuffer, void* shared)
{
  struct vk_d3d9_obj* o;

  (void)self;
  (void)usage;
  (void)fvf;
  (void)pool;
  (void)shared;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 26), 0);
  if (!ppBuffer)
  {
    return VK_E_INVALIDARG;
  }
  
  
  o = vk_d3d9_new(VKD9_IF_VBUFFER);
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  o->bytes = length;
  *(void**)ppBuffer = o;
  printf("vkdev give vertex buffer %u byte(s)\n", length);
  fflush(stdout);
  vk_d3d9_resource_make(o); // 5.1b: the VkBuffer behind it
  return VK_OK;
}

// Answers D3D9 CreateIndexBuffer: makes an index buffer object and remembers its index type.
static HRESULT WINAPI vk_d3d9_CreateIndexBuffer(void* self, u32 length, u32 usage, u32 format,
                                                u32 pool, void* ppBuffer, void* shared)
{
  struct vk_d3d9_obj* o;

  (void)self;
  (void)usage;
  (void)pool;
  (void)shared;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 27), 0);
  if (!ppBuffer)
  {
    return VK_E_INVALIDARG;
  }
  
  
  o = vk_d3d9_new(VKD9_IF_IBUFFER);
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  o->bytes = length;
  // IW4x-32: 5.1d - the index format is kept, not dropped. An indexed draw has to name its index
  // TYPE to Vulkan (VK_INDEX_TYPE_UINT16 / _UINT32), and CreateIndexBuffer is the only call that
  // ever says which one this buffer holds; a draw that reads it as the wrong width is a draw of
  // garbage. vk_d3d9_object_format hands it to the draw state (src/backend/vk_draw.c) and the target
  // layer refuses a buffer whose format it was never told.
  o->format = format;
  *(void**)ppBuffer = o;
  printf("vkdev give index buffer %u byte(s) format %u\n", length, format);
  fflush(stdout);
  vk_d3d9_resource_make(o); // 5.1b: the VkBuffer behind it
  return VK_OK;
}

// Creates a vertex declaration object by copying vertex element data from the provided elements.
static HRESULT WINAPI vk_d3d9_CreateVertexDeclaration(void* self, void* pElements,
                                                      void* ppDecl)
{
  struct vk_d3d9_obj* o;
  u32 n = 0;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 86), 0);
  if (!ppDecl || !pElements)
  {
    return VK_E_INVALIDARG;
  }
  
  o = vk_d3d9_new(13); // IDirect3DVertexDeclaration9
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  // 5.1c: the elements are kept (D3DVERTEXELEMENT9, 8 bytes each, up to D3DDECL_END = stream 0xFF):
  // a SetVertexDeclaration hands them to the draw state, and the pipeline key's vertex layout is
  // built from them. The object owns the copy (Release frees `bits`); `capacity` stays 0 so the
  // texture-mirror accounting never counts it.
  while (n < 64u && ((const u8*)pElements)[n * 8u] != 0xFFu)
  {
    n++;
  }
  o->bits = n ? malloc((size_t)n * 8u) : NULL;
  if (o->bits)
  {
    memcpy(o->bits, pElements, (size_t)n * 8u);
  }
  o->bytes = o->bits ? n : 0;
  o->capacity = 0;
  *(void**)ppDecl = o;
  return VK_OK;
}

// Creates a D3D9 vertex shader object, which is needed to bind the provided shader bytecode.
static HRESULT WINAPI vk_d3d9_CreateVertexShader(void* self, void* pFunction, void* ppShader)
{
  struct vk_d3d9_obj* o;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 91), 0);
  if (!ppShader)
  {
    return VK_E_INVALIDARG;
  }

  o = vk_d3d9_new(14); // IDirect3DVertexShader9
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  // IW4x-32 (5.1c): the byte code is kept per distinct program (src/backend/vk_shader.c) and checked
  // against the translator here; the SPIR-V module is made the first time a draw uses it.
  vk_shader_bind(o, vk_shader_make(VK_SH_VS, (const u32*)pFunction));
  *(void**)ppShader = o;
  return VK_OK;
}

// Creates and binds a D3D9 pixel shader object, returning it via the output parameter.
static HRESULT WINAPI vk_d3d9_CreatePixelShader(void* self, void* pFunction, void* ppShader)
{
  struct vk_d3d9_obj* o;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 106), 0);
  if (!ppShader)
  {
    return VK_E_INVALIDARG;
  }

  o = vk_d3d9_new(5); // IDirect3DPixelShader9
  if (!o)
  {
    return VK_E_NOTIMPL;
  }
  vk_shader_bind(o, vk_shader_make(VK_SH_PS, (const u32*)pFunction)); // 5.1c-1, see above
  *(void**)ppShader = o;
  return VK_OK;
}

// Handles stub calls for D3D9 resource creation, providing default implementations when necessary.
static void* vk_d3d9_stub_call(unsigned int row, void* self, void** argv)
{
  const struct vk_d3d9_slot_row* r;
  void* answered;
  if (row >= VK_D3D9_ROW_COUNT)
  {
    return (void*)(uintptr_t)VK_OK;
  }
  r = &vk_d3d9_slot_rows[row];
  g_calls[row]++;
  if (r->obj)
  {
    void** out = (void**)(argv ? argv[r->outIdx] : NULL);

    if (!out)
    {
      return (void*)(uintptr_t)VK_E_INVALIDARG;
    }
    *out = vk_d3d9_new(r->obj - 1);
    if (!*out)
    {
      return (void*)(uintptr_t)VK_E_NOTIMPL;
    }
    vk_d3d9_size_object(r->iface, r->slot, argv, vk_d3d9_obj_of(*out), vk_d3d9_obj_of(self));
    // The resource calls this file does not answer itself: a volume texture gets its VkImage here
    // too (the census of a menu run counts CreateVolumeTexture once, and the engine then copies its
    // data through LockBox). Surfaces and back buffers deliberately get nothing - a surface is a
    // level of an image that already exists, not an object to duplicate (see the 5.1b note).
    if (r->iface == VKD9_IF_DEVICE && (r->slot == 28 || r->slot == 29))
    {
      vk_d3d9_obj_of(*out)->targetUsage = r->slot == 28 ? 1u : 2u; // a target with no texture: its own image
      vk_d3d9_resource_make(vk_d3d9_obj_of(*out));
    }
    if (r->iface == VKD9_IF_DEVICE && r->slot == 24)
    {
      vk_d3d9_resource_make(vk_d3d9_obj_of(*out));
    }
    return (void*)(uintptr_t)VK_OK;
  }
  answered = vk_d3d9_object_answer(r->iface, r->slot, self, argv);
  if (answered != NULL)
  {
    return answered;
  }
  return (void*)(uintptr_t)VK_OK;
}

// One "vkdev unimplemented <Interface>.<Method>" line: the answer for anything this object does not
// have, so a run that met it says so in its own console instead of guessing from an E_NOTIMPL.
static void vk_d3d9_unimplemented(const char* iface, const char* method)
{
  printf("vkdev unimplemented %s.%s\n", iface ? iface : "?", method ? method : "?");
  fflush(stdout);
  g_unimplemented++;
}

// A vtable slot the boundary file names no method for: never pretend, never call a neighbour.
// The generated vtables carry an entry of this kind for every gap inside the range the file
// describes and for VK_D3D9_VT_PAD indices past its end, so a call on an index the phase-1 scan
// never saw lands here and the run says so in its own console instead of running whatever the array
// next to ours holds. tests/test_vk_d3d9_pool.c `refuse` calls one of them.
static void* vk_d3d9_missing(u32 iface, u32 slot, void* self)
{
  char method[16];

  (void)self;
  snprintf(method, sizeof(method), "slot%u", slot);
  vk_d3d9_unimplemented(iface < VK_D3D9_IFACE_COUNT ? vk_d3d9_iface_names[iface] : "?", method);
  return (void*)(uintptr_t)VK_E_NOTIMPL;
}

// ---- 5.1c: the draw state and the draws (src/backend/vk_draw.c keeps the state and the pipelines) ----
//
// Each state call writes the device's state record; each draw resolves that record into the
// VkPipeline it needs (built once per distinct combination, logged as `vkdev pipeline ...`). Nothing
// is recorded into a command buffer yet - 5.1d draws and presents.

// Stores one D3D9 render state for the next draws.
static HRESULT WINAPI vk_d3d9_SetRenderState(void* self, u32 state, u32 value)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 57), 1);
  vk_draw_render_state(state, value);
  return VK_OK;
}

// Sets a texture for a specific rendering stage, which is needed to draw the texture during rendering.
static HRESULT WINAPI vk_d3d9_SetTexture(void* self, u32 stage, void* texture)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 65), 1);
  vk_draw_texture(stage, texture ? vk_d3d9_obj_of(texture) : NULL);
  return VK_OK;
}

// Sets a sampler state for the rendering backend, which is needed to configure how texture sampling occurs.
static HRESULT WINAPI vk_d3d9_SetSamplerState(void* self, u32 sampler, u32 type, u32 value)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 69), 1);
  vk_draw_sampler_state(sampler, type, value);
  return VK_OK;
}

// Sets the vertex declaration by calling vk_draw_vertex_declaration with provided object data.
static HRESULT WINAPI vk_d3d9_SetVertexDeclaration(void* self, void* decl)
{
  struct vk_d3d9_obj* o = decl ? vk_d3d9_obj_of(decl) : NULL;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 87), 1);
  vk_draw_vertex_declaration(o, o ? o->bits : NULL, o ? o->bytes : 0);
  return VK_OK;
}

// Sets the vertex shader for the device by calling vk_draw_vertex_shader and increments a counter.
static HRESULT WINAPI vk_d3d9_SetVertexShader(void* self, void* shader)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 92), 1);
  vk_draw_vertex_shader(shader);
  return VK_OK;
}

// Sets the pixel shader for the rendering backend, which is needed to apply custom pixel shading effects.
static HRESULT WINAPI vk_d3d9_SetPixelShader(void* self, void* shader)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 107), 1);
  vk_draw_pixel_shader(shader);
  return VK_OK;
}

// Stores a range of vertex shader float constants for the next draws.
static HRESULT WINAPI vk_d3d9_SetVertexShaderConstantF(void* self, u32 start, void* data, u32 count)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 94), 1);
  vk_draw_constants(VK_SH_VS, start, (const float*)data, count);
  return VK_OK;
}

// Stores a range of pixel shader float constants for the next draws.
static HRESULT WINAPI vk_d3d9_SetPixelShaderConstantF(void* self, u32 start, void* data, u32 count)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 109), 1);
  vk_draw_constants(VK_SH_PS, start, (const float*)data, count);
  return VK_OK;
}

// Remembers which vertex buffer, offset and stride a stream reads from; nothing is drawn here.
static HRESULT WINAPI vk_d3d9_SetStreamSource(void* self, u32 stream, void* buffer, u32 offset, u32 stride)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 100), 1);
  vk_draw_stream(stream, buffer ? vk_d3d9_obj_of(buffer) : NULL, offset, stride);
  return VK_OK;
}

// Remembers the index buffer for the next indexed draws; nothing is drawn here.
static HRESULT WINAPI vk_d3d9_SetIndices(void* self, void* buffer)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 104), 1);
  vk_draw_indices(buffer ? vk_d3d9_obj_of(buffer) : NULL);
  return VK_OK;
}

// ---- 5.1d: the frame ----
//
// What a menu run actually calls, measured on the box (the last census of run n17948509321331954:
// BeginScene / EndScene / Clear 181 each, DrawIndexedPrimitive 362, IDirect3DSwapChain9.Present 180,
// GetRenderTargetData 4, GetBackBuffer 3, UpdateTexture 264, SetRenderTarget 1, CreateRenderTarget 2,
// and NO SetViewport, SetScissorRect, DrawPrimitive or UP variant anywhere). So a frame of the front
// end is one clear and two indexed batches, and the viewport / scissor stay at D3D9's default - the
// whole back buffer, which is what the target layer opens a frame with.
//
// The pass, the command buffer and the read-back live in src/backend/vk_target.c on the resource
// layer's device; these slots hand it the state and the geometry. Every answer stays S_OK - the engine
// reads a D3D9 result and stops drawing on a failure - while each refusal is counted and named, so a
// frame that drew nothing is a number in the run (`vkdev target ...`) and never an empty picture that
// looks like a rendered one.

static unsigned int g_frameRefusals; // refusals already printed (the log stays readable)

// Vertices per primitive of a D3DPRIMITIVETYPE (d3d9types.h: POINTLIST 1, LINELIST 2, LINESTRIP 3,
// TRIANGLELIST 4, TRIANGLESTRIP 5, TRIANGLEFAN 6). Only the UP variants need it: their vertex array
// is sized from the draw's own count, and an array the call did not fill is read past its end.
static u32 vk_d3d9_prim_vertices(u32 type)
{
  switch (type)
  {
  case 2: // D3DPT_LINELIST
    return 2u;
  case 4: // D3DPT_TRIANGLELIST
    return 3u;
  case 1: // D3DPT_POINTLIST
  case 3: // D3DPT_LINESTRIP
  case 5: // D3DPT_TRIANGLESTRIP
  case 6: // D3DPT_TRIANGLEFAN
    return 1u;
  default:
    return 0u; // an unknown topology: the target layer refuses the draw by name
  }
}

// Prints a message indicating a frame refusal to the console and standard output if the refusal count is below
// twelve.
static void vk_d3d9_frame_say(const char* what, const char* why)
{
  if (g_frameRefusals < 12u)
  {
    /* IW4x-32 (2026-12-13): the console AND the unbuffered line - a refusal in the frames before the
     * first Present is exactly the evidence a dying run is asked for, and the console's buffer does
     * not survive one. */
    vk_port_now("vkdev frame %s refused: %s", what, why && why[0] ? why : "(no reason given)");
    printf("vkdev frame %s refused: %s\n", what, why && why[0] ? why : "(no reason given)");
    fflush(stdout);
  }
  g_frameRefusals++;
}

// BeginScene / EndScene: the pass opens and closes. An EndScene that finds the pass still open (an
// engine that never called BeginScene) is not an error here: vk_target_end closes what is open.
static HRESULT WINAPI vk_d3d9_BeginScene(void* self)
{
  char why[128] = "";

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 41), 1);
  if (!vk_target_begin(why, sizeof(why)))
  {
    vk_d3d9_frame_say("BeginScene", why);
  }
  return VK_OK;
}

// Calls vk_target_end to signal the end of the rendering scene, and it is needed to complete the rendering process.
static HRESULT WINAPI vk_d3d9_EndScene(void* self)
{
  char why[128] = "";

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 42), 1);
  if (!vk_target_end(why, sizeof(why)))
  {
    vk_d3d9_frame_say("EndScene", why);
  }
  return VK_OK;
}

// Clear(Count, pRects, Flags, Color, Z, Stencil) - D3DCLEAR_TARGET 1 / _ZBUFFER 2 / _STENCIL 4, the
// colour as a D3DCOLOR (0xAARRGGBB) and the rects as D3DRECT {X1,Y1,X2,Y2} when Count names any.
static HRESULT WINAPI vk_d3d9_Clear(void* self, u32 count, void* pRects, u32 flags, u32 color,
                                    float z, u32 stencil)
{
  char why[128] = "";

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 43), 1);
  if (!vk_target_clear(flags, color, z, stencil, (const int*)pRects, count, why, sizeof(why)))
  {
    vk_d3d9_frame_say("Clear", why);
  }
  return VK_OK;
}

// D3DVIEWPORT9 = { DWORD X, Y, Width, Height; float MinZ, MaxZ } (deps/dxsdk/Include/d3d9types.h).
// The engine never calls this in a menu run, so what it hands over is recorded and re-checked, not
// trusted: a viewport past the back buffer would clip every triangle out of the pass.
static HRESULT WINAPI vk_d3d9_SetViewport(void* self, void* pViewport)
{
  const u32* v = (const u32*)pViewport;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 47), 1);
  if (!v)
  {
    return VK_E_INVALIDARG;
  }
  vk_target_viewport((float)v[0], (float)v[1], (float)v[2], (float)v[3],
                     (float)*(const float*)&v[4], (float)*(const float*)&v[5]);
  return VK_OK;
}

// D3DRECT / RECT for the scissor box: { LONG left, top, right, bottom }.
static HRESULT WINAPI vk_d3d9_SetScissorRect(void* self, void* pRect)
{
  const long* r = (const long*)pRect;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 75), 1);
  if (!r)
  {
    return VK_E_INVALIDARG;
  }
  vk_target_scissor(r[0], r[1], r[2], r[3]);
  return VK_OK;
}

// One draw, however it was spelled: resolve the state into the pipeline AND its bindings (5.1c's
// cache), then record it into the pass. `upStride` names the UP variants, whose vertices the target
// layer stages itself out of the call's own array.
static void vk_d3d9_draw_record(u32 type, u32 primCount, int indexed, u32 upStride,
                                u32 baseVertex, u32 startIndex, const void* upVerts,
                                u32 upVertBytes, const void* upIndices, u32 upIndexCount,
                                u32 upIndexFormat, u32 firstVertex, u32 numVertices)
{
  struct vk_draw_bind b;
  char why[128] = "";

  if (!vk_draw_resolve(type, primCount, indexed, upStride, &b))
  {
    // The pipeline layer named why when it refused the state. Saying the totals again for every draw of it
    // wrote and flushed a log line several times a frame.
    static u32 said;

    if (said++ % 10000u == 0u)
    {
      vk_draw_report();
    }
    return;
  }
  b.firstVertex = firstVertex;
  b.numVertices = numVertices;
  if (upStride)
  {
    if (!vk_target_stage_up(upVerts, upVertBytes, upIndices, upIndexCount, upIndexFormat, &b, why,
                            sizeof(why)))
    {
      vk_d3d9_frame_say(indexed ? "DrawIndexedPrimitiveUP" : "DrawPrimitiveUP", why);
      return;
    }
  }
  if (!vk_target_draw(&b, indexed, baseVertex, startIndex, primCount, why, sizeof(why)))
  {
    vk_d3d9_frame_say(indexed ? "DrawIndexedPrimitive" : "DrawPrimitive", why);
  }
}

// Draws a specified number of primitives of a given type starting from a given vertex.
static HRESULT WINAPI vk_d3d9_DrawPrimitive(void* self, u32 type, u32 startVertex, u32 count)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 81), 1);
  vk_d3d9_draw_record(type, count, 0, 0u, startVertex, 0u, NULL, 0u, NULL, 0u, 0u, startVertex,
                      count * vk_d3d9_prim_vertices(type));
  return VK_OK;
}

// Draws an indexed primitive using D3D9 by calling vk_d3d9_draw_record after incrementing a counter.
static HRESULT WINAPI vk_d3d9_DrawIndexedPrimitive(void* self, u32 type, u32 baseVertex, u32 minIndex,
                                                   u32 numVertices, u32 startIndex, u32 count)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 82), 1);
  vk_d3d9_draw_record(type, count, 1, 0u, baseVertex, startIndex, NULL, 0u, NULL, 0u, 0u,
                      baseVertex + minIndex, numVertices);
  return VK_OK;
}

// The UP variants. The census of a menu run meets neither, but a frame that skips them silently is a
// frame that cannot be explained: the vertices and indices of the call are staged into a device
// buffer and the draw is recorded like any other.
static HRESULT WINAPI vk_d3d9_DrawPrimitiveUP(void* self, u32 type, u32 count, void* data, u32 stride)
{
  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 83), 0);
  if (count && stride && !data)
  {
    return VK_D3DERR_INVALIDCALL; // D3D9's own answer for an UP draw with no vertex array
  }
  vk_d3d9_draw_record(type, count, 0, stride ? stride : 1u, 0u, 0u, data,
                      count * vk_d3d9_prim_vertices(type) * stride, NULL, 0u, 0u, 0u, 0u);
  return VK_OK;
}

// Draws an indexed primitive, checking for invalid parameters before calling the draw record function.
static HRESULT WINAPI vk_d3d9_DrawIndexedPrimitiveUP(void* self, u32 type, u32 minIndex, u32 numVertices,
                                                     u32 count, void* indices, u32 indexFormat, void* data,
                                                     u32 stride)
{
  (void)self;
  (void)minIndex;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 84), 0);
  if (count && (!data || !indices || !stride))
  {
    return VK_D3DERR_INVALIDCALL;
  }
  vk_d3d9_draw_record(type, count, 1, stride ? stride : 1u, 0u, minIndex, data,
                      numVertices * stride, indices, count * vk_d3d9_prim_vertices(type),
                      indexFormat, 0u, 0u);
  return VK_OK;
}

// The four slots the DLL's shot channel walks to get a picture of a frame (src/Components/Modules/
// RendererStatus.cpp: GetBackBuffer -> GetDesc -> CreateOffscreenPlainSurface -> GetRenderTargetData,
// then GetFrontBufferData, then StretchRect + GetRenderTargetData, then a LockRect of the back buffer
// itself). It reads the bytes back with LockRect, so what these answers have to leave behind is the
// frame that this device RECORDED, in the surface's own mirror - which is also what the frame gates
// measure. No engine code is involved: the loader draws, the loader copies, the DLL measures.

// The back buffer of the current extent. One object, AddRef'ed for every GetBackBuffer, so the pool
// cannot recycle it under a run that still holds it, and the mirror the shot channel locks out is the
// one this file fills.
static struct vk_d3d9_obj* g_backBuffer;

// Retrieves or creates a back buffer object, ensuring it matches the current device dimensions.
static HRESULT WINAPI vk_d3d9_GetBackBuffer(void* self, u32 iSwapChain, u32 iBackBuffer, u32 type,
                                            void* ppBackBuffer)
{
  (void)self;
  (void)iSwapChain;
  (void)iBackBuffer;
  (void)type;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 18), 1);
  if (!ppBackBuffer)
  {
    return VK_E_INVALIDARG;
  }
  if (!g_backBuffer || g_backBuffer->w != g_deviceWidth || g_backBuffer->h != g_deviceHeight)
  {
    struct vk_d3d9_obj* o = vk_d3d9_new(VKD9_IF_SURFACE);

    if (!o)
    {
      return VK_E_NOTIMPL;
    }
    // A8R8G8B8, the format the device was created with and the one the swap chain image is: in memory
    // that is B8G8R8A8, which is exactly what vk_target_pixels answers.
    vk_d3d9_res_geometry(o, g_deviceWidth, g_deviceHeight, 0, 1, 1, VK_D3DFMT_A8R8G8B8);
    if (!vk_d3d9_object_memory(o))
    {
      return VK_E_NOTIMPL;
    }
    if (g_backBuffer)
    {
      vk_d3d9_Release(g_backBuffer); // the extent moved: let the old one go
    }
    g_backBuffer = o; // one reference held HERE, so the object outlives the caller's Release
  }
  *(void**)ppBackBuffer = g_backBuffer;
  vk_d3d9_AddRef(g_backBuffer);
  return VK_OK;
}

// One copy-out answer: the render target's pixels out of the image and into the surface's mirror.
// The DLL asks three different ways and measures the surface either way, so all three end here.
static int vk_d3d9_surface_write_frame(struct vk_d3d9_obj* dst, const char* what)
{
  char why[128] = "";
  void* bits;
  u32 got = 0;

  if (!dst)
  {
    vk_d3d9_frame_say(what, "no destination surface");
    return 0;
  }
  bits = vk_d3d9_object_memory(dst);
  if (!bits)
  {
    vk_d3d9_frame_say(what, "the destination surface has no memory to copy into");
    return 0;
  }
  if (!vk_target_pixels(bits, dst->capacity, &got, why, sizeof(why)))
  {
    vk_d3d9_frame_say(what, why);
    return 0;
  }
  if (g_backBuffer && g_backBuffer != dst && g_backBuffer->bits &&
      g_backBuffer->capacity == dst->capacity)
  {
    // Door 4 of the shot channel locks the BACK BUFFER itself and reads it with no copy call at all,
    // so the frame has to sit in that object's mirror too.
    memcpy(g_backBuffer->bits, bits, dst->capacity);
  }
  if (VK_D3D9_SAMPLE(g_sayFrame))
      printf("vkdev frame %s %ux%u %u byte(s) out of the render target\n", what, dst->w, dst->h, got);
  fflush(stdout);
  return 1;
}

// IW4x-32: the image a surface names: a level of the texture it came out of, or the one it was made
// with. NULL = the back buffer (this layer's main image).
static struct vk_res_slot* vk_d3d9_surface_image(struct vk_d3d9_obj* o, u32* level, u32* layer)
{
  *level = *layer = 0;
  if (!o || o == g_backBuffer)
  {
    return NULL;
  }
  if (o->parent)
  {
    if (!o->parent->res.made || o->parent->res.image != o->parentImage)
    {
      return NULL; // the texture is gone, and a surface of it names nothing
    }
    *level = o->parentLevel;
    *layer = o->parentFace;
    return &o->parent->res;
  }
  return o->res.made && o->res.isImage ? &o->res : NULL;
}

// GetRenderTargetData(pRenderTarget, pDestSurface): the DEFAULT-pool target into a SYSTEMMEM surface.
// Our target IS the render pass's attachment, whatever object named it, so the source is the frame.
static HRESULT WINAPI vk_d3d9_GetRenderTargetData(void* self, void* pRenderTarget, void* pDestSurface)
{
  struct vk_d3d9_obj* dst = vk_d3d9_obj_of(pDestSurface);

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 32), 1);
  if (!dst)
  {
    return VK_E_INVALIDARG;
  }
  {
    u32 level, layer, got = 0;
    struct vk_res_slot* from = vk_d3d9_surface_image(vk_d3d9_obj_of(pRenderTarget), &level, &layer);

    if (from) // IW4x-32: one of the engine's own targets, not the frame
    {
      char why[128] = "";
      void* bits = vk_d3d9_object_memory(dst);

      if (bits && vk_target_finish(why, sizeof(why)) &&
          vk_res_readback(vk_res_existing(), from, level, layer, bits, dst->capacity, &got, why, sizeof(why)))
      {
        return VK_OK;
      }
      vk_d3d9_frame_say("GetRenderTargetData of a target", why);
      return VK_D3DERR_INVALIDCALL;
    }
  }
  return vk_d3d9_surface_write_frame(dst, "GetRenderTargetData") ? VK_OK : VK_D3DERR_INVALIDCALL;
}

// GetFrontBufferData(iSwapChain, pDestSurface): the frame that went to the screen. The one this
// device submitted at Present is the frame, so it answers the same copy.
static HRESULT WINAPI vk_d3d9_GetFrontBufferData(void* self, u32 iSwapChain, void* pDestSurface)
{
  struct vk_d3d9_obj* dst = vk_d3d9_obj_of(pDestSurface);

  (void)self;
  (void)iSwapChain;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 33), 1);
  if (!dst)
  {
    return VK_E_INVALIDARG;
  }
  return vk_d3d9_surface_write_frame(dst, "GetFrontBufferData") ? VK_OK : VK_D3DERR_INVALIDCALL;
}

// StretchRect(pSrcSurface, pSrcRect, pDestSurface, pDestRect, Filter). For the shot channel this is
// the back buffer into a plain surface at the same size and no filtering: a whole-extent copy of the
// frame. A rect that cuts the copy or changes the size is answered as the same whole copy plus the
// line that says it was, because a pixel-for-pixel resample of a frame this layer drew is not a thing
// this step can promise; the run names it instead of pretending.
static HRESULT WINAPI vk_d3d9_StretchRect(void* self, void* pSrcSurface, void* pSrcRect,
                                          void* pDestSurface, void* pDestRect, u32 filter)
{
  struct vk_d3d9_obj* dst = vk_d3d9_obj_of(pDestSurface);

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 34), 1);
  if (!dst)
  {
    return VK_E_INVALIDARG;
  }
  {
    u32 sl, sf, dl, df;
    struct vk_d3d9_obj* srcObj = vk_d3d9_obj_of(pSrcSurface);
    struct vk_res_slot* from = vk_d3d9_surface_image(srcObj, &sl, &sf);
    struct vk_res_slot* to = vk_d3d9_surface_image(dst, &dl, &df);

    // IW4x-32: a copy between two images stays on the GPU, in the order the frame records it. The
    // answer below is for the shot channel, whose surface is host memory.
    if (to || dst == g_backBuffer)
    {
      if (vk_target_stretch(from, sl, sf, (const int*)pSrcRect, to, dl, df, (const int*)pDestRect,
                            filter == 2u))
      {
        return VK_OK;
      }
      vk_d3d9_frame_say("StretchRect", "the two images do not copy");
      return VK_D3DERR_INVALIDCALL;
    }
  }
  if (pSrcRect || pDestRect || filter != 0u)
  {
    if (VK_D3D9_SAMPLE(g_sayFrameRect))
      printf("vkdev frame StretchRect asked for a rect or a filter (filter %u): answered the whole "
           "frame at its own size\n",
           filter);
    fflush(stdout);
  }
  return vk_d3d9_surface_write_frame(dst, "StretchRect") ? VK_OK : VK_D3DERR_INVALIDCALL;
}

// IW4x-32: SetRenderTarget / SetDepthStencilSurface draw where the engine says: into the back buffer,
// or into the level of the texture (or the surface of its own) the call names.
static struct vk_d3d9_obj* g_renderTarget;
static struct vk_d3d9_obj* g_depthSurface;

// Sets the render target by checking the index and binding the provided render target surface to the target.
static HRESULT WINAPI vk_d3d9_SetRenderTarget(void* self, u32 index, void* pRenderTarget)
{
  struct vk_res_slot* slot;
  u32 level, layer;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 37), 1);
  if (index != 0u)
  {
    if (pRenderTarget)
    {
      printf("vkdev frame SetRenderTarget(%u): this device has one render target\n", index);
      fflush(stdout);
    }
    return index >= 4u ? VK_D3DERR_INVALIDCALL : VK_OK;
  }
  g_renderTarget = vk_d3d9_obj_of(pRenderTarget);
  slot = vk_d3d9_surface_image(g_renderTarget, &level, &layer);
  if (slot && vk_res_depth_format(slot->vkformat))
  {
    return VK_D3DERR_INVALIDCALL;
  }
  vk_target_bind(0, slot ? VK_TARGET_SURFACE : VK_TARGET_MAIN, slot, level, layer);
  return VK_OK;
}

// Sets the depth stencil surface, which is needed to bind the depth buffer for rendering.
static HRESULT WINAPI vk_d3d9_SetDepthStencilSurface(void* self, void* pSurface)
{
  struct vk_res_slot* slot;
  u32 level, layer;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 39), 1);
  g_depthSurface = vk_d3d9_obj_of(pSurface);
  if (!g_depthSurface)
  {
    vk_target_bind(1, VK_TARGET_NONE, NULL, 0, 0);
    return VK_OK;
  }
  slot = vk_d3d9_surface_image(g_depthSurface, &level, &layer);
  // The depth of the scene itself is a surface of the frame's extent with no texture behind it: that is
  // the main depth, which the frame generator reads too.
  if (!slot || (!g_depthSurface->parent && slot->w == vk_target_width() && slot->h == vk_target_height()))
  {
    vk_target_bind(1, VK_TARGET_MAIN, NULL, 0, 0);
    return VK_OK;
  }
  if (!vk_res_depth_format(slot->vkformat))
  {
    return VK_D3DERR_INVALIDCALL;
  }
  vk_target_bind(1, VK_TARGET_SURFACE, slot, level, layer);
  return VK_OK;
}

// UpdateTexture(pSrcTexture, pDestTexture): the copy D3D9 does inside itself, with no lock in sight.
// A menu run calls it 264 times - about 1.5 per frame - always from a DYNAMIC texture the engine
// filled by hand onto a DEFAULT one: that is how the front end's own moving picture (its background
// video, its movie frames) reaches the texture it then draws. Since 5.1d the destination is drawn, so
// a destination that never got the bytes draws black and the front end loses its whole background.
//
// The copy is done through the host, not image to image: the source object's mirror still holds every
// byte the engine wrote through its Lock (5.1b), so this needs no read-back, and vk_res_upload is the
// one path this layer has already proven round-trips byte for byte. A pair this layer cannot match -
// another extent, another format, a destination with no VkImage - is refused out loud and counted,
// never written somewhere it does not fit.
static unsigned int g_updateSays;
static u32 g_updateCopied;  // copies that went through, and the bytes they carried
static u64 g_updateBytes;
static u32 g_updateSkipped; // of those, the ones the layer refused by name

// A run repeats this every frame; the lock uploads of the front end must not starve behind it.
// IW4x-32 5.1d: raised from 256 MiB. That number was set when nothing was drawn with the result; a
// menu run measured on the box (n17948763951686542) copied 204 of them for 212029440 bytes, which
// sits on that ceiling, and a copy that stops there is a texture the front end then draws empty.

// Copies texture data from a source texture to a destination texture, checking various conditions to ensure a valid
// copy operation.
static HRESULT WINAPI vk_d3d9_UpdateTexture(void* self, void* pSrcTexture, void* pDestTexture)
{
  struct vk_d3d9_obj* src = vk_d3d9_obj_of(pSrcTexture);
  struct vk_d3d9_obj* dst = vk_d3d9_obj_of(pDestTexture);
  struct vk_res* layer;
  u32 level, bytes = 0;
  const char* skip = "";

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_DEVICE, 31), 1);
  if (!src || !dst)
  {
    return VK_E_INVALIDARG;
  }
  if (!dst->res.made || !dst->res.isImage)
  {
    skip = "the destination has no VkImage";
  }
  else if (!src->bits || !src->capacity)
  {
    skip = "the source was never filled by a Lock";
  }
  else if (src->w != dst->w || src->h != dst->h || src->format != dst->format ||
           src->res.arraySize != dst->res.arraySize)
  {
    skip = "the two objects are not the same texture";
  }
  else if (!(layer = vk_res_get()))
  {
    skip = "no resource layer to copy through";
  }
  else
  {
    char why[128] = "";

    for (level = 0u; level < dst->res.levels; level++)
    {
      const u32 asked = vk_d3d9_level_total(src, level);
      const void* bits = vk_d3d9_level_bits(src, level, 0u);

      if (!asked || asked > src->capacity || (const char*)bits + asked > (char*)src->bits + src->capacity)
      {
        break; // a level the source's chain does not promise: the copy stops where the bytes do
      }
      if (!vk_res_upload(layer, &dst->res, level, VK_RES_ALL_SLICES, 0u, bits, asked, why,
                         sizeof(why)))
      {
        skip = why[0] ? why : "the resource layer refused the copy";
        break;
      }
      bytes += asked;
    }
    g_updateBytes += bytes;
    g_updateCopied++;
  }
  if (skip[0])
  {
    g_updateSkipped++;
  }
  if (skip[0] && g_updateSays < 6u)
  {
    g_updateSays++;
    printf("vkdev frame UpdateTexture refused: %s (src %ux%u fmt %u mirror %u -> dst %ux%u fmt %u "
           "image %d)\n",
           skip, src->w, src->h, src->format, src->capacity, dst->w, dst->h, dst->format,
           dst->res.made);
    fflush(stdout);
  }
  return VK_OK;
}

// The generated counted stubs (one per slot this file does not answer itself) and the vtables.
#include "vk_d3d9_stubs.inc"
#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4152) // a COM vtable is void*, its entries are functions - the same
                                // pragma the x64 generator wraps its own tables in
#endif
#include "vk_d3d9_vtables.inc"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

// ---- the Vulkan side of the adapter answers ----
//
// The caps, the card name and the mode list the engine reads must come from the device this run
// would draw on, not from constants. Every entry point is resolved through vkGetInstanceProcAddr -
// the same way src/backend/vk_backend.c does it - so the probe says which Vulkan loader answered and
// runs on the one that is really installed. One instance, one physical device, read once, then the
// instance is destroyed again: this is the engine's adapter probe, not the renderer, and it leaves no
// handle behind (the loader's own Vulkan half makes its own when its turn comes).
struct vk_d3d9_adapter
{
  int probed;
  int ok;
  char why[128];
  char name[64];
  char api[16];
  char type[24];
  u32 maxDim2D;
  u32 maxDim3D; // MaxVolumeExtent is answered from this: the engine's table refuses a 3D extent
               // under 256 as a fatal row, and a Vulkan device that makes 3D images has one even
               // while this renderer does not use them yet (0 = the probe never asked).
  u32 maxAniso;
  u32 maxColorTargets;
  u32 vendorId, deviceId; // IW4x-32 step 2: GetAdapterIdentifier answers the engine's own id words
                          // from this probe - on x64 the SDK struct has room for them and the engine
                          // prints them, so "unknown vendor" would be a lie the id can correct.
  u32 extensionCount; // instance extensions the Vulkan loader lists (the probe is proof it can list)
  u32 deviceCount;    // physical devices this Vulkan loader reports
  u32 fmtRows;        // formats the probe asked this device about (0 = it never asked)
  u32 fmtHeld;        // how many of them some Vulkan format of its own can hold
};

static struct vk_d3d9_adapter g_adapter;

// Returns a string name corresponding to a given physical device type enumeration value.
static const char* vk_d3d9_type_name(u32 t)
{
  switch (t)
  {
  case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
    return "integrated";
  case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
    return "discrete";
  case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
    return "virtual";
  case VK_PHYSICAL_DEVICE_TYPE_CPU:
    return "cpu";
  default:
    return "other";
  }
}

// Every format IW4x can put in a resource, with the Vulkan formats that can stand for it. The adapter
// probe asks this exact physical device about each candidate and keeps the first the device can hold,
// so the question the task asks - is this format supported? - is answered from the hardware
// ("supported where Vulkan has an equivalent"), and a format with no equivalent here, or one no
// candidate of it can cover, is refused out loud instead of waved through.
//
// A D3D9 format can have more than one equivalent because the device picks between them: a real Vulkan
// driver often has no D24_UNORM_S8_UINT at all (the box's RADV reports none) and takes a 32-bit depth
// with an 8-bit stencil for D3D9's D24S8 - which is what DXVK does on the same card, and what the
// single-candidate version of this table got wrong (run n17946798852330589 refused the engine's D24S8
// while naming the unsupported Vulkan format it had refused). Two D3D9 formats sharing one equivalent
// (DXT2/DXT3, A8/L8) is the same fact the other way round.
#define VK_D3D9_FMT_CANDIDATES 3

struct vk_d3d9_format
{
  u32 d3d9;
  const char* name;
  int depth; // a depth/stencil format: its support is the depth-attachment feature, not a tiling
  VkFormat vk[VK_D3D9_FMT_CANDIDATES]; // 0-terminated
  u32 linear;  // linearTilingFeatures of the candidate kept (the image a lock or copy touches)
  u32 optimal; // optimalTilingFeatures of that candidate (the image the device samples)
  u32 depthFeatures; // its DEPTH_STENCIL_ATTACHMENT bit, which is where a depth format says yes
  VkFormat kept; // the candidate chosen (0 = this device holds none of them)
};

static struct vk_d3d9_format g_vkFormats[] = {
  { VK_D3DFMT_R8G8B8, "R8G8B8", 0, { VK_FORMAT_R8G8B8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A8R8G8B8, "A8R8G8B8", 0, { VK_FORMAT_B8G8R8A8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_X8R8G8B8, "X8R8G8B8", 0, { VK_FORMAT_B8G8R8A8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_R5G6B5, "R5G6B5", 0, { VK_FORMAT_R5G6B5_UNORM_PACK16, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_X1R5G5B5, "X1R5G5B5", 0, { VK_FORMAT_A1R5G5B5_UNORM_PACK16, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A1R5G5B5, "A1R5G5B5", 0, { VK_FORMAT_A1R5G5B5_UNORM_PACK16, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A4R4G4B4, "A4R4G4B4", 0, { VK_FORMAT_R4G4B4A4_UNORM_PACK16, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A8, "A8", 0, { VK_FORMAT_R8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_L8, "L8", 0, { VK_FORMAT_R8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  // The rows 5.1b added because the front end really makes these. Read out of a menu run's own
  // console: A8L8 70 textures, L8 14, R32F 1 - a format with no row here is a refused texture, and
  // the step's gate refuses any refusal. A8L8 has no Vulkan format of its own (the old
  // A8L8_UNORM_PACK8 was dropped before Vulkan 1.0 and is in no header this tree builds against), so
  // it maps to the two-byte R8G8_UNORM, which holds its two bytes in the same order: the BYTES are
  // exact and the channel NAMES are not, which is a question for the sampler (5.1d), printed as a
  // stand-in below so the run never reads it as an exact match.
  { VK_D3DFMT_A8L8, "A8L8", 0, { VK_FORMAT_R8G8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A4L4, "A4L4", 0, { VK_FORMAT_R4G4_UNORM_PACK8, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_L16, "L16", 0, { VK_FORMAT_R16_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_P8, "P8", 0, { VK_FORMAT_R8_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A2B10G10R10, "A2B10G10R10", 0, { VK_FORMAT_A2B10G10R10_UNORM_PACK32, 0, 0 }, 0, 0, 0,
    0 },
  { VK_D3DFMT_A2R10G10B10, "A2R10G10B10", 0, { VK_FORMAT_A2R10G10B10_UNORM_PACK32, 0, 0 }, 0, 0, 0,
    0 },
  { VK_D3DFMT_A16B16G16R16, "A16B16G16R16", 0, { VK_FORMAT_R16G16B16A16_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_G16R16, "G16R16", 0, { VK_FORMAT_R16G16_UNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_R16F, "R16F", 0, { VK_FORMAT_R16_SFLOAT, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_G16R16F, "G16R16F", 0, { VK_FORMAT_R16G16_SFLOAT, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A16B16G16R16F, "A16B16G16R16F", 0, { VK_FORMAT_R16G16B16A16_SFLOAT, 0, 0 }, 0, 0, 0,
    0 },
  { VK_D3DFMT_R32F, "R32F", 0, { VK_FORMAT_R32_SFLOAT, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_G32R32F, "G32R32F", 0, { VK_FORMAT_R32G32_SFLOAT, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_A32B32G32R32F, "A32B32G32R32F", 0, { VK_FORMAT_R32G32B32A32_SFLOAT, 0, 0 }, 0, 0, 0,
    0 },
  { VK_D3DFMT_Q16W16V16U16, "Q16W16V16U16", 0, { VK_FORMAT_R16G16B16A16_SNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_X8L8V8U8, "X8L8V8U8", 0, { VK_FORMAT_R8G8B8A8_SNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_Q8W8V8U8, "Q8W8V8U8", 0, { VK_FORMAT_R8G8B8A8_SNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_V8U8, "V8U8", 0, { VK_FORMAT_R8G8_SNORM, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_DXT1, "DXT1", 0, { VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_DXT2, "DXT2", 0, { VK_FORMAT_BC2_UNORM_BLOCK, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_DXT3, "DXT3", 0, { VK_FORMAT_BC2_UNORM_BLOCK, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_DXT4, "DXT4", 0, { VK_FORMAT_BC3_UNORM_BLOCK, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_DXT5, "DXT5", 0, { VK_FORMAT_BC3_UNORM_BLOCK, 0, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_D16, "D16", 1, { VK_FORMAT_D16_UNORM, VK_FORMAT_D32_SFLOAT, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_D16_LOCKABLE, "D16_LOCKABLE", 1, { VK_FORMAT_D16_UNORM, VK_FORMAT_D32_SFLOAT, 0 }, 0, 0,
    0, 0 },
  { VK_D3DFMT_D24S8, "D24S8", 1,
    { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D32_SFLOAT }, 0, 0, 0, 0 },
  { VK_D3DFMT_D24X8, "D24X8", 1,
    { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D32_SFLOAT }, 0, 0, 0, 0 },
  { VK_D3DFMT_D24FS8, "D24FS8", 1,
    { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D32_SFLOAT }, 0, 0, 0, 0 },
  { VK_D3DFMT_D32, "D32", 1, { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, 0 }, 0, 0, 0, 0 },
  { VK_D3DFMT_D32F_LOCKABLE, "D32F_LOCKABLE", 1,
    { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, 0 }, 0, 0, 0, 0 },
};

// Searches an array to find and return a format structure matching the given D3D9 value.
static struct vk_d3d9_format* vk_d3d9_format_of(u32 d3d9)
{
  uint32_t i;

  for (i = 0; i < (uint32_t)(sizeof(g_vkFormats) / sizeof(g_vkFormats[0])); i++)
  {
    if (g_vkFormats[i].d3d9 == d3d9)
    {
      return &g_vkFormats[i];
    }
  }
  return NULL;
}

// Ask the device about every candidate of every row, once, and keep the first it can hold. A format
// it knows nothing about answers three zero feature words, which is Vulkan's own "no" - and the
// adapter line counts the rows the device said yes to, so a probe that found nothing (a driver or a
// libvulkan that refuses every question) is visible instead of reporting a perfect adapter.
static void vk_d3d9_format_probe(PFN_vkGetPhysicalDeviceFormatProperties query,
                                 VkPhysicalDevice device)
{
  uint32_t i, c;
  VkFormatProperties props;

  for (i = 0; i < (uint32_t)(sizeof(g_vkFormats) / sizeof(g_vkFormats[0])); i++)
  {
    struct vk_d3d9_format* f = &g_vkFormats[i];

    f->kept = 0;
    f->linear = 0;
    f->optimal = 0;
    f->depthFeatures = 0;
    g_adapter.fmtRows++;
    for (c = 0; c < VK_D3D9_FMT_CANDIDATES && f->vk[c]; c++)
    {
      uint32_t depthBit;

      query(device, f->vk[c], &props);
      // VkFormatProperties fills three feature words (linear, optimal, buffer). A depth/stencil
      // format's support is the optimal word's DEPTH_STENCIL_ATTACHMENT bit - the separate
      // depthFormatFeatures word is Vulkan 1.3 and this header predates it - so the depth answer
      // reads the word this Vulkan really fills.
      depthBit = (uint32_t)(props.optimalTilingFeatures &
                            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
      if (f->depth ? depthBit != 0 : (props.linearTilingFeatures || props.optimalTilingFeatures))
      {
        f->kept = f->vk[c];
        f->linear = (u32)props.linearTilingFeatures;
        f->optimal = (u32)props.optimalTilingFeatures;
        f->depthFeatures = depthBit;
        g_adapter.fmtHeld++;
        break;
      }
    }
    // One line per format this run can put in a resource, with the Vulkan format the device chose and
    // the three feature words behind that choice. It is part of the work list 5.1b works from: the
    // upload path has to know which Vulkan format it is making, not guess one.
    printf("vkdev fmt %u %s %s vk %u lin %x opt %x ds %x %s\n", f->d3d9, f->name,
           f->depth ? "depth" : "image", (unsigned)f->kept, f->linear, f->optimal, f->depthFeatures,
           f->kept ? "held" : "no-candidate-held");
  }
  fflush(stdout);
}

// Probes the Vulkan adapter by loading the library, querying device properties, and selecting the best discrete
// GPU.
static void vk_d3d9_adapter_probe(void)
{
  void* lib;
  PFN_vkGetInstanceProcAddr gpa;
  PFN_vkCreateInstance createInstance;
  PFN_vkEnumerateInstanceExtensionProperties enumerateExtensions;
  PFN_vkEnumeratePhysicalDevices enumerate;
  PFN_vkGetPhysicalDeviceProperties properties;
  PFN_vkGetPhysicalDeviceFormatProperties formatProperties;
  PFN_vkDestroyInstance destroyInstance;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice phys[4];
  VkPhysicalDeviceProperties props;
  VkApplicationInfo app;
  VkInstanceCreateInfo ci;
  uint32_t count = 0, asked = 0;
  VkResult enumerated;
  const char* libName = getenv("IW4X_VULKAN_LIB");

  g_adapter.probed = 1;
  if (g_adapter.ok)
  {
    return; // already read: the engine asks (adapter count, then caps) more than once per run, and a
            // second probe would print the whole format list again
  }
  if (!libName || !*libName)
  {
    libName = "libvulkan.so.1";
  }
  lib = dlopen(libName, RTLD_NOW | RTLD_LOCAL);
  if (!lib)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why), "no Vulkan loader (%s)", dlerror());
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    fflush(stdout);
    return;
  }
  gpa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
  if (!gpa)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why), "%s has no vkGetInstanceProcAddr", libName);
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    fflush(stdout);
    return;
  }
  // Only the instance-creation entry points may be resolved with a null instance; the Vulkan loader
  // answers null for every per-instance command until the instance exists. Asking for
  // vkEnumeratePhysicalDevices before it existed made the probe say "no adapter probe entry point"
  // and the caps, the card name and the limits fell back to constants (run of 2026-11-14).
  createInstance = (PFN_vkCreateInstance)gpa(VK_NULL_HANDLE, "vkCreateInstance");
  enumerateExtensions =
      (PFN_vkEnumerateInstanceExtensionProperties)gpa(VK_NULL_HANDLE,
                                                     "vkEnumerateInstanceExtensionProperties");
  if (!createInstance || !enumerateExtensions)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why),
             "%s has no vkCreateInstance / vkEnumerateInstanceExtensionProperties", libName);
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    fflush(stdout);
    return;
  }

  memset(&app, 0, sizeof(app));
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "iw4x-native";
  app.pEngineName = "iw4x32 native D3D9 object";
  app.apiVersion = VK_API_VERSION_1_0;
  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ci.pApplicationInfo = &app;
  if (createInstance(&ci, NULL, &instance) != VK_SUCCESS || instance == VK_NULL_HANDLE)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why), "vkCreateInstance refused");
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    return;
  }
  enumerate = (PFN_vkEnumeratePhysicalDevices)gpa(instance, "vkEnumeratePhysicalDevices");
  properties = (PFN_vkGetPhysicalDeviceProperties)gpa(instance, "vkGetPhysicalDeviceProperties");
  formatProperties =
      (PFN_vkGetPhysicalDeviceFormatProperties)gpa(instance, "vkGetPhysicalDeviceFormatProperties");
  destroyInstance = (PFN_vkDestroyInstance)gpa(instance, "vkDestroyInstance");
  if (!enumerate || !properties || !destroyInstance)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why), "the instance answered no device-query entry point");
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    fflush(stdout);
    return;
  }
  // Two calls, the Vulkan way: ask how many devices there are, then read them. One call with a
  // single-slot array - what this did before - came back VK_INCOMPLETE on the test box's desktop and
  // the probe called that "no physical device", so every limit fell back to 0 and three of the
  // engine's own caps rows went fatal (the run of 2026-11-14).
  count = 0;
  enumerated = enumerate(instance, &count, NULL);
  if ((enumerated != VK_SUCCESS && enumerated != VK_INCOMPLETE) || count == 0)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why), "no physical device (count %u, %d)", count,
             (int)enumerated);
    destroyInstance(instance, NULL);
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    return;
  }
  g_adapter.deviceCount = count;
  asked = count < 4 ? count : 4;
  enumerated = enumerate(instance, &asked, phys);
  if ((enumerated != VK_SUCCESS && enumerated != VK_INCOMPLETE) || asked == 0)
  {
    snprintf(g_adapter.why, sizeof(g_adapter.why), "the device list refused (%d, count %u)",
             (int)enumerated, asked);
    destroyInstance(instance, NULL);
    printf("vkdev adapter vulkan 0 why \"%s\"\n", g_adapter.why);
    return;
  }
  properties(phys[0], &props);
  // The card this run would draw on, not whichever one the loader happened to list first: when the
  // desktop has a software device as well, its limits are not the limits of the renderer. The index
  // is kept too - the format probe below has to ask the SAME device whose name and limits are kept.
  {
    uint32_t i;
    uint32_t chosen = 0;

    for (i = 1; i < asked; i++)
    {
      VkPhysicalDeviceProperties other;

      properties(phys[i], &other);
      if (other.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU &&
          props.deviceType != VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
      {
        props = other;
        chosen = i;
      }
    }
    // Every format IW4x can ask about, held or refused by this exact device. Answered once per probe
    // so the engine's own format questions cost a table lookup, not a Vulkan call.
    if (formatProperties)
    {
      vk_d3d9_format_probe(formatProperties, phys[chosen]);
      // A probe that every format says no to is as broken as one that says yes to everything: it
      // means the table, the driver or the library is not answering, and every format question this
      // run then answers "refused". Say so on its own line - the counts travel in the adapter line.
      if (!g_adapter.fmtHeld)
      {
        printf("vkdev adapter FATAL the format probe asked %u format(s) and the device held none of "
               "them\n", g_adapter.fmtRows);
        fflush(stdout);
      }
    }
  }
  g_adapter.ok = 1;
  snprintf(g_adapter.name, sizeof(g_adapter.name), "%.63s", props.deviceName);
  snprintf(g_adapter.type, sizeof(g_adapter.type), "%s", vk_d3d9_type_name(props.deviceType));
  g_adapter.maxDim2D = props.limits.maxImageDimension2D;
  g_adapter.maxDim3D = props.limits.maxImageDimension3D;
  g_adapter.maxAniso = (u32)props.limits.maxSamplerAnisotropy;
  g_adapter.maxColorTargets = props.limits.maxColorAttachments;
  g_adapter.vendorId = props.vendorID; // IW4x-32 step 2
  g_adapter.deviceId = props.deviceID;
  // The same loader call the renderer's own extension probe makes: asked with a null layer name, it
  // returns how many instance extensions this loader can enable. Proof the loader answers that
  // question, kept in the run's line below - and a probe that dlopened something that is not a real
  // Vulkan loader still reports an instance and a device, so the list is checked for the one thing
  // the windowed renderer needs (a surface extension). A probe that cannot see THAT is broken, and
  // this line says so instead of reporting a perfect adapter.
  {
    uint32_t exts = 0;
    uint32_t i;
    VkExtensionProperties listed[32];
    int surface = 0;

    enumerateExtensions(NULL, &exts, NULL);
    g_adapter.extensionCount = exts;
    if (exts > 32)
    {
      exts = 32;
    }
    if (enumerateExtensions(NULL, &exts, listed) == VK_SUCCESS)
    {
      for (i = 0; i < exts; i++)
      {
        if (strstr(listed[i].extensionName, "surface") != NULL)
        {
          surface = 1;
        }
      }
    }
    if (!surface)
    {
      snprintf(g_adapter.why, sizeof(g_adapter.why),
               "the adapter probe listed %u extension(s) and no surface extension",
               g_adapter.extensionCount);
      printf("vkdev adapter FATAL %s\n", g_adapter.why);
      fflush(stdout);
    }
  }
  snprintf(g_adapter.api, sizeof(g_adapter.api), "%u.%u", VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion));
  // The card the Options -> Video screen names, and the device that will draw when 5.1b brings the
  // renderer up: named here so a run says which hardware its answers came from.
  printf("vkdev adapter vulkan 1 name \"%s\" type %s api %s devices %u dim2d %u dim3d %u aniso %u rts %u exts %u fmts %u/%u\n",
         g_adapter.name, g_adapter.type, g_adapter.api, g_adapter.deviceCount, g_adapter.maxDim2D,
         g_adapter.maxDim3D, g_adapter.maxAniso, g_adapter.maxColorTargets, g_adapter.extensionCount,
         g_adapter.fmtHeld, g_adapter.fmtRows);
  fflush(stdout);
  iw4x32_backend_note_vk_device(g_adapter.name);
  destroyInstance(instance, NULL);
}

// The generated table's vtable for an interface, once the table is in (vk_d3d9_vtables.inc).
/* ---- 5.1b: the resources ARE Vulkan objects ----
 *
 * 5.1a handed the engine objects with a malloc'ed mirror behind them. This is the half that makes
 * this step's claim: every texture, cube, volume, vertex buffer and index buffer the front end
 * creates is a VkImage or a VkBuffer on the loader's own Vulkan device (src/backend/vk_res.c), the
 * bytes the engine writes through LockRect / Lock go up through a staging buffer, and some of that
 * is copied back out of the image and compared byte for byte with the bytes the engine wrote.
 *
 * The format question is answered by the device, not by a table of hopes: the adapter probe asked
 * this physical device about every VkFormat the map below can pick (its "vkdev fmt" lines), so a
 * D3D9 format with no row in the map, or no candidate that device holds, is REFUSED and named. A
 * refused resource never gets its mirror reported as if it were on the GPU: the create says
 * E_NOTIMPL and the log says which format, which VkFormat was asked for, and why.
 *
 * A SURFACE is not an object of its own. GetBackBuffer names the swap chain's image (that is 5.1c),
 * and GetSurfaceLevel / GetCubeMapSurface name a level of a texture that already has an image;
 * making a second VkImage for either would duplicate bytes the engine never asked to duplicate. So
 * a surface keeps a mirror and answers LockRect / UnlockRect through it, and says nothing about an
 * image it does not have.
 *
 * The budget, measured: a menu run creates ~2500 textures and closes ~11000 locks (the census of
 * run n17946924482531364), and 5.1b draws nothing with any of them. Every one of them still gets a
 * Vulkan object - that is the claim - but the bytes go up under a byte budget and the reading-back
 * under a small count. Both are printed by "vkdev res layer": uploads, uploads_skipped, mem_stalls.
 * "The layer stopped uploading" is a fact the run states, not something a green gate hides.
 */

// IW4x-32: there is no limit on the bytes a run may upload. There was one (2.5 GB, a leftover of the
// first tests), and a client that played past it drew stale vertices and textures from then on.
// How many of the objects this run filled get their bytes read back off the device. The gate asks
// for one; a handful is proof it is not a one-off, and each one costs a queue submission.
#ifndef VK_RES_READBACK_MAX
#define VK_RES_READBACK_MAX 6u
#endif
// The read-back compares this many bytes of what the engine wrote with what the image answers.
#define VK_RES_PROOF_BYTES 64u

static u32 g_resMade;     // Vulkan objects this run made (images and buffers)
static u32 g_resRefused;  // resources it refused, each one named in the log
static u32 g_resWrites;   // Unlocks that took the engine's bytes into the object
static u32 g_resSkips;    // Unlocks whose upload failed
static u32 g_resReadbacks; // objects whose bytes came back and were compared
static u64 g_uploadBytes; // bytes THIS layer pushed, a part of the layer's own total
static struct vk_d3d9_obj* g_wroteList; // filled objects, newest first, for the read-backs
static u32 g_wroteCount;
// The list has two threads on it: the fastfile thread fills a texture and links it here, and the
// render thread presents (which is where the census, and until now the read-backs, ran). Released
// objects come off it from wherever the engine let the object go. One lock on the list; the objects
// themselves are never freed while the pool block lives, so a pointer taken off it stays readable.
static pthread_mutex_t g_wroteLock = PTHREAD_MUTEX_INITIALIZER;

static void vk_d3d9_prove(struct vk_d3d9_obj* o); // defined with the read-backs, below

// The objects with bytes to prove, as a bounded list of slots that are still alive: the read-back
// takes the newest few (the ones the front end filled last) and a released object leaves the list.
static void vk_d3d9_wrote_link(struct vk_d3d9_obj* o)
{
  pthread_mutex_lock(&g_wroteLock);
  if (o->wrote)
  {
    pthread_mutex_unlock(&g_wroteLock);
    return;
  }
  o->wrote = 1;
  o->wroteNext = g_wroteList;
  g_wroteList = o;
  g_wroteCount++;
  while (g_wroteCount > VK_RES_READBACK_MAX * 4u && g_wroteList)
  {
    struct vk_d3d9_obj* last = g_wroteList;

    while (last->wroteNext && last->wroteNext->wroteNext)
    {
      last = last->wroteNext;
    }
    last->wroteNext->wrote = 0;
    last->wroteNext = last->wroteNext->wroteNext;
    g_wroteCount--;
  }
  pthread_mutex_unlock(&g_wroteLock);
}

// Removes a given object from a linked list while protecting access with a mutex.
static void vk_d3d9_wrote_unlink(struct vk_d3d9_obj* o)
{
  struct vk_d3d9_obj** p;

  pthread_mutex_lock(&g_wroteLock);
  p = &g_wroteList;
  while (*p)
  {
    if (*p == o)
    {
      *p = o->wroteNext;
      o->wroteNext = NULL;
      o->wrote = 0;
      if (g_wroteCount)
      {
        g_wroteCount--;
      }
      pthread_mutex_unlock(&g_wroteLock);
      return;
    }
    p = &(*p)->wroteNext;
  }
  pthread_mutex_unlock(&g_wroteLock);
}

// The name the log prints for a Vulkan format the map chose. Named in full - "vkdev res tex ... ->
// VK_FORMAT_BC3_UNORM_BLOCK" is the line the gate reads, and a number in it is a number the reader
// has to look up.
static const char* vk_d3d9_vk_name(VkFormat f)
{
  switch (f)
  {
  case VK_FORMAT_R8G8B8_UNORM:
    return "VK_FORMAT_R8G8B8_UNORM";
  case VK_FORMAT_B8G8R8A8_UNORM:
    return "VK_FORMAT_B8G8R8A8_UNORM";
  case VK_FORMAT_R5G6B5_UNORM_PACK16:
    return "VK_FORMAT_R5G6B5_UNORM_PACK16";
  case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
    return "VK_FORMAT_A1R5G5B5_UNORM_PACK16";
  case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
    return "VK_FORMAT_R4G4B4A4_UNORM_PACK16";
  case VK_FORMAT_R8_UNORM:
    return "VK_FORMAT_R8_UNORM";
  case VK_FORMAT_R8G8_UNORM:
    return "VK_FORMAT_R8G8_UNORM";
  case VK_FORMAT_R4G4_UNORM_PACK8:
    return "VK_FORMAT_R4G4_UNORM_PACK8";
  case VK_FORMAT_R16_UNORM:
    return "VK_FORMAT_R16_UNORM";
  case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
    return "VK_FORMAT_A2B10G10R10_UNORM_PACK32";
  case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    return "VK_FORMAT_A2R10G10B10_UNORM_PACK32";
  case VK_FORMAT_R16G16B16A16_UNORM:
    return "VK_FORMAT_R16G16B16A16_UNORM";
  case VK_FORMAT_R16G16_UNORM:
    return "VK_FORMAT_R16G16_UNORM";
  case VK_FORMAT_R16_SFLOAT:
    return "VK_FORMAT_R16_SFLOAT";
  case VK_FORMAT_R16G16_SFLOAT:
    return "VK_FORMAT_R16G16_SFLOAT";
  case VK_FORMAT_R16G16B16A16_SFLOAT:
    return "VK_FORMAT_R16G16B16A16_SFLOAT";
  case VK_FORMAT_R32_SFLOAT:
    return "VK_FORMAT_R32_SFLOAT";
  case VK_FORMAT_R32G32_SFLOAT:
    return "VK_FORMAT_R32G32_SFLOAT";
  case VK_FORMAT_R32G32B32A32_SFLOAT:
    return "VK_FORMAT_R32G32B32A32_SFLOAT";
  case VK_FORMAT_R16G16B16A16_SNORM:
    return "VK_FORMAT_R16G16B16A16_SNORM";
  case VK_FORMAT_R8G8B8A8_SNORM:
    return "VK_FORMAT_R8G8B8A8_SNORM";
  case VK_FORMAT_R8G8_SNORM:
    return "VK_FORMAT_R8G8_SNORM";
  case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    return "VK_FORMAT_BC1_RGBA_UNORM_BLOCK";
  case VK_FORMAT_BC2_UNORM_BLOCK:
    return "VK_FORMAT_BC2_UNORM_BLOCK";
  case VK_FORMAT_BC3_UNORM_BLOCK:
    return "VK_FORMAT_BC3_UNORM_BLOCK";
  case VK_FORMAT_D16_UNORM:
    return "VK_FORMAT_D16_UNORM";
  case VK_FORMAT_D24_UNORM_S8_UINT:
    return "VK_FORMAT_D24_UNORM_S8_UINT";
  case VK_FORMAT_D32_SFLOAT:
    return "VK_FORMAT_D32_SFLOAT";
  case VK_FORMAT_D32_SFLOAT_S8_UINT:
    return "VK_FORMAT_D32_SFLOAT_S8_UINT";
  default:
    return "vkformat-unknown";
  }
}

// One "vkdev res tex ..." / "vkdev res buf ..." line: what the front end asked for, what this
// device's answer was, and whether an object exists now. The gate counts these lines and refuses a
// run in which any of them says `refused`, so the line has to be the whole truth: `ok` only when a
// VkImage or VkBuffer was made and bound to device memory.
static void vk_d3d9_res_say(struct vk_d3d9_obj* o, int ok, const char* fmtName, VkFormat vk,
                            const char* why)
{
  if (o->bytes)
  {
    printf("vkdev res buf %s %u obj %p %s", o->iface == VKD9_IF_VBUFFER ? "vb" : "ib", o->bytes,
           (void*)o, ok ? "ok" : "refused");
    if (!ok)
    {
      printf(" why \"%s\"", why && *why ? why : "no reason given");
    }
    printf("\n");
  }
  else
  {
    printf("vkdev res tex %ux%u mips %u fmt %s -> %s obj %p %s", o->w, o->h,
           vk_d3d9_level_count(o), fmtName && *fmtName ? fmtName : "?",
           vk ? vk_d3d9_vk_name(vk) : "no-vulkan-format", (void*)o, ok ? "ok" : "refused");
    if (!ok)
    {
      printf(" why \"%s\"", why && *why ? why : "no reason given");
    }
    if (o->depth)
    {
      printf(" slices %u", o->depth); // a volume's third extent: the line still starts as the gate
    }                                 // reads it, and the run states what kind of image it made
    printf("\n");
  }
  fflush(stdout);
}

// Make the Vulkan object behind one resource. Called by the create answers, after the object knows
// its extent / format / length and before any lock can answer on it.
static void vk_d3d9_probe_once(void)
{
  vk_d3d9_adapter_probe();
}

// Attempts to create a resource, returning early if the object is null or already made.
static void vk_d3d9_resource_make(struct vk_d3d9_obj* o)
{
  struct vk_d3d9_format* f;
  struct vk_res* layer;
  char why[180];

  why[0] = 0;
  if (!o || o->res.made)
  {
    return;
  }
  if (!g_adapter.probed)
  {
    // The VkFormats below are the ones THIS device said yes to, and the probe runs once: two
    // fastfile threads creating their first textures at the same moment must not each bring an
    // instance up and write the answers over each other.
    static pthread_once_t probeOnce = PTHREAD_ONCE_INIT;

    pthread_once(&probeOnce, vk_d3d9_probe_once);
  }

  if (o->bytes) // a vertex or index buffer: no format question, a length answer
  {
    layer = vk_res_get();
    if (layer && vk_res_make_buffer(layer, &o->res, o->bytes, why, sizeof(why)))
    {
      g_resMade++;
      vk_d3d9_res_say(o, 1, 0, 0, 0);
      return;
    }
    g_resRefused++;
    vk_d3d9_res_say(o, 0, 0, 0, why[0] ? why : vk_res_why());
    return;
  }

  // A texture, cube, volume or the device's own render target: its D3D9 format has to have a row in
  // the map AND a candidate this device holds. Anything else is refused by name.
  f = vk_d3d9_format_of(o->format);
  if (!f)
  {
    g_resRefused++;
    vk_d3d9_res_say(o, 0, "unknown", 0, "no VkFormat row for this D3DFORMAT");
    return;
  }
  if (!f->kept)
  {
    g_resRefused++;
    vk_d3d9_res_say(o, 0, f->name, 0, "this device holds no Vulkan format that can hold it");
    return;
  }
  layer = vk_res_get();
  if (!layer)
  {
    g_resRefused++;
    vk_d3d9_res_say(o, 0, f->name, f->kept, vk_res_why());
    return;
  }
  {
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                              VK_IMAGE_USAGE_SAMPLED_BIT; // IW4x-32: every one of them can be a texture

    if ((o->targetUsage & 1u) && !vk_res_depth_format(f->kept))
    {
      usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }

    if (vk_res_depth_format(f->kept))
    {
      usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT; // Vulkan makes no image of a depth
    }                                                       // format without it
    if (!vk_res_make_image(layer, &o->res, o->w, o->h, o->depth, o->res.levels, o->res.arraySize,
                           o->format, f->kept, usage, why, sizeof(why)))
    {
      g_resRefused++;
      vk_d3d9_res_say(o, 0, f->name, f->kept, why);
      return;
    }
  }
  g_resMade++;
  vk_d3d9_res_say(o, 1, f->name, f->kept, 0);
}

// The matching Unlock of a Lock / LockRect / LockBox. The bytes the engine wrote into the mirror go
// into the VkImage / VkBuffer now, and the run prints what they were: the first bytes of the level
// or range it filled, in hex, so the read-back of the same object has something to be compared with.
// NULL means "the answer stands" (S_OK); the engine's Unlock never fails because of us.
// IW4x-32 (task 556): a buffer at least this big keeps a shadow of its device copy (one malloc of its
// size, made on its first upload), and its Unlock uploads only the bytes that changed.

// The span of [off, off+len) where the engine's bytes differ from what the device holds, in 4 KB
// blocks. 1 = upload *upOff/*upLen; 0 = nothing changed. A buffer with no shadow yet (its first
// upload, or a malloc that failed) uploads the whole range.
static int vk_d3d9_changed_span(struct vk_d3d9_obj* o, u32 off, u32 len, u32* upOff, u32* upLen)
{
  const unsigned char* a = (const unsigned char*)o->bits;
  const unsigned char* b = (const unsigned char*)o->shadow;
  const u32 block = 4096u;
  u32 lo = off, hi = off + len, first, last, n;

  *upOff = off;
  *upLen = len;
  // A Lock that names a small range (every index batch, about 190 a frame) says itself what was written:
  // compare just that. Asking for the pages costs more than the bytes do - 12 to 35 us, and 15 more for
  // the next write to each page. The pages stay marked, so a whole lock after it still sees them.
  if (o->watched && !(b && o->lockSize && len <= 65536u))
  {
    // The pages written since the last time this was asked, and the watch on them started again.
    u32 dirtyLo = o->capacity, dirtyHi = 0u;
    void* pages[256];
    ULONG_PTR got, k;
    DWORD grain = 0;
    int known = !o->watchLost;

    do
    {
      got = sizeof(pages) / sizeof(pages[0]);
      if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, o->bits, o->capacity, pages, &got, &grain) != 0)
      {
        known = 0;
        break;
      }
      for (k = 0; k < got; k++)
      {
        const u32 at = (u32)((const unsigned char*)pages[k] - a);

        dirtyLo = at < dirtyLo ? at : dirtyLo;
        dirtyHi = at + grain > dirtyHi ? at + grain : dirtyHi;
      }
    } while (got == sizeof(pages) / sizeof(pages[0]));
    o->watchLost = 0;
    if (known && b)
    {
      // Bytes written outside the locked range are kept for the Unlock that covers them, as before.
      if (dirtyLo < off || dirtyHi > off + len)
      {
        o->watchLost = 1;
      }
      lo = dirtyLo > lo ? dirtyLo : lo;
      hi = dirtyHi < hi ? dirtyHi : hi;
    }
  }
  if (!b || !len)
  {
    return len != 0u;
  }
  while (lo < hi)
  {
    n = hi - lo < block ? hi - lo : block;
    if (memcmp(a + lo, b + lo, n) != 0)
    {
      break;
    }
    lo += n;
  }
  if (lo >= hi)
  {
    return 0;
  }
  first = lo;
  while (hi > first)
  {
    n = hi - first < block ? hi - first : block;
    if (memcmp(a + hi - n, b + hi - n, n) != 0)
    {
      break;
    }
    hi -= n;
  }
  last = hi;
  // whole blocks keep the copy aligned; trim to the exact first/last differing byte inside them
  while (first < last && a[first] == b[first])
  {
    first++;
  }
  while (last > first && a[last - 1u] == b[last - 1u])
  {
    last--;
  }
  *upOff = first;
  *upLen = last - first;
  return *upLen != 0u;
}

// Writes resource data to the device, which is needed to synchronize the resource state between the host and
// device.
static void* vk_d3d9_resource_write(struct vk_d3d9_obj* o, int isCube)
{
  struct vk_res* layer;
  char why[180];
  char hex[(VK_RES_PROOF_BYTES + 1) * 2 + 1];
  u32 level = o->lockLevel;
  u32 face = isCube ? o->lockFace : 0u;
  u32 asked;
  void* bits;

  why[0] = 0;
  if (!o || !o->res.made || !o->bits || !o->capacity)
  {
    return NULL; // a mirror-only object (a surface) or one that was refused: no upload to claim
  }
  layer = vk_res_get();
  if (!layer)
  {
    return NULL;
  }
  if (!o->res.isImage)
  {
    u32 off = o->lockOffset < o->capacity ? o->lockOffset : 0u;
    u32 len = o->lockSize && off + o->lockSize <= o->capacity ? o->lockSize : o->capacity - off;

    u32 upOff = off, upLen = len;

    // IW4x-32 (task 556): the engine's dynamic 9 MB vertex buffer is locked WHOLE (offset 0, size 0)
    // for every batch it appends, so each Unlock pushed all 9 MB for a few hundred new bytes. A front
    // end that sat ~2.5 minutes spent the run's upload budget, every later Unlock closed without an
    // upload ("bytes up 2685525232 budget 2684354560 | skipped 17468"), and from then on every frame
    // drew stale vertices: black, in the vk run and the seam run alike. A big buffer now keeps a shadow
    // of what its VkBuffer holds and uploads only the span that differs; the device copy still equals
    // the engine's bytes over the whole range, so the proof line below reads exactly as before.
    if (o->capacity >= VK_D3D9_SHADOW_MIN && !vk_d3d9_changed_span(o, off, len, &upOff, &upLen))
    {
      g_resWrites++;
      o->fillBytes = len;
      return NULL; // the device already holds every byte of this lock
    }
    if (!vk_target_buffer_write(&o->res, upOff, upLen, o->bits) &&
        !vk_res_upload_buffer(layer, &o->res, upOff, upLen, (char*)o->bits + upOff, why, sizeof(why)))
    {
      o->watchLost = 1;
      g_resSkips++;
      printf("vkdev res upload failed %s obj %p why \"%s\"\n", vk_d3d9_iface_names[o->iface],
             (void*)o, why);
      fflush(stdout);
      return NULL;
    }
    if (o->shadow)
    {
      memcpy((char*)o->shadow + upOff, (char*)o->bits + upOff, upLen);
    }
    else if (o->capacity >= VK_D3D9_SHADOW_MIN && (o->shadow = malloc(o->capacity)) != NULL)
    {
      // the first upload of a big buffer: from here on the shadow is what the device holds - the
      // whole buffer, because a range this upload did not cover was never written by anyone
      memset(o->shadow, 0, o->capacity);
      memcpy((char*)o->shadow + upOff, (char*)o->bits + upOff, upLen);
    }
    g_uploadBytes += upLen;
    g_cost.uploads++;
    g_cost.uploadBytes += upLen;
    g_resWrites++;
    o->fillBytes = len;
    if (VK_D3D9_SAMPLE(g_sayWrote)) // the text is made only when it is printed: this runs ~200 times a frame
    {
      vk_res_hex((char*)o->bits + off, len < VK_RES_PROOF_BYTES ? len : VK_RES_PROOF_BYTES, hex, sizeof(hex));
      printf("vkdev res wrote %s obj %p level 0 bytes %u first %s\n", vk_d3d9_iface_names[o->iface], (void*)o, len, hex);
      fflush(stdout);
    }
    vk_d3d9_wrote_link(o);
    vk_d3d9_prove(o); // the copy back, now, on this thread
    return NULL;
  }

  asked = vk_d3d9_level_total(o, level);
  bits = vk_d3d9_level_bits(o, level, face);
  if (!asked || asked > o->capacity)
  {
    return NULL; // a level the chain does not promise: nothing to upload, nothing to claim
  }
  if (!vk_res_upload(layer, &o->res, level, VK_RES_ALL_SLICES, face, bits, asked, why,
                     sizeof(why)))
  {
    printf("vkdev res upload failed %s obj %p level %u why \"%s\"\n", vk_d3d9_iface_names[o->iface],
           (void*)o, level, why);
    fflush(stdout);
    return NULL;
  }
  g_uploadBytes += asked;
  g_resWrites++;
  o->fillBytes = asked;
  if (VK_D3D9_SAMPLE(g_sayWrote))
  {
    vk_res_hex(bits, asked < VK_RES_PROOF_BYTES ? asked : VK_RES_PROOF_BYTES, hex, sizeof(hex));
    printf("vkdev res wrote %s obj %p level %u bytes %u first %s\n", vk_d3d9_iface_names[o->iface], (void*)o, level, asked, hex);
    fflush(stdout);
  }
  vk_d3d9_wrote_link(o);
  vk_d3d9_prove(o); // the copy back, now, on this thread
  return NULL;
}

// Copy the bytes of an object back out of the device and print them next to the verdict: the same
// first bytes, or not. This is the measurement the step rests on - an upload nobody can see is an
// assumption - so the loader does not grade it here: the gate compares the two hex strings itself
// (and the harness corrupts one digit of one of these lines to show that it can tell).
static void vk_d3d9_read_back(struct vk_d3d9_obj* o)
{
  struct vk_res* layer = vk_res_existing();
  unsigned char got[VK_RES_PROOF_BYTES];
  char hexWrote[(VK_RES_PROOF_BYTES + 1) * 2 + 1];
  char hexRead[(VK_RES_PROOF_BYTES + 1) * 2 + 1];
  char why[180];
  u32 level = o->lockLevel;
  u32 face = o->iface == VKD9_IF_CUBE ? o->lockFace : 0u;
  u32 asked = 0;
  u32 gotBytes = 0;
  void* bits;

  why[0] = 0;
  if (!layer || !o->res.made || !o->bits)
  {
    return;
  }
  if (!o->res.isImage)
  {
    u32 len = o->res.bytes < VK_RES_PROOF_BYTES ? o->res.bytes : VK_RES_PROOF_BYTES;

    if (!vk_res_readback_buffer(layer, &o->res, 0, len, got, &gotBytes, why, sizeof(why)))
    {
      printf("vkdev res readback failed %s obj %p why \"%s\"\n", vk_d3d9_iface_names[o->iface],
             (void*)o, why);
      fflush(stdout);
      return;
    }
    // the verdict is a byte compare of the bytes this line prints, never a checksum of them
    int ok = gotBytes == len && !memcmp(o->bits, got, len);
    vk_res_hex(o->bits, len, hexWrote, sizeof(hexWrote));
    vk_res_hex(got, gotBytes, hexRead, sizeof(hexRead));
    printf("vkdev res readback %s obj %p level 0 bytes %u first %s %s\n",
           vk_d3d9_iface_names[o->iface], (void*)o, gotBytes, hexRead, ok ? "match" : "no-match");
    fflush(stdout);
    g_resReadbacks++;
    return;
  }

  asked = vk_d3d9_level_total(o, level);
  bits = vk_d3d9_level_bits(o, level, face);
  if (!asked || asked > o->capacity)
  {
    return;
  }
  if (!vk_res_readback(layer, &o->res, level, face, got, VK_RES_PROOF_BYTES, &gotBytes, why,
                       sizeof(why)))
  {
    printf("vkdev res readback failed %s obj %p level %u why \"%s\"\n",
           vk_d3d9_iface_names[o->iface], (void*)o, level, why);
    fflush(stdout);
    return;
  }
  {
    u32 proof = asked < VK_RES_PROOF_BYTES ? asked : VK_RES_PROOF_BYTES; // the bytes both sides can
    int ok = gotBytes >= proof && !memcmp(bits, got, proof);             // show: the same compare

    vk_res_hex(bits, proof, hexWrote, sizeof(hexWrote));
    vk_res_hex(got, gotBytes < proof ? gotBytes : proof, hexRead, sizeof(hexRead));
    printf("vkdev res readback %s obj %p level %u bytes %u first %s %s\n",
           vk_d3d9_iface_names[o->iface], (void*)o, level, gotBytes, hexRead,
           ok ? "match" : "no-match");
  }
  fflush(stdout);
  g_resReadbacks++;
}

// How many objects a run proves: each proof is an upload plus a queue submission and a copy back.

// Can this object's bytes be proved? The read-back compares the first VK_RES_PROOF_BYTES of a level,
// so the fill has to have covered that many bytes (a lock of a 16x16 mip fills 256 bytes, a partial
// lock of a level fills less). A level over the row-group size is skipped too: the layer uploads such
// a level in several staging passes, and 5.1b's claim is about the bytes, not about the driver's big
// copy path - the run says which objects it proved and which it left alone.
#ifndef VK_RES_PROVE_MAX_LEVEL
#define VK_RES_PROVE_MAX_LEVEL (64u * 1024u)
#endif

// Tells if a resource holds enough written bytes to be checked by copying it back from the GPU.
static int vk_d3d9_provable(struct vk_d3d9_obj* o)
{
  u32 levelBytes;

  if (!o->res.made || !o->bits || o->fillBytes < VK_RES_PROOF_BYTES)
  {
    return 0;
  }
  if (!o->res.isImage)
  {
    // A buffer is proved from its first byte: an engine fill of a range in the middle of one says
    // nothing about the bytes at offset 0 the copy back brings.
    return o->lockOffset == 0u && o->res.bytes >= VK_RES_PROOF_BYTES;
  }
  if (o->res.depth)
  {
    return 0; // a volume level is a stack of slices; the window the read-back names is one of them
  }
  levelBytes = vk_d3d9_level_total(o, o->lockLevel);
  return levelBytes >= VK_RES_PROOF_BYTES && levelBytes <= VK_RES_PROVE_MAX_LEVEL;
}

// Prove THIS object now, on the thread that has just filled it. Reading the bytes back at the census
// instead - the census prints on the render thread, at Present - reached into an object the fastfile
// thread could be re-locking at that moment, and into a command buffer and a staging buffer that the
// same thread was recording an upload into: the box run of 2026-11-15 died in exactly that place,
// with a DISPATCH c0000005 inside libvulkan_radeon.so's barrier code and transition_image as its
// innermost loader frame. Filling and proving one object on one thread, with the bytes still the
// newest the device holds, is the same measurement with no second thread in it.
static void vk_d3d9_prove(struct vk_d3d9_obj* o)
{
  if (g_resReadbacks >= VK_RES_READBACK_MAX || o->proved || !vk_d3d9_provable(o))
  {
    return;
  }
  o->proved = 1;
  vk_d3d9_read_back(o);
}

// The object layer's own line, printed with the census. The layer prints its totals (vkdev res
// layer); this says what the object layer asked for and what it could not do - which is how a
// refused format or a spent upload budget is visible in the same table the gate reads.
static void vk_d3d9_resource_report(void)
{
  if (!g_resMade && !g_resRefused && !g_resWrites)
  {
    return;
  }
  printf("vkdev res objects made %u refused %u | locks filled %u failed %u | bytes up %llu"
         " | read-backs %u\n",
         g_resMade, g_resRefused, g_resWrites, g_resSkips,
         (unsigned long long)g_uploadBytes, g_resReadbacks);
  // 5.1d: the copies the engine asked the device to do inside itself. Its own moving background comes
  // through this slot, so a run that skipped them draws a front end without one.
  if (g_updateCopied || g_updateSkipped)
  {
    printf("vkdev frame updates copied %u skipped %u bytes %llu\n", g_updateCopied,
           g_updateSkipped, (unsigned long long)g_updateBytes);
  }
  fflush(stdout);
}

// Returns the appropriate virtual function table pointer based on the provided interface ID.
static void** vk_d3d9_vtable_of(u32 iface)
{
  return iface < VK_D3D9_VTABLE_COUNT ? vk_d3d9_vtables[iface] : NULL;
}

// ---- IUnknown (the same three for every interface: `self` says which object and which interface) ----

// Checks if the object supports a given interface and returns a pointer to it if it does.
static HRESULT WINAPI vk_d3d9_QueryInterface(void* self, const void* iid, void* ppvObj)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);
  void** out = (void**)ppvObj;

  if (!out)
  {
    return VK_E_INVALIDARG;
  }
  *out = NULL;
  if (!iid)
  {
    return VK_E_INVALIDARG;
  }
  vk_d3d9_count((unsigned int)vk_d3d9_row(o ? o->iface : 0, 0), 1);
  // The object answers the interface the engine already holds. Nothing in the reference exe calls
  // QueryInterface at all (the boundary file proves no such slot), so this is the whole answer for
  // today: an object we do not recognise is refused and named, and an interface the engine asks an
  // object to grow into is the same case - no interface of the wrong shape is ever handed out.
  if (o && o->iface < VK_D3D9_IFACE_COUNT)
  {
    *out = o;
    o->ref++;
    return VK_OK;
  }
  vk_d3d9_unimplemented(o && o->iface < VK_D3D9_IFACE_COUNT ? vk_d3d9_iface_names[o->iface] : "?",
                        "QueryInterface");
  return VK_E_NOINTERFACE;
}

// Increments the reference count of the object and updates a counter associated with the object's interface.
static u32 WINAPI vk_d3d9_AddRef(void* self)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);

  if (!o)
  {
    return 0;
  }
  o->ref++;
  vk_d3d9_count((unsigned int)vk_d3d9_row(o->iface, 1), 1);
  return o->ref;
}

// Decrements a reference count and cleans up associated resources if the count reaches zero, preventing memory
// leaks.
static u32 WINAPI vk_d3d9_Release(void* self)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);

  if (!o)
  {
    return 0;
  }
  vk_d3d9_count((unsigned int)vk_d3d9_row(o->iface, 2), 1);
  if (o->ref)
  {
    o->ref--;
  }
  // A sub-object the engine lets go goes back to the pool. The two the run keeps (the IDirect3D9 and
  // the device) stay: vid_restart and the video menu call through them again.
  if (o->ref == 0 && o != g_d3d9 && o != g_device)
  {
    // The object's memory goes with it: the engine releases a texture it is done with, and the next
    // Create* may reuse this slot with a different size.
    if (o->bits)
    {
      if (o->watched)
      {
        VirtualFree(o->bits, 0, MEM_RELEASE);
      }
      else
      {
        free(o->bits);
      }
      o->watched = 0;
      o->bits = NULL;
    }
    vk_target_occ_free(o->occ);
    o->occ = 0;
    free(o->shadow);
    o->shadow = NULL;
    if (o->capacity <= g_mirrorBytes)
    {
      g_mirrorBytes -= o->capacity;
    }
    // The Vulkan object goes with it: a released texture's VkImage / VkBuffer and its device memory
    // are freed here, and the read-back list never names a slot the engine no longer holds. The list
    // comes off FIRST and the device second: the fill path takes the list lock and then the layer's,
    // so this order (never the other way, and neither held across the other) is what keeps the two
    // threads clear of a deadlock.
    vk_d3d9_wrote_unlink(o);
    vk_target_unbind(&o->res);
    vk_res_destroy(vk_res_existing(), &o->res);
    o->capacity = 0;
    o->locked = 0;
    o->alive = 0;
    pthread_mutex_lock(&g_poolLock);
    o->freeNext = g_free;
    g_free = o;
    pthread_mutex_unlock(&g_poolLock);
    if (g_poolOut)
    {
      g_poolOut--;
    }
  }
  return o->ref;
}

// ---- the adapter probe: answered from the loader's own device ----

// Calls a probe and then counts a specific row to return one, indicating a Vulkan physical device was found.
static UINT WINAPI vk_d3d9_GetAdapterCount(void* self)
{
  (void)self;
  vk_d3d9_adapter_probe();
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 4), 1);
  return 1; // one Vulkan physical device answers this run (the loader's adapter probe found it)
}

// The mode list the engine walks (GetAdapterModeCount / EnumAdapterModes), for the format it asks
// about. Sorted, like D3D9's - the video menu shows this list. These are the sizes every screen gets;
// vk_d3d9_modes adds what the player's own screen offers (2560x1440, 3840x2160, ultrawide): until
// v2.61 the menu stopped at 1920x1080 here whatever the screen was.
static const struct vk_display_mode g_vkBaseModes[] = {
  { 640, 480, 60, VK_D3DFMT_X8R8G8B8 },   { 800, 600, 60, VK_D3DFMT_X8R8G8B8 },
  { 1024, 768, 60, VK_D3DFMT_X8R8G8B8 },  { 1152, 864, 60, VK_D3DFMT_X8R8G8B8 },
  { 1280, 720, 60, VK_D3DFMT_X8R8G8B8 },  { 1280, 800, 60, VK_D3DFMT_X8R8G8B8 },
  { 1280, 960, 60, VK_D3DFMT_X8R8G8B8 },  { 1280, 1024, 60, VK_D3DFMT_X8R8G8B8 },
  { 1440, 900, 60, VK_D3DFMT_X8R8G8B8 },  { 1600, 900, 60, VK_D3DFMT_X8R8G8B8 },
  { 1680, 1050, 60, VK_D3DFMT_X8R8G8B8 }, { 1920, 1080, 60, VK_D3DFMT_X8R8G8B8 },
};

#define VK_MODES_MAX 64
static struct vk_display_mode g_vkModes[VK_MODES_MAX];
static u32 g_vkModeCount;

// One size into the sorted list, once. A full list keeps what it has.
static void vk_d3d9_add_mode(u32 w, u32 h)
{
  u32 at = 0;

  while (at < g_vkModeCount && (g_vkModes[at].width < w || (g_vkModes[at].width == w && g_vkModes[at].height < h)))
  {
    at++;
  }
  if (g_vkModeCount >= VK_MODES_MAX || (at < g_vkModeCount && g_vkModes[at].width == w && g_vkModes[at].height == h))
  {
    return;
  }
  memmove(&g_vkModes[at + 1], &g_vkModes[at], (g_vkModeCount - at) * sizeof(g_vkModes[0]));
  g_vkModes[at].width = w;
  g_vkModes[at].height = h;
  g_vkModes[at].refresh = 60;
  g_vkModes[at].format = VK_D3DFMT_X8R8G8B8;
  g_vkModeCount++;
}

// The list is read once: the engine asks for the count and then for each entry, and a list that grew
// in between would run past what it counted. The screen's current size goes in first, so it is there
// even when a screen offers more sizes than the list holds.
static u32 vk_d3d9_modes(void)
{
  DEVMODEW m;
  DWORD i;

  if (g_vkModeCount)
  {
    return g_vkModeCount;
  }
  for (i = 0; i < sizeof(g_vkBaseModes) / sizeof(g_vkBaseModes[0]); i++)
  {
    vk_d3d9_add_mode(g_vkBaseModes[i].width, g_vkBaseModes[i].height);
  }
  memset(&m, 0, sizeof(m));
  m.dmSize = sizeof(m);
  if (EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &m) && m.dmPelsWidth >= 640 && m.dmPelsHeight >= 480)
  {
    vk_d3d9_add_mode(m.dmPelsWidth, m.dmPelsHeight);
  }
  for (i = 0; EnumDisplaySettingsW(NULL, i, &m); i++)
  {
    // Upright screens' sizes and the old 4:3 TV ones below 1024 wide are no use to this game.
    if (m.dmPelsWidth >= 1024 && m.dmPelsHeight >= 600 && m.dmPelsWidth > m.dmPelsHeight)
    {
      vk_d3d9_add_mode(m.dmPelsWidth, m.dmPelsHeight);
    }
  }
  printf("vkdev modes %u, largest %ux%u\n", g_vkModeCount, g_vkModes[g_vkModeCount - 1].width,
         g_vkModes[g_vkModeCount - 1].height);
  return g_vkModeCount;
}

// Calls another function to return the count of available adapter modes.
static UINT WINAPI vk_d3d9_GetAdapterModeCount(void* self, u32 adapter, u32 format)
{
  (void)self;
  (void)adapter;
  (void)format;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 6), 1);
  return vk_d3d9_modes();
}

// Retrieves a display mode structure, using the provided mode index to select from a pre-calculated list.
static HRESULT WINAPI vk_d3d9_EnumAdapterModes(void* self, u32 adapter, u32 format, u32 mode,
                                               void* pMode)
{
  struct vk_display_mode* out = (struct vk_display_mode*)pMode;
  u32 n = vk_d3d9_modes();

  (void)self;
  (void)adapter;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 7), 1);
  if (!out || mode >= n)
  {
    return VK_D3DERR_INVALIDCALL;
  }
  // The engine asks about one or two formats; report the list it asked for, at the desktop's refresh.
  *out = g_vkModes[mode];
  if (format)
  {
    out->format = format;
  }
  return VK_OK;
}

// Retrieves and populates a display mode structure with the current display's width, height, and fixed refresh
// rate.
static HRESULT WINAPI vk_d3d9_GetAdapterDisplayMode(void* self, u32 adapter, void* pMode)
{
  struct vk_display_mode* out = (struct vk_display_mode*)pMode;
  int fullscreen = 0;
  u32 w = 0, h = 0, applied = 0;

  (void)self;
  (void)adapter;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 8), 1);
  if (!out)
  {
    return VK_E_INVALIDARG;
  }
  // The display state THIS run asked for (ChangeDisplaySettings / the device's Windowed flag), which
  // is the desktop the loader's window sits on. A run that asked for nothing gets the window it has.
  d3d9_display_state(&fullscreen, &w, &h, &applied);
  if (!w || !h)
  {
    w = 1280;
    h = 720;
  }
  out->width = w;
  out->height = h;
  printf("vkdbg displaymode %ux%u fullscreen %d applied %u\n", w, h, fullscreen, applied); // VKDBG556
  out->refresh = 60;
  out->format = VK_D3DFMT_X8R8G8B8;
  return VK_OK;
}

// Does this format work for that resource type on this device? Answered from the feature words the
// adapter probe read for the Vulkan equivalent of the format the engine named: a surface the engine
// wants to lock needs linear tiling, a texture it samples needs optimal tiling, and a format with no
// equivalent here (or a device that can hold none of them) is refused. Every question is printed,
// with the Vulkan format and the feature words behind the answer, so 5.1b can see which formats the
// game really asks about instead of guessing from a switch.
static HRESULT WINAPI vk_d3d9_CheckDeviceFormat(void* self, u32 adapter, u32 devType, u32 adapterFormat,
                                                u32 usage, u32 resType, u32 checkFormat)
{
  struct vk_d3d9_format* f;
  const char* kind;
  u32 features;
  int holds;

  (void)self;
  (void)adapter;
  (void)devType;
  (void)adapterFormat;
  (void)usage;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 10), 1);

  switch (resType)
  {
  case VK_D3DRTYPE_SURFACE:
    kind = "linear";
    break;
  case VK_D3DRTYPE_TEXTURE:
  case VK_D3DRTYPE_VOLUME_TEXTURE:
  case VK_D3DRTYPE_CUBE_TEXTURE:
  case VK_D3DRTYPE_VOLUME:
    kind = "optimal";
    break;
  default:
    // A vertex/index buffer: the question has no image behind it, and the create call that named the
    // format already answered it.
    printf("vkdev fmt %u res %u asked - a buffer question has no image behind it, answered ok\n",
           checkFormat, resType);
    fflush(stdout);
    return VK_OK;
  }
  f = vk_d3d9_format_of(checkFormat);
  features = 0;
  if (f)
  {
    // A depth format's support is the depth-attachment feature of the Vulkan format this device
    // picked for it - a depth surface is never a linear-tiled image the CPU reads.
    features = f->depth ? f->depthFeatures : (kind[0] == 'l' ? f->linear : f->optimal);
  }
  holds = features != 0;
  printf("vkdev fmt %u res %u %s vulkan %d %s features %x -> %s\n", checkFormat, resType,
         f ? f->name : "no-vulkan-equivalent", f ? (int)f->kept : 0, kind, features,
         holds ? "supported" : "refused");
  fflush(stdout);
  return holds ? VK_OK : VK_D3DERR_INVALIDCALL;
}

// Always answers yes: the CPU copies every format pair the engine asks about.
static HRESULT WINAPI vk_d3d9_CheckDeviceFormatConversion(void* self, u32 adapter, u32 devType,
                                                          u32 srcFormat, u32 dstFormat)
{
  (void)self;
  (void)adapter;
  (void)devType;
  (void)srcFormat;
  (void)dstFormat;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 13), 1);
  return VK_OK; // the CPU copies the formats the engine converts, and it copies all of these
}

// Checks if the provided back buffer format is one of two specific D3D formats, returning success or an error code
// accordingly.
static HRESULT WINAPI vk_d3d9_CheckDeviceType(void* self, u32 adapter, u32 devType, u32 adapterFormat,
                                              u32 backBufferFormat, int windowed)
{
  (void)self;
  (void)adapter;
  (void)devType;
  (void)adapterFormat;
  (void)windowed;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 9), 1);
  return backBufferFormat == VK_D3DFMT_X8R8G8B8 || backBufferFormat == VK_D3DFMT_A8R8G8B8 ? VK_OK
                                                                                         : VK_D3DERR_INVALIDCALL;
}

// The MSAA the video menu offers. The loader's swapchain has none (the box's Vulkan profile resolves
// MSAA itself), so only "no multisampling" answers - r_multisampleBuffer then reads off.
static HRESULT WINAPI vk_d3d9_CheckDeviceMultiSampleType(void* self, u32 adapter, u32 devType,
                                                         u32 format, int windowed, u32 msType,
                                                         void* pQuality)
{
  u32* quality = (u32*)pQuality;
  (void)self;
  (void)adapter;
  (void)devType;
  (void)format;
  (void)windowed;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 11), 1);
  if (quality)
  {
    *quality = 0;
  }
  return msType == 0 ? VK_OK : VK_D3DERR_INVALIDCALL;
}

// The depth/stencil format paired with that render target. Answered from the device's depth-format
// features for the Vulkan equivalent of the format named - which is also the part that was wrong
// before: the ids this file carried were not d3d9types.h's, so the D24S8 the engine named (75) fell
// through the switch to a refusal, and a format the device never heard of is now refused out loud
// rather than quietly.
static HRESULT WINAPI vk_d3d9_CheckDepthStencilMatch(void* self, u32 adapter, u32 devType,
                                                     u32 adapterFormat, u32 renderTargetFormat,
                                                     u32 depthStencilFormat)
{
  struct vk_d3d9_format* f;
  int holds;

  (void)self;
  (void)adapter;
  (void)devType;
  (void)adapterFormat;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 12), 1);

  f = vk_d3d9_format_of(depthStencilFormat);
  holds = f != NULL && f->depthFeatures != 0;
  printf("vkdev depth rt %u ds %u %s vulkan %d features %x -> %s\n", renderTargetFormat,
         depthStencilFormat, f ? f->name : "no-vulkan-equivalent", f ? (int)f->kept : 0,
         f ? f->depthFeatures : 0, holds ? "matched" : "refused");
  fflush(stdout);
  return holds ? VK_OK : VK_D3DERR_INVALIDCALL;
}

// D3DCAPS9 as the reference exe lays it out: one dword per field, DeviceType at +0x00 through
// StretchRectFilterCaps at +0xF4 - the order deps/dxsdk/Include/d3d9caps.h gives, which is also the
// order the engine's own code reads it in (its caps probe 0x005067d0 passes GetDeviceCaps a
// 0x134-byte stack frame as the struct and then reads Caps2 at +0x0C, the texture limits at +0x58 /
// +0x5C / +0x60, MaxAnisotropy at +0x6C, the two shader version tokens at +0xC4 / +0xCC and
// NumSimultaneousRTs at +0xEC). vk_caps_fill writes the fields a renderer reads, by those offsets;
// past +0xF4 the struct keeps the engine's own bytes.
//
// The two version fields carry the SDK's version TOKENS, not a major in the high half:
// D3DVS_VERSION(major, minor) = 0xFFFE0000 | major<<8 | minor and D3DPS_VERSION(...) =
// 0xFFFF0000 | major<<8 | minor (d3d9types.h). The engine prints "%i.%i" out of the two LOW bytes of
// the token and range-checks the whole word, so the 0x00030000 this file wrote there read back as
// "Pixel shader version is 0.0" and the SM3.0 rows of the engine's requirement table ended the run
// before it created a device (measured, the box run of 2026-11-14).

// What the engine demands of this struct, in its own words. 0x0053a340 walks two tables built into
// the reference exe - 33 rows of (field, bits that must all be set) and 10 rows of (field, minimum,
// maximum) - and for a row of severity 0 it prints "Video card or driver <sentence>" through
// Sys_Error, which ends the run; the other rows are only printed. These are those rows, read out of
// the reference exe. Filling the struct and then checking it against the same rows means a caps
// answer that would stop the engine says so in this run's console (`vkdev caps fatal ...`) instead
// of reaching the engine's fatal error - and it is the bad case of this answer: delete a bit below
// and the run prints the row instead of dying quietly 20 instructions later.
struct vk_caps_bits
{
  u32 off;        // the field, as the engine lays it out
  u32 need;       // the bits its walk wants to see in it
  u32 alsoWith;   // the row only speaks when the field has one of these bits too
  u32 fatal;      // 1 = severity 0: Sys_Error, the run ends
  const char* sentence; // the engine's own words for the row
};

static const struct vk_caps_bits g_vkCapsBits[] = {
  //   field  need        alsoWith  fatal the sentence the engine prints for the row
  // Two rows of field 0x3C speak about a bit being PRESENT rather than missing (bit 1 for the
  // non-power-of-2 row, bit 5 for the non-square row): that is what the reference exe's table says,
  // and a run that dies on one of their sentences with the bit SET is the measurement that keeps them
  // written this way. vk_caps_check walks the answer with the same shape of test.
  { 0x0C, 0x20000000u, 0u, 1, "doesn't support dynamic textures" },
  { 0x0C, 0x00020000u, 0u, 0, "doesn't support fullscreen gamma" },
  { 0x10, 0x00000020u, 0u, 1, "doesn't support alpha blending" },
  { 0x10, 0x00000100u, 0u, 0, "doesn't accelerate dynamic textures" },
  { 0x14, 0x80000000u, 0u, 0, "doesn't support immediate frame buffer swapping" },
  { 0x14, 0x00000001u, 0u, 0, "doesn't support vertical sync" },
  { 0x1C, 0x00008000u, 0u, 1, "is not at least DirectX 7 compliant" },
  { 0x1C, 0x00010400u, 0u, 0, "doesn't accelerate transform and lighting" },
  { 0x1C, 0x00080000u, 0u, 0, "doesn't accelerate rasterization" },
  { 0x20, 0x00000002u, 0u, 1, "can't disable depth buffer writes" },
  { 0x20, 0x00000080u, 0u, 1, "can't disable individual color channel writes" },
  { 0x20, 0x00000800u, 0u, 1, "doesn't support frame buffer blending ops beside add" },
  { 0x20, 0x00020000u, 0u, 1, "doesn't support separate alpha blend, glow will be disabled" },
  { 0x20, 0x00000070u, 0u, 1, "doesn't support all face culling modes" },
  { 0x24, 0x02000000u, 0u, 0, "doesn't support high-quality polygon offset" },
  { 0x28, 0x0000008Du, 0u, 1, "doesn't support the required depth comparison modes" },
  { 0x2C, 0x000003FFu, 0u, 1, "doesn't support the required source blend modes" },
  { 0x30, 0x000003FFu, 0u, 1, "doesn't support the required destination blend modes" },
  { 0x34, 0x000000D2u, 0u, 1, "doesn't support the required alpha comparison modes" },
  { 0x3C, 0x00000004u, 0u, 1, "doesn't support alpha in textures" },
  { 0x3C, 0x00000800u, 0u, 1, "doesn't support cubemap textures" },
  { 0x3C, 0x00004000u, 0u, 1, "doesn't support mipmapped textures" },
  { 0x3C, 0x00000100u, 0x00000002u, 1, "doesn't support restricted use of non-power-of-2 textures" },
  { 0x3C, 0x00000001u, 0u, 0, "doesn't support perspective correct texturing" },
  { 0x3C, 0x00000000u, 0x00000020u, 1, "doesn't support non-square textures" },
  { 0x40, 0x03030300u, 0u, 1, "doesn't support the required texture filtering modes" },
  { 0x44, 0x03000300u, 0u, 1, "doesn't support the required cubemap filtering modes" },
  { 0x4C, 0x00000004u, 0u, 1, "doesn't support texture clamping" },
  { 0x4C, 0x00000001u, 0u, 1, "doesn't support texture wrapping" },
  { 0x88, 0x000001FFu, 0u, 0, "doesn't support the required stencil operations" },
  { 0xD4, 0x00000001u, 0u, 1, "doesn't support vertex stream offsets" },
  { 0xF4, 0x00000200u, 0u, 0, "doesn't support linear filtering when shrinking the frame buffer" },
  { 0xEC, 0x00000001u, 0u, 1, "doesn't support UBYTE4N vertex data" },
};

// The ten range rows of the same walk: a field below the low bound (or above the high one) prints
// the sentence; every row of this second table is severity 0. The two version rows are the SDK's
// version tokens compared as whole words: 0xFFFE0300 / 0xFFFF0300 is 3.0 of each.
struct vk_caps_range
{
  u32 off;
  u32 low, high; // the value must sit in this range
  const char* sentence;
};

static const struct vk_caps_range g_vkCapsRanges[] = {
  { 0x58, 0x00000800u, 0xFFFFFFFFu, "doesn't support large enough 2D textures" },
  { 0x5C, 0x00000800u, 0xFFFFFFFFu, "doesn't support large enough 2D textures" },
  { 0x60, 0x00000100u, 0xFFFFFFFFu, "doesn't support large enough 3D textures" },
  { 0x94, 0x00000008u, 0xFFFFFFFFu, "doesn't support enough texture coordinates" },
  { 0x98, 0x00000008u, 0xFFFFFFFFu, "doesn't support enough textures" },
  { 0xBC, 0x00000001u, 0xFFFFFFFFu, "is not a DirectX 9 driver" },
  { 0xC4, 0xFFFE0200u, 0xFFFEFFFFu, "doesn't support vertex shader 2.0 or better" },
  { 0xCC, 0xFFFF0200u, 0xFFFFFFFFu, "doesn't support pixel shader 2.0 or better" },
  { 0xC4, 0xFFFE0300u, 0xFFFEFFFFu, "doesn't support vertex shader 3.0 or better" },
  { 0xCC, 0xFFFF0300u, 0xFFFFFFFFu, "doesn't support pixel shader 3.0 or better" },
};

// One word of the caps struct.
static void vk_caps_word(void* caps, u32 off, u32 value)
{
  *(u32*)((char*)caps + off) = value;
}

// Reads a 32-bit unsigned integer value from a specified offset within a provided capability structure.
static u32 vk_caps_read(const void* caps, u32 off)
{
  return *(const u32*)((const char*)caps + off);
}

// The caps answer, field by field. The comment next to a value is the row of the engine's own
// requirement table it is there for; a value no row reads is what the renderer needs to see. Every
// size is the loader's Vulkan device's own number (g_adapter), never a wish: a limit the probe could
// not ask about stays 0 and the check below names the row it then fails.
static void vk_caps_fill(void* caps, const struct vk_d3d9_adapter* adapter)
{
  u32 dim = 0, dim3d = 0, aniso = 0, rts = 1;

  if (adapter && adapter->ok)
  {
    dim = adapter->maxDim2D;
    dim3d = adapter->maxDim3D; // 0 = this device gave no 3D extent: the 0x60 row says so out loud
    aniso = adapter->maxAniso;
    rts = adapter->maxColorTargets ? adapter->maxColorTargets : 1;
  }
  vk_caps_word(caps, 0x00, 1);              // DeviceType: D3DDEVTYPE_HAL
  vk_caps_word(caps, 0x04, 0);              // AdapterOrdinal: the one adapter this run answers
  vk_caps_word(caps, 0x08, 0x0007FFFFu);    // Caps: the DX7-era draw caps, all of them
  // Caps2: 0x20000000 is the engine's own bit for "dynamic textures" (a fatal row); 0x00020000 is
  // its fullscreen-gamma row (printed only), 0x00080000 / 0x00200000 a device that can render
  // windowed and speaks D3D9.
  vk_caps_word(caps, 0x0C, 0x202A0000u);
  // Caps3: one bit per presentation type - windowed and fullscreen are what the loader's swapchain
  // can do, so this grants no feature the device lacks. The engine's fatal row on this field is bit
  // 0x20 (its words: "doesn't support alpha blending"), 0x100 is its printed row, and 0x1000 a
  // fullscreen discardable back buffer, which is what the loader makes.
  vk_caps_word(caps, 0x10, 0x00001120u);
  vk_caps_word(caps, 0x14, 0x8000000Fu);    // PresentationIntervals: default .. 4x + immediate
  vk_caps_word(caps, 0x18, 0x00000001u);    // CursorCaps: a hardware cursor exists
  // DevCaps: the DX7-compliant row (0x8000) is fatal; the transform-and-lighting row (0x10000,
  // 0x400), the texture-memory rows (0x100 system, 0x200 device, 0x1000 non-local), the rasterizer
  // row (0x80000) and the D3D9 marker (0x2000) are the ones the engine prints about - claimed because
  // the loader's Vulkan device really does rasterize and really does hold images in device memory.
  // Hardware transform and lighting (0x10000) is printed about only; 5.1b revises it if it changes
  // what the renderer asks the device to do.
  vk_caps_word(caps, 0x1C, 0x000BB400u);
  // PrimitiveMiscCaps: z-write off, the three cull modes, per-channel color writes, the blend-op
  // rows and separate alpha blend - every row of this field is fatal.
  vk_caps_word(caps, 0x20, 0x000208F2u);
  vk_caps_word(caps, 0x24, 0x02000000u);    // RasterCaps: wire + high-quality polygon offset
  vk_caps_word(caps, 0x28, 0x000000FFu);    // ZCmpCaps: every comparison the renderer sets
  vk_caps_word(caps, 0x2C, 0x00000FFFu);    // SrcBlendCaps
  vk_caps_word(caps, 0x30, 0x00000FFFu);    // DestBlendCaps
  vk_caps_word(caps, 0x34, 0x000000FFu);    // AlphaCmpCaps
  vk_caps_word(caps, 0x38, 0x00000003u);    // ShadeCaps: flat + Gouraud
  // TextureCaps, in the game's bit names: alpha in textures (0x4), cubemaps (0x800), mipmaps
  // (0x4000), non-power-of-2 (0x100), perspective-correct (0x1, printed only) and the game's
  // restricted-npot bit (0x400, the row that only speaks when bit 1 is set). Bit 5 STAYS CLEAR: the
  // game has a fatal row that fires when it is set ("Video card or driver doesn't support
  // non-square textures" - measured with bit 5 set, box run of 2026-11-14). In this game's table that
  // bit means the opposite of what the DX9 header's name suggests, and the row is kept as the exe's
  // table has it.
  vk_caps_word(caps, 0x3C, 0x00004D05u);
  vk_caps_word(caps, 0x40, 0x03030300u);    // TextureFilterCaps: the filtering modes the renderer sets
  vk_caps_word(caps, 0x44, 0x03000300u);    // CubeTextureFilterCaps: same, minus anisotropy
  vk_caps_word(caps, 0x48, 0x00000000u);    // VolumeTextureFilterCaps: no 3D sampling yet
  vk_caps_word(caps, 0x4C, 0x0000003Fu);    // TextureAddressCaps: wrap, clamp, border
  vk_caps_word(caps, 0x50, 0x0000003Fu);    // VolumeTextureAddressCaps
  vk_caps_word(caps, 0x54, 0x00000003u);    // LineCaps
  vk_caps_word(caps, 0x58, dim);            // MaxTextureWidth (engine's floor 2048, fatal)
  vk_caps_word(caps, 0x5C, dim);            // MaxTextureHeight (same row, fatal)
  vk_caps_word(caps, 0x60, dim3d);          // MaxVolumeExtent (256, fatal: the device's 3D extent)
  vk_caps_word(caps, 0x64, dim);            // MaxTextureRepeat
  vk_caps_word(caps, 0x68, 16);             // MaxTextureAspectRatio
  vk_caps_word(caps, 0x6C, aniso);          // MaxAnisotropy (the device's sampler limit)
  vk_caps_word(caps, 0x70, 0x7F800000u);    // MaxVertexW: FLT_MAX
  vk_caps_word(caps, 0x88, 0x000001FFu);    // StencilCaps: the engine's full row (printed only)
  vk_caps_word(caps, 0x8C, 0x0000000Fu);    // FVFCaps
  vk_caps_word(caps, 0x90, 0x000FFFFFu);    // TextureOpCaps
  vk_caps_word(caps, 0x94, 8);              // MaxTextureBlendStages (engine's floor 8, fatal)
  vk_caps_word(caps, 0x98, 8);              // MaxSimultaneousTextures (8, fatal)
  vk_caps_word(caps, 0x9C, 0x00000003u);    // VertexProcessingCaps
  vk_caps_word(caps, 0xA0, 10);             // MaxActiveLights
  vk_caps_word(caps, 0xA4, 8);              // MaxUserClipPlanes
  vk_caps_word(caps, 0xA8, 4);              // MaxVertexBlendMatrices
  vk_caps_word(caps, 0xB4, 1000000);        // MaxPrimitiveCount
  vk_caps_word(caps, 0xB8, 0x00FFFFFFu);    // MaxVertexIndex
  vk_caps_word(caps, 0xBC, 16);             // MaxStreams (the "is not a DirectX 9 driver" row wants 1)
  vk_caps_word(caps, 0xC0, 255);            // MaxStreamStride
  // The two version tokens as d3d9types.h builds them: the engine prints the two low bytes as
  // "%i.%i" and its table demands at least 3.0 in each (fatal rows).
  vk_caps_word(caps, 0xC4, 0xFFFE0300u);    // D3DVS_VERSION(3, 0)
  vk_caps_word(caps, 0xC8, 256);            // MaxVertexShaderConst
  vk_caps_word(caps, 0xCC, 0xFFFF0300u);    // D3DPS_VERSION(3, 0)
  vk_caps_word(caps, 0xD0, 0x42C80000u);    // PixelShader1xMaxValue: 100.0f
  vk_caps_word(caps, 0xD4, 0x00000001u);    // DevCaps2: vertex stream offsets (the fatal row's bit)
  vk_caps_word(caps, 0xEC, 0xFFFFFFFFu);    // DeclTypes: every declaration (UBYTE4N, bit 0, is fatal)
  vk_caps_word(caps, 0xF0, rts);            // NumSimultaneousRTs (the device's colour attachments)
  vk_caps_word(caps, 0xF4, 0x00000200u);    // StretchRectFilterCaps: linear (the printed row)
}

// Walk the answer the same two tables walk, and name every row it fails. The engine treats a
// severity-0 row as Sys_Error; saying it here, in the run's own console, is what turns "the client
// died at iw4x.dll+0x44cf0" into the row and the bit that caused it - and it is the bad case of the
// answer above: drop a bit from vk_caps_fill and this line appears instead of a silent stop.
static u32 vk_caps_check(const void* caps, const char* who)
{
  size_t i;
  u32 fatal = 0;

  for (i = 0; i < sizeof(g_vkCapsBits) / sizeof(g_vkCapsBits[0]); i++)
  {
    const struct vk_caps_bits* row = &g_vkCapsBits[i];
    u32 value = vk_caps_read(caps, row->off);

    if (((row->need & ~value) != 0 || row->need == 0) &&
        (row->alsoWith == 0 || (value & row->alsoWith) != 0))
    {
      printf("vkdev caps %s %s caps+0x%02X is 0x%08X, the row wants 0x%08X set and refuses 0x%08X - \"%s\"\n",
             who, row->fatal ? "FATAL" : "note", row->off, value, row->need, row->alsoWith,
             row->sentence);
      if (row->fatal)
      {
        fatal++;
      }
    }
  }
  for (i = 0; i < sizeof(g_vkCapsRanges) / sizeof(g_vkCapsRanges[0]); i++)
  {
    const struct vk_caps_range* row = &g_vkCapsRanges[i];
    u32 value = vk_caps_read(caps, row->off);

    if (value < row->low || value > row->high)
    {
      printf("vkdev caps FATAL %s caps+0x%02X is %u, want 0x%08X..0x%08X - \"%s\"\n", who, row->off,
             value, row->low, row->high, row->sentence);
      fatal++;
    }
  }
  if (fatal)
  {
    printf("vkdev caps FATAL %s fails %u row(s) the engine stops on\n", who, fatal);
  }
  fflush(stdout);
  return fatal;
}

// Retrieves and prints device capability information using D3D9, which is needed to report hardware capabilities to
// the engine.
static HRESULT WINAPI vk_d3d9_GetDeviceCaps(void* self, u32 adapter, u32 devType, void* caps)
{
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 14), 1);
  (void)self;
  (void)devType;
  vk_d3d9_adapter_probe();
  if (!caps)
  {
    printf("vkdev caps %s refused: the engine passed no D3DCAPS9 buffer\n",
           adapter < 1 ? "adapter 0" : "adapter other");
    fflush(stdout);
    return VK_E_INVALIDARG;
  }
  vk_caps_fill(caps, &g_adapter);
  vk_caps_check(caps, "adapter 0");
  // The run's own reading of this call: which buffer was written, what the two version tokens say
  // now, and whether the engine's requirement walk finds a row this answer stops on. The engine
  // prints "Pixel shader version is %i.%i" from the same buffer, so this line and that sentence are
  // two readings of one write - which is how a caps answer that did not land stops being a guess.
  printf("vkdev caps call adapter %u type %u buffer 0x%08X vs 0x%08X ps 0x%08X caps2 0x%08X dim %u dim3d %u aniso %u\n",
         adapter, devType, (unsigned)(uintptr_t)caps, vk_caps_read(caps, 0xC4),
         vk_caps_read(caps, 0xCC), vk_caps_read(caps, 0x0C), vk_caps_read(caps, 0x58),
         vk_caps_read(caps, 0x60), vk_caps_read(caps, 0x6C));
  fflush(stdout);
  return VK_OK;
}

// Returns the handle of the primary monitor for the current adapter, which is needed because the game expects this
// specific handle value.
static HRESULT WINAPI vk_d3d9_GetAdapterMonitor(void* self, u32 adapter)
{
  (void)self;
  (void)adapter;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 15), 1);
#ifdef _WIN32
  /* IW4x-32 step 2: the game asks the real user32 which monitor ITS window sits on and keeps the
   * adapter whose handle equals it, so the answer must be a handle Windows itself named - the
   * primary monitor, the same answer step 1 measured past this row on the box (2026-12-11). The
   * synthetic shape below only matched the loader's own src/window.c, which a DLL has no part of.
   * A handle is 32-bit significant on Win64 (and on Wine), and the engine only ever compares it,
   * so the HRESULT-wide slot of this generated row still carries it whole. */
  {
    POINT origin;

    origin.x = 0;
    origin.y = 0;
    return (HRESULT)(uintptr_t)MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
  }
#else
  // The handle shape src/window.c gives its monitors, so the engine's "which adapter is the primary
  // one" loop matches the monitor it is drawing on. (HMONITOR is the file's return type; a handle is
  // one dword, which is what the HRESULT-sized slot answers.)
  return (HRESULT)(uintptr_t)(VK_MONITOR_BASE + adapter);
#endif
}

// The card the Options -> Video screen names. The loader's own Vulkan device name is the honest one;
// when the adapter probe could not ask Vulkan, the line says whose answer it is instead of naming a
// card nobody looked at.
static HRESULT WINAPI vk_d3d9_GetAdapterIdentifier(void* self, u32 adapter, u32 flags, void* out)
{
#ifdef _WIN32
  /* IW4x-32 step 2: the SDK's D3DADAPTER_IDENTIFIER9 - Driver[512], Description[512], DeviceName[32],
   * a LARGE_INTEGER DriverVersion padded before it on this ABI, then the four id words. The local
   * 544-byte shape this answer used below spelled the 32-bit line's struct; filling it here wrote
   * ~360 bytes over a struct that is 1080 and never reached the id words the engine prints. */
  D3DADAPTER_IDENTIFIER9* id = (D3DADAPTER_IDENTIFIER9*)out;

  (void)self;
  (void)adapter;
  (void)flags;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 5), 1);
  if (!id)
  {
    return VK_E_INVALIDARG;
  }
  memset(id, 0, sizeof(*id));
  strncpy(id->Driver, "iw4x32-vk", sizeof(id->Driver) - 1);
  strncpy(id->Description, g_adapter.ok ? g_adapter.name : "IW4x-32 native Vulkan backend",
          sizeof(id->Description) - 1);
  strncpy(id->DeviceName, "\\\\.\\DISPLAY1", sizeof(id->DeviceName) - 1);
  id->DriverVersion.u.HighPart = 0;
  id->DriverVersion.u.LowPart = g_adapter.ok ? 1u : 0u; // the api string answers the version question
  id->VendorId = g_adapter.vendorId;
  id->DeviceId = g_adapter.deviceId;
  return VK_OK;
#else
  struct
  {
    char deviceName[32];
    char driverVersion[256];
    char description[128];
    char deviceName2[128];
    u32 vendorId, deviceId, subSysId, revision;
  } ident;

  (void)self;
  (void)adapter;
  (void)flags;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 5), 1);
  if (!out)
  {
    return VK_E_INVALIDARG;
  }
  memset(&ident, 0, sizeof(ident));
  snprintf(ident.deviceName, sizeof(ident.deviceName), "%.31s",
           g_adapter.ok ? g_adapter.name : "IW4x-32 native Vulkan");
  snprintf(ident.description, sizeof(ident.description), "%.127s",
           g_adapter.ok ? g_adapter.name : "IW4x-32 native Vulkan backend");
  snprintf(ident.driverVersion, sizeof(ident.driverVersion), "%.255s",
           g_adapter.ok ? g_adapter.api : "no Vulkan loader");
  memcpy(out, &ident, sizeof(ident)); // D3DADAPTER_IDENTIFIER9: the same four strings + four ids
  return VK_OK;
#endif
}

// ---- the device ----

// 5.1d's target, opened at the extent the engine presents at. Declared here because CreateDevice and
// Reset both call it and the answer is written with Reset.
static unsigned int g_targetRefusals;
static void vk_d3d9_target_open(u32 width, u32 height, const char* from);

// Hand out our own device object. This is the call that decides the whole task: the pointer that
// lands in the engine's 0x066DEF88 is the one every later frame call runs on.
#if defined(_WIN32)
// IW4x-32 (2026-12-12, box run t1797017115): the census prints at Present, so a run whose engine builds
// frames and never presents (the x64 menu run: 3 min in the team menu, 7700 buffer locks, one pipeline,
// no Present) printed no census at all and could not say which methods it DID call. Until the first
// present this thread prints the census every 20 s; it stops the moment a present arrives (and after
// 10 minutes either way). Diagnostic only: it reads the counters and calls the same reports Present does.
// IW4x-32 (2026-12-13): two seconds, not twenty, and the beat is written past every buffer. Every
// x64 run that has died has died inside this window (t1797096679: the console stops 6 s after the
// client's own stamp, the process is gone before the harness's first poll, and the twenty seconds a
// witness used to wake in were already past it), so the watch says one short line every 2 s with the
// frame's own counters in it - draws recorded, the pass open or closed, the refusals by kind. When
// the line stops, that is where the client stopped; the last frame counter it carried says what of
// the frame it had. The full census still comes once every 20 s it has to give.
static DWORD WINAPI vk_d3d9_census_watch(LPVOID unused)
{
  unsigned int i;

  (void)unused;
  for (i = 0; i < 300u && g_presents == 0; i++)
  {
    Sleep(2000);
    if (g_presents != 0)
    {
      break; // the frame is going to the screen: Present prints the census itself from here on
    }
    {
      struct vk_target_counts t;

      vk_target_counts(&t);
      vk_port_now("vkdev beat %us draws %u/%u pass %s begins %u ends %u clears %u refused %u"
                  " (noTarget %u noPipeline %u noBuffers %u noSlots %u) locks %u objects %u unimpl %u",
                  (i + 1u) * 2u, t.drawsDrawn, t.draws, t.begins > t.ends ? "OPEN" : "closed", t.begins, t.ends,
                  t.clears, t.drawsRefused, t.noTarget, t.noPipeline, t.noBuffers, t.noSlots, g_locks, g_poolOut,
                  g_unimplemented);
      if ((i + 1u) % 10u == 0u)
      {
        printf("vkdev census (no present yet, %u s after CreateDevice)\n", (i + 1u) * 2u);
        vk_d3d9_census();
      }
    }
  }
  return 0;
}

// Starts a background thread to run a monitoring routine only once.
static void vk_d3d9_census_watch_start(void)
{
  static volatile long started;

  if (InterlockedExchange(&started, 1) == 0)
  {
    HANDLE h = CreateThread(NULL, 0, vk_d3d9_census_watch, NULL, 0, NULL);
    if (h)
    {
      CloseHandle(h);
    }
  }
}
#else
static void vk_d3d9_census_watch_start(void)
{
}
#endif

// Answers D3D9 CreateDevice: keeps the back buffer size, vsync and window, and hands out the one device object.
static HRESULT WINAPI vk_d3d9_CreateDevice(void* self, u32 adapter, u32 devType, void* focusWindow,
                                           u32 behaviour, void* pPresentParams, void* ppOutDevice)
{
  const u32* presentParams = (const u32*)pPresentParams;
  void** outDevice = (void**)ppOutDevice;

  (void)self;
  (void)adapter;
  (void)devType;
  (void)focusWindow;
  (void)behaviour;
  vk_d3d9_count((unsigned int)vk_d3d9_row(0, 16), 1);
  // Second pair of eyes on the adapter probe this whole step leans on: the probe says the loader
  // answered because it made an instance and read a device, and a probe that dlopened something that
  // is not a real Vulkan loader can still do that. The one thing the list must offer a windowed
  // renderer is a surface extension, so the extension count is checked again here, at the call that
  // decides the task. A probe that cannot list a single extension is broken, and the run says so
  // instead of trusting a perfect-looking adapter line.
  if (g_adapter.ok && g_adapter.extensionCount == 0)
  {
    printf("vkdev device FATAL the adapter probe read \"%s\" but listed 0 instance extension(s) - "
           "that Vulkan answer is not trustworthy\n",
           g_adapter.name);
    fflush(stdout);
  }
  if (!outDevice)
  {
    return VK_E_INVALIDARG;
  }
  if (presentParams)
  {
    // D3DPRESENT_PARAMETERS: { BackBufferWidth, BackBufferHeight } first, at the front of the struct.
    g_deviceWidth = presentParams[0];
    g_deviceHeight = presentParams[1];
    vk_d3d9_interval(presentParams);
  }
  // The window of the device, kept for the run's own Vulkan half (src/vkrun.c): hDeviceWindow is the
  // one the client shows, and hFocusWindow is the answer when the engine left it 0 - the same pair
  // of preferences the DXVK proxy applies to its device. The word the engine's handle sits in is
  // pointer-sized now (vk_d3d9_pp_window: word 7 there, +32 here).
  if (presentParams && vk_d3d9_pp_window(presentParams))
    g_deviceWindow = vk_d3d9_pp_window(presentParams);
  else if (focusWindow)
    g_deviceWindow = focusWindow;
  if (!g_device)
  {
    g_device = g_pool + 1;
    g_device->alive = 1;
    g_device->iface = 3; // IDirect3DDevice9
    g_device->vtable = vk_d3d9_vtable_3;
    g_device->ref = 1;
  }
  // 5.1c: D3D9's default draw state (EnableAutoDepthStencil decides whether D3DRS_ZENABLE starts on)
  vk_draw_device_created(presentParams ? vk_d3d9_pp_auto_depth(presentParams) != 0 : 0);
  // 5.1d: the target the state and the draws land in - the render pass, the framebuffer and the
  // command buffer at the extent the engine asked for. A refusal is a line in the run, not a silence:
  // every later draw then counts as "no target".
  vk_d3d9_target_open(g_deviceWidth, g_deviceHeight, "CreateDevice");
  *outDevice = g_device;
  vk_d3d9_census_watch_start();
  printf("vkdev device adapter %u type %u window 0x%X size %ux%u ours 1\n", adapter, devType,
         (unsigned)(uintptr_t)focusWindow, g_deviceWidth, g_deviceHeight);
  fflush(stdout);
  return VK_OK;
}

// Returns the pointer to the device window handle.
void* vk_d3d9_device_window(void)
{
  return g_deviceWindow;
}

// Checks the cooperative level of the D3D9 device, returning success because the device is always owned.
static HRESULT WINAPI vk_d3d9_TestCooperativeLevel(void* self)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);

  vk_d3d9_count((unsigned int)vk_d3d9_row(o ? o->iface : 3, 3), 1);
  return VK_OK; // D3D_OK: the device is ours, it is never lost to a mode change
}

// Returns a fixed value representing the engine's streaming budget for available texture memory.
static UINT WINAPI vk_d3d9_GetAvailableTextureMem(void* self)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);

  (void)o;
  vk_d3d9_count((unsigned int)vk_d3d9_row(3, 4), 1);
  return 512u * 1024u * 1024u; // the streaming budget the engine reads here
}

// Populates an output structure with default values for D3D9 device creation parameters.
static HRESULT WINAPI vk_d3d9_GetCreationParameters(void* self, void* out)
{
  u32* p = (u32*)out;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(3, 9), 1);
  if (!p)
  {
    return VK_E_INVALIDARG;
  }
  // D3DDEVICE_CREATION_PARAMETERS: { Adapter, DeviceType, hFocusWindow, BehaviorFlags }. The first two
  // are what CreateDevice was handed; the window is the one the loader made for the game. hFocusWindow
  // is pointer-sized on this line, so the four words the 32-bit line wrote are five here: the handle
  // takes two, and BehaviorFlags moves to the word after them.
  memset(p, 0, sizeof(void*) == 8 ? 20 : 16);
  p[0] = 0;
  p[1] = 1; // D3DDEVTYPE_HAL
  *(void**)((char*)p + 8) = g_deviceWindow; // hFocusWindow sits at +8 on both lines
  *(u32*)((char*)p + (sizeof(void*) == 8 ? 16 : 12)) = 0; // BehaviorFlags, past the handle here
  return VK_OK;
}

// Resets the D3D9 rendering context by setting device dimensions and reopening the rendering target.
static HRESULT WINAPI vk_d3d9_Reset(void* self, void* pPresentParams)
{
  const u32* presentParams = (const u32*)pPresentParams;

  (void)self;
  vk_d3d9_count((unsigned int)vk_d3d9_row(3, 16), 1);
  if (presentParams)
  {
    g_deviceWidth = presentParams[0];
    g_deviceHeight = presentParams[1];
    vk_d3d9_interval(presentParams);
  }
  // vid_restart and the video menu's Apply: the target moves with the extent (an extent that did not
  // change keeps its images, one that did rebuilds them - see vk_target_open).
  vk_draw_device_created(presentParams ? vk_d3d9_pp_auto_depth(presentParams) != 0 : 0);
  vk_d3d9_target_open(g_deviceWidth, g_deviceHeight, "Reset"); // IW4x-32: the MVFG pair moves with it
  return VK_OK;
}

// Open the 5.1d target for an extent, once per extent, and say what came of it. The line is the fact
// the frame gates read: a target that was never made can only answer black, and it says so here.
static void vk_d3d9_target_open(u32 width, u32 height, const char* from)
{
  char why[180] = "";

  if (vk_target_open(width, height, why, sizeof(why)))
  {
    // IW4x-32: the MVFG scene pair opens with the target it reads - one place, both CreateDevice
    // and Reset. r_framegen off costs nothing here beyond the extent question; when the generator
    // was asked for and the pair cannot be built, the refusal is a line for the run and for the
    // frame status clause, and the player keeps every rendered frame exactly as it was shown.
    char fgWhy[200] = "";

    if (!vk_framegen_scene_open(width, height, fgWhy, sizeof(fgWhy)) && fgWhy[0])
    {
      printf("vkdev framegen refused at %s: %s\n", from, fgWhy);
      fflush(stdout);
    }
    return; // the layer printed its own `vkdev target ready` line the first time
  }
  if (g_targetRefusals < 4u)
  {
    g_targetRefusals++;
    printf("vkdev target refused at %s %ux%u: %s\n", from, width, height,
           why[0] ? why : vk_target_why());
    fflush(stdout);
  }
}

// What an answered present means for the run: the loader's own Vulkan half is timed on it, the
// census is printed while the front end is up, and the count is printed in the census summary.
static void vk_d3d9_note_present(void)
{
  char why[128] = "";

  g_presents++;
  if (g_presents <= 3)
  {
    printf("vkdev present %u: submit\n", g_presents);
    fflush(stdout);
  }
  // 5.1d: the frame this object recorded is submitted HERE, whether or not the engine closed its pass
  // (vk_target_submit ends an open one itself). A frame that was never submitted has no pixels on any
  // image to read back, and the frame gate would be measuring an idle target.
  // IW4x-32: before that submit, the frame generator books the frame (pair latches, the engine
  // clock - no GPU work); its generated frame goes up later, between the submit's wait and the
  // rendered frame's show, where the show path asks it.
  (void)vk_framegen_pre_submit();
  if (!vk_target_submit(why, sizeof(why)) && g_frameRefusals < 12u)
  {
    vk_d3d9_frame_say("Present", why);
  }
  if (g_presents <= 3)
  {
    printf("vkdev present %u: submitted, showing\n", g_presents);
    fflush(stdout);
  }
  vkrun_on_present(g_presents);
  if (g_presents <= 3)
  {
    printf("vkdev present %u: shown\n", g_presents);
    fflush(stdout);
  }
  if (g_presents == 1 || g_presents % 1800 == 0) // IW4x-32: was every 60th - ~90 lines a second at 60 fps
  {
    // the run's console is read from its end (the harness keeps the last 400 KB): the census says, every time,
    // which renderer is answering, so a long run still names it near its end
    printf("vkrender: Direct3DCreate9 answered with our IDirect3D9 - Vulkan renderer, present %u\n", g_presents);
    vk_d3d9_census(); // the front end is up: the census names what it has called so far
  }
}

// IW4x-32: the answer, re-said on the frame status tick. Measured t1797403039: a run that asks
// `+set r_backend vulkan` is judged by the console's LAST 400 KB, and the only lines naming our
// IDirect3D9 sat in its first 65 KB (the re-say above never fired either - in-game frames ride the
// platform present of vkwin_frame.c, so g_presents stopped at 3). The tick prints near the end of
// every run; every 30 seconds it asks this for one line, and the gate can read who is answering.
void vk_d3d9_answer_again(void)
{
  printf("vkrender: Direct3DCreate9 answered with our IDirect3D9 - Vulkan renderer, still answering\n");
  fflush(stdout);
}

// The engine's present. The call is the fact the loader's own Vulkan half waits for: the same hook
// the D3D9/DXVK path uses (src/vkrun.c), fed by our count, so a run that answers the engine with our
// objects still brings the loader's Vulkan device, surface and swapchain up on the client's window
// while it sits in its menu. And since 5.1d it is also the frame: vk_target_submit puts the recorded
// commands in front of the device (see vk_d3d9_note_present).
static HRESULT WINAPI vk_d3d9_Present(void* self, void* pRect, void* pDestRect, void* hOverride,
                                      void* flags)
{
  (void)self;
  (void)pRect;
  (void)pDestRect;
  (void)hOverride;
  (void)flags;
  vk_d3d9_count((unsigned int)vk_d3d9_row(3, 17), 1);
  vk_d3d9_note_present();
  return VK_OK;
}

// The other way the engine presents: the swap chain it reads off the device with GetSwapChain.
// Measured (box run n17946698272186249), the front end presents HERE - the census of that run counts
// IDirect3DSwapChain9.Present and no IDirect3DDevice9.Present at all - so a loader that counted only
// the device's would sit in its menu waiting for a present that never comes. Different arity from the
// device's Present, so a different function: an x86 stdcall callee pops its own arguments.
static HRESULT WINAPI vk_d3d9_SwapChain_Present(void* self, void* pRect, void* pDestRect,
                                                void* hOverride, void* pDirtyRegion, u32 dwFlags)
{
  (void)self;
  (void)pRect;
  (void)pDestRect;
  (void)hOverride;
  (void)pDirtyRegion;
  (void)dwFlags;
  vk_d3d9_count((unsigned int)vk_d3d9_row(VKD9_IF_SWAPCHAIN, 3), 1);
  vk_d3d9_note_present();
  return VK_OK;
}

// Accepts the gamma ramp and ignores it, as the window code applies it.
static void WINAPI vk_d3d9_SetGammaRamp(void* self, u32 swapChain, u32 flags, void* pRamp)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);

  (void)o;
  (void)swapChain;
  (void)flags;
  (void)pRamp;
  vk_d3d9_count((unsigned int)vk_d3d9_row(3, 21), 1);
  // Absorbed, as the boundary file says: a Vulkan backend keeps the gamma ramp itself - the window
  // server's gamma has no D3D9 object to hold it. The ramp stays in src/window.c's SetDeviceGammaRamp.
}

// Sets a memory block to a specific value if a pointer is provided.
static void WINAPI vk_d3d9_GetGammaRamp(void* self, u32 swapChain, void* pRamp)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(self);

  (void)o;
  (void)swapChain;
  vk_d3d9_count((unsigned int)vk_d3d9_row(3, 22), 1);
  if (pRamp)
  {
    memset(pRamp, 0x01, 3 * 256 * 2); // D3DGAMMARAMP: a flat ramp, never an identity we did not build
  }
}

// ---- the object the loader hands the engine ----

// Checks the generated virtual table structure and initializes or increments a global D3D9 object pointer.
void* vk_d3d9_create(u32 sdkVersion)
{
  u32 i, bad = 0;

  // Self-check the generated table before the engine ever calls through it: every vtable of every
  // interface starts with OUR IUnknown. A slot the generator mis-numbered shows here, in the run's
  // console, instead of taking a live client down on a COM call.
  for (i = 0; i < VK_D3D9_VTABLE_COUNT; i++)
  {
    if (vk_d3d9_vtables[i][0] != (void*)vk_d3d9_QueryInterface ||
        vk_d3d9_vtables[i][1] != (void*)vk_d3d9_AddRef || vk_d3d9_vtables[i][2] != (void*)vk_d3d9_Release)
    {
      bad++;
    }
  }
  if (bad)
  {
    printf("vkdev vtable iunknown mismatch %u - the generated table is not what this file answered\n",
           bad);
    fflush(stdout);
  }
  if (!g_d3d9)
  {
    g_d3d9 = g_pool;
    g_d3d9->alive = 1;
    g_d3d9->iface = 0; // IDirect3D9
    g_d3d9->vtable = vk_d3d9_vtable_0;
    g_d3d9->ref = 1;
    // block 0's slots 0 and 1 are the two the run keeps; the fill cursor starts above them
  }
  else
  {
    g_d3d9->ref++; // vid_restart asks again; the same object answers
  }
  printf("vkdev create sdk 0x%X d3d9_ours 1 modes %u\n", sdkVersion,
         (u32)(sizeof(g_vkModes) / sizeof(g_vkModes[0])));
  fflush(stdout);
  return g_d3d9;
}

// Returns the global device pointer, which is needed to access the initialized rendering device.
void* vk_d3d9_device(void)
{
  return g_device;
}

// IW4x-32: 5.1d - what an object of ours IS, for the layers that record draws (src/backend/vk_draw.c
// binds the VkBuffer a stream names, src/backend/vk_target.c samples the VkImage a stage names and
// copies a surface's bytes). The object table stays private to this file; these three answer one
// question each about it and say "nothing" (NULL / 0) for a pointer this loader never handed out.
const struct vk_res_slot* vk_d3d9_res_of(const void* obj)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of((void*)obj);

  return (o && o->res.made) ? &o->res : NULL;
}

// Retrieves the format of a provided object, returning zero if the object is null.
u32 vk_d3d9_object_format(const void* obj)
{
  const struct vk_d3d9_obj* o = vk_d3d9_obj_of((void*)obj);

  return o ? o->format : 0u; // the D3DFMT the create call named (D3DFMT_INDEX16 / _INDEX32 for a buffer)
}

// Returns the object's bits if the object pointer and bits are valid, and writes the object's capacity to bytesOut
// if provided.
void* vk_d3d9_object_mirror(void* obj, u32* bytesOut)
{
  struct vk_d3d9_obj* o = vk_d3d9_obj_of(obj);

  if (!o || !o->bits)
  {
    return NULL;
  }
  if (bytesOut)
  {
    *bytesOut = o->capacity;
  }
  return o->bits;
}

// Counts and returns the number of set flags in the global g_calls array.
u32 vk_d3d9_census_slots(void)
{
  u32 i, n = 0;

  for (i = 0; i < VK_D3D9_ROW_COUNT; i++)
  {
    if (g_calls[i])
    {
      n++;
    }
  }
  return n;
}

// Returns the count of unimplemented features for the D3D9 backend.
u32 vk_d3d9_unimplemented_count(void)
{
  return g_unimplemented;
}

// One line per slot this run called, named exactly as the boundary file names it, with the call
// count and whether 5.1a answered it for real or only as a stub. This is the work list for
// 5.1b-5.1d, so a slot that was never called prints no line: the census says what the game asked
// for in THIS run, not what the table could answer.
//
// Printed at the front end (from the device's Present) and at the end of the run (src/vkrun.c): a
// run that dies later still has the record of what it called, and a run that reaches its menu says
// so while it is still up. The gate reads names and counts, so printing the same census twice costs
// a line and proves the census is not a post-mortem invention.
void vk_d3d9_census(void)
{
  u32 i, slots = 0, calls = 0;

  // 5.1b: the resource layer reports in the same table the gate reads - both layers' counters, so a
  // run that made nothing, refused something or spent its upload budget says so in the same breath as
  // its census. The read-backs themselves happen at the Unlock that filled the object (5.1b's proof
  // is made by the thread that wrote the bytes; see vk_d3d9_prove).
  vk_d3d9_resource_report();
  vk_res_report();
  vk_shader_report(); // 5.1c: the byte code the front end handed us, opcode by opcode
  vk_draw_report();   // 5.1c: the state combinations the draws asked for, and their pipelines
  vk_target_report(); // 5.1d: the target, the recorded draws, the presents and the frame read-back

  for (i = 0; i < VK_D3D9_ROW_COUNT; i++)
  {
    if (!g_calls[i])
    {
      continue;
    }
    printf("vkdev census %s.%s calls %u %s\n", vk_d3d9_iface_names[vk_d3d9_slot_rows[i].iface],
           vk_d3d9_slot_rows[i].method, g_calls[i], vk_d3d9_slot_rows[i].real ? "real" : "stub");
    slots++;
    calls += g_calls[i];
  }
  if (!slots && !g_unimplemented)
  {
    return; // no COM call ever reached us: nothing to report
  }
  printf("vkdev census slots %u calls %u unimplemented %u presents %u objects %u locks %u peak %u"
         " bytes %u bytes_peak %u\n",
         slots, calls, g_unimplemented, g_presents, g_poolOut, g_locks, g_lockPeak,
         g_mirrorBytes, g_mirrorPeak);
  fflush(stdout);
}

// Copies the global cost value to the provided output structure.
void vk_d3d9_cost(struct vk_d3d9_cost* out)
{
  *out = g_cost;
}
