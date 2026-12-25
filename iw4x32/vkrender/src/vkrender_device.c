/* IW4x-32: vkrender_device.c - the object our Direct3DCreate9 hands back.
 *
 * One file, three generated includes and no hand-written vtable: the slots, their order and their
 * arity come from iw4x32/vkrender/reference/vulkan_boundary.json through
 * tools/gen_vk_d3d9_slots.py, and tools/check_x64_vk.py compares those generated files against that
 * file - so what the game calls cannot drift from what this tree claims it calls.
 *
 * What an answer IS in step 1:
 *   - IUnknown: ours for every object we hand out (a refcount is not a per-row answer).
 *   - the adapter queries of IDirect3D9: real values, from the Vulkan device of vkrender_vk.c and
 *     from the desktop the game's window sits on.
 *   - CreateDevice: our own device object, with the generated vtable of IDirect3DDevice9.
 *   - a call that hands any other object out: an object of the interface its own signature names, so
 *     the calls the game makes on it reach our answers and one log line says it is still empty.
 *   - everything else: the empty answer of its own return type and ONE log line naming the interface
 *     and the method, so what step 2 still owes is in the log before it is in the frame. A slot asked
 *     every frame logs once, not every frame.
 *
 * Step 2 wires the Direct3DCreate9 answer to src/backend/vk_d3d9.c: the game's IDirect3D9 is the
 * backend's object, because the backend is the only implementation of the resource, state and draw
 * rows and its rows read the object model of that file. This file stays the entry point the import
 * handover calls, the crash witness, and the census of the step-1 adapter answers.
 */
#include "vkrender.h"
#include "vkrender_device.h" /* the three helpers the generated answers below call */
#include "backend/vk_d3d9.h" /* vk_d3d9_create: the object a Vulkan run gets */

#include <d3d9.h> /* the structs the game passes us to fill: types and constants, and no import */

#include "vk_d3d9_slots.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* D3DFORMAT of the desktop's 32-bit surface, which is the format the game is happy with and the one
 * the loader's display state reported for its own: d3d9types.h spells both of them, so the answer
 * names D3D9's own formats. A VkFormat is a different number for different bits and nothing here
 * hands one out - choosing the image's format is step 2. */

/* the object of every interface we hand out: the vtable first, because that is where COM says it
 * is, then the two words our answers need - which interface this is (QueryInterface wants it, and so
 * does anything that reads the row table) and how many callers hold it */
struct vk_object
{
  void** vtable;
  u32 refcount;
  u32 iface;
};

/* IIDs as bytes: the same numbers d3d9.h defines, spelled here because __uuidof needs the C++
 * declaration and this is C. The engine asks for these two and for IUnknown; anything else is
 * answered E_NOINTERFACE and logged, which is how step 2 learns what to answer next. */
static const unsigned char vk_iid_unknown[16] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
static const unsigned char vk_iid_direct3d9[16] = {
    0xB6, 0xE6, 0x44, 0xD5, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46};
static const unsigned char vk_iid_device9[16] = {
    0x30, 0xF6, 0x5B, 0x88, 0xB6, 0x01, 0xDA, 0x11, 0x9F, 0x01, 0x00, 0x03, 0x4B, 0xFE, 0x18, 0x41};

static void* vk_d3d9_stub_call(u32 row, void* self, void** argv);
static void* vk_d3d9_missing(u32 iface, u32 slot, void* self);
static void* vk_d3d9_hand_row(u32 row, void* self, void** argv);

#include "vk_d3d9_stubs.inc"
#include "vk_d3d9_vtables.inc"
#include "vkrender_answers.inc"

/* argv, as the generated answers pack it: pointers as they are, a u32/BOOL as its value in a pointer
 * slot, and a float as its bits - the answer has to NAME a float (it arrives in an xmm register), so
 * only the packing is ours. vk_d3d9_bits is what a generated answer calls; the two readers are what
 * an answer here calls. */
void* vk_d3d9_bits(float value)
{
  u32 bits;

  memcpy(&bits, &value, sizeof(bits));
  return (void*)(uintptr_t)bits;
}

// Retrieves a 32-bit unsigned integer value from an array of void pointers at a specified index.
u32 vk_d3d9_arg_u32(void** argv, u32 index)
{
  return (u32)(uintptr_t)argv[index];
}

// Retrieves a float value from an array of void pointers by reinterpreting the stored bits.
float vk_d3d9_arg_float(void** argv, u32 index)
{
  u32 bits = (u32)(uintptr_t)argv[index];
  float value;

  memcpy(&value, &bits, sizeof(value));
  return value;
}

/* ------------------------------------------------------------------ the objects */

static void vk_note(const char* format, ...);

// Allocates and initializes a new vk_object structure with a specified interface.
static struct vk_object* vk_object_new(int iface)
{
  struct vk_object* obj;

  if (iface < 0 || iface >= VK_D3D9_IFACE_COUNT)
  {
    return NULL;
  }
  obj = (struct vk_object*)calloc(1, sizeof(*obj));
  if (!obj)
  {
    return NULL;
  }
  obj->vtable = vk_d3d9_vtables[iface];
  obj->refcount = 1;
  obj->iface = (u32)iface;
  return obj;
}

// Returns the string name for a given interface ID, providing "?" if the ID is out of range.
static const char* vk_iface_name(u32 iface)
{
  return iface < (u32)VK_D3D9_IFACE_COUNT ? vk_d3d9_iface_names[iface] : "?";
}

/* the interface index of a name, in the boundary file's own sorted order - the order the generated
 * tables are built in - or -1 when the file has no such interface */
static int vk_iface_of(const char* name)
{
  for (u32 i = 0; i < (u32)VK_D3D9_IFACE_COUNT; i++)
  {
    if (strcmp(vk_d3d9_iface_names[i], name) == 0)
    {
      return (int)i;
    }
  }
  return -1;
}

// Checks if a given interface ID pointer matches the provided bytes.
static int vk_iid_is(const void* iid, const unsigned char* bytes)
{
  return iid && memcmp(iid, bytes, 16) == 0;
}

/* one line per interface we answer, once per IID we do not: what the game asks for that we cannot
 * give is the shortest way for step 2 to know what to add */
static void vk_note_iid(const void* iid)
{
  static unsigned char seen[8][16];
  int known = 0;

  for (int i = 0; i < 8; i++)
  {
    if (memcmp(seen[i], iid, 16) == 0)
    {
      known = 1;
      break;
    }
  }
  if (known)
  {
    return;
  }
  for (int i = 0; i < 8; i++)
  {
    if (seen[i][0] == 0 && seen[i][1] == 0)
    {
      memcpy(seen[i], iid, 16);
      break;
    }
  }
  vkrender_log("vkrender: QueryInterface for an interface we do not answer: "
               "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
               ((const unsigned char*)iid)[3], ((const unsigned char*)iid)[2],
               ((const unsigned char*)iid)[1], ((const unsigned char*)iid)[0],
               ((const unsigned char*)iid)[5], ((const unsigned char*)iid)[4],
               ((const unsigned char*)iid)[7], ((const unsigned char*)iid)[6],
               ((const unsigned char*)iid)[8], ((const unsigned char*)iid)[9],
               ((const unsigned char*)iid)[10], ((const unsigned char*)iid)[11],
               ((const unsigned char*)iid)[12], ((const unsigned char*)iid)[13],
               ((const unsigned char*)iid)[14], ((const unsigned char*)iid)[15]);
}

/* the generated declarations name every parameter by type only, so an answer here names them the
 * same way and casts inside (see the note in vk_d3d9_vtables.inc). */

// Checks if the object supports a requested interface and returns a pointer to it if it does.
static HRESULT vk_d3d9_QueryInterface(void* self, const void* iid, void* out)
{
  struct vk_object* obj = (struct vk_object*)self;
  int wants = -1;

  if (!out)
  {
    return E_POINTER;
  }
  *(void**)out = NULL;

  if (vk_iid_is(iid, vk_iid_unknown))
  {
    wants = (int)obj->iface; /* every object is its own IUnknown */
  }
  else if (vk_iid_is(iid, vk_iid_direct3d9))
  {
    wants = vk_iface_of("IDirect3D9");
  }
  else if (vk_iid_is(iid, vk_iid_device9))
  {
    wants = vk_iface_of("IDirect3DDevice9");
  }
  else
  {
    vk_note_iid(iid);
    return E_NOINTERFACE;
  }

  /* one pointer serves every interface we answer: no multiple inheritance, so the object's address
   * IS the address of each of its vtables' objects - but it is only the interface it was created as */
  if (wants != (int)obj->iface)
  {
    vk_note_iid(iid);
    return E_NOINTERFACE;
  }
  obj->refcount++;
  *(void**)out = obj;
  return S_OK;
}

// Increments the reference count of the object pointed to by self.
static u32 vk_d3d9_AddRef(void* self)
{
  struct vk_object* obj = (struct vk_object*)self;

  return ++obj->refcount;
}

// Decrements the reference count and frees the object if the count reaches zero.
static u32 vk_d3d9_Release(void* self)
{
  struct vk_object* obj = (struct vk_object*)self;

  if (obj->refcount > 0)
  {
    obj->refcount--;
  }
  if (obj->refcount == 0)
  {
    /* step 1 has no resources behind a sub-object, so an object dies with its memory. When step 2
     * puts a VkImage behind a texture this becomes the path that waits for the device and destroys
     * it - and nothing else changes, because this is already the only place an object dies. */
    free(obj);
  }
  return 0;
}

/* ------------------------------------------------------------------ what step 1 answers */

/* The names in vkrender_answers.inc are the generator's - one per method the boundary file marks
 * HAND - so an answer written here under one of them would meet its generated definition in the same
 * translation unit. The answers step 1 really gives are therefore named vk_answer_* and reached from
 * vk_d3d9_hand_row below, which is the ONE place the generated answers come to. Each takes the row's
 * self and its argv as the generated answer packed it, and hands back its HRESULT or its value in a
 * pointer, which is exactly what vk_d3d9_hand_row's callers unpack. */

/* the desktop's current mode: the modes the game enumerates and the one it creates its device with
 * come from here. The 32-bit loader read its display state off the loader; a Windows DLL asks
 * Windows, which is what a d3d9 runtime does too. */
static int vk_desktop_mode(DEVMODEW* mode)
{
  memset(mode, 0, sizeof(*mode));
  mode->dmSize = (WORD)sizeof(*mode);
  return EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, mode) && mode->dmPelsWidth != 0;
}

// Populates a display mode structure using width, height, refresh rate, and format from a desktop structure.
static void vk_fill_display_mode(D3DDISPLAYMODE* m, const DEVMODEW* desktop)
{
  memset(m, 0, sizeof(*m));
  m->Width = desktop->dmPelsWidth;
  m->Height = desktop->dmPelsHeight;
  m->RefreshRate = desktop->dmDisplayFrequency;
  m->Format = desktop->dmBitsPerPel == 32 ? D3DFMT_A8R8G8B8 : D3DFMT_X8R8G8B8;
}

/* IDirect3D9::GetAdapterCount - the adapters Vulkan enumerated, and never zero: a game that gets 0
 * here has no adapter to create a device on and stops before it can report anything useful. */
static void* vk_answer_adapter_count(void* self, void** argv)
{
  u32 count = vkrender_vk()->physical_count;

  (void)self;
  (void)argv;

  return (void*)(uintptr_t)(count ? count : 1u);
}

/* IDirect3D9::GetAdapterModeCount - as many modes as vk_answer_enum_adapter_modes can fill in, which
 * is one. A count larger than the list the same object answers is how a mode loop runs off the end of
 * a caller's array. */
static void* vk_answer_adapter_mode_count(void* self, void** argv)
{
  DEVMODEW desktop;

  (void)self;
  (void)argv;

  return (void*)(uintptr_t)(vk_desktop_mode(&desktop) ? 1u : 0u);
}

/* IDirect3D9::GetAdapterIdentifier - the card, as Vulkan says it. */
static void* vk_answer_adapter_identifier(void* self, void** argv)
{
  D3DADAPTER_IDENTIFIER9* id = (D3DADAPTER_IDENTIFIER9*)argv[2];
  struct vkrender_vk* vk = vkrender_vk();

  (void)self;

  if (!id)
  {
    return (void*)(uintptr_t)E_POINTER;
  }
  memset(id, 0, sizeof(*id));
  strncpy(id->Driver, "iw4x32-vk", sizeof(id->Driver) - 1);
  strncpy(id->Description, vk->ok ? vk->name : "no Vulkan device", sizeof(id->Description) - 1);
  strncpy(id->DeviceName, "\\\\.\\DISPLAY1", sizeof(id->DeviceName) - 1);
  id->DriverVersion.HighPart = (LONG)vkrender_driver_major();
  id->DriverVersion.LowPart = (LONG)vkrender_driver_minor();
  id->VendorId = vk->vendor_id;
  id->DeviceId = vk->device_id;
  vk_note("GetAdapterIdentifier: %s (vendor 0x%04x device 0x%04x)", id->Description, id->VendorId,
          id->DeviceId);
  return (void*)(uintptr_t)S_OK;
}

/* IW4x-32 2026-12-11: the caps answer and the engine's requirement walk, ported from the 32-bit
 * loader (src/backend/vk_d3d9.c, same offsets: D3DCAPS9 holds no pointer, so x64 lays it out the
 * same). The step-1 answer left the shader version tokens 0 and the RX 570 run t1796933091 ended 3 ms
 * after GetDeviceCaps - the engine's "doesn't support pixel shader 3.0" Sys_Error, unprinted. */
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
static void vk_caps_fill(void* caps, const struct vkrender_vk* vk)
{
  u32 dim = 0, dim3d = 0, aniso = 0, rts = 1;

  if (vk && vk->ok)
  {
    dim = vk->max_dim_2d;
    dim3d = vk->max_dim_3d; // 0 = this device gave no 3D extent: the 0x60 row says so out loud
    aniso = vk->max_aniso;
    rts = vk->max_color_targets ? vk->max_color_targets : 1;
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
      vk_note("vkdev caps %s %s caps+0x%02X is 0x%08X, the row wants 0x%08X set and refuses 0x%08X - \"%s\"",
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
      vk_note("vkdev caps FATAL %s caps+0x%02X is %u, want 0x%08X..0x%08X - \"%s\"", who, row->off,
             value, row->low, row->high, row->sentence);
      fatal++;
    }
  }
  if (fatal)
  {
    vk_note("vkdev caps FATAL %s fails %u row(s) the engine stops on", who, fatal);
  }
  return fatal;
}

/* IDirect3D9::GetDeviceCaps - the device's own limits through vk_caps_fill, then the engine's own walk
 * over them, so a row it would stop on is named in this run's console first. */
static void* vk_answer_get_device_caps(void* self, void** argv)
{
  D3DCAPS9* c = (D3DCAPS9*)argv[2];

  (void)self;

  if (!c)
  {
    return (void*)(uintptr_t)E_POINTER;
  }
  memset(c, 0, sizeof(*c));
  vk_caps_fill(c, vkrender_vk());
  vk_caps_check(c, vk_d3d9_arg_u32(argv, 0) == 0 ? "adapter 0" : "adapter other");
  return (void*)(uintptr_t)S_OK;
}

/* the one mode the game is offered, and asked for: the desktop's. An enumerated list to pick a
 * resolution out of is step 2's (EnumDisplaySettings or VK_KHR_display both reach it). */
static void* vk_answer_enum_adapter_modes(void* self, void** argv)
{
  DEVMODEW desktop;

  (void)self;

  if (!argv[3] || !vk_desktop_mode(&desktop))
  {
    return (void*)(uintptr_t)D3DERR_NOTAVAILABLE;
  }
  vk_fill_display_mode((D3DDISPLAYMODE*)argv[3], &desktop);
  return (void*)(uintptr_t)S_OK;
}

// Retrieves and applies the current desktop display mode using vk_desktop_mode and vk_fill_display_mode.
static void* vk_answer_adapter_display_mode(void* self, void** argv)
{
  DEVMODEW desktop;

  (void)self;

  if (!argv[1] || !vk_desktop_mode(&desktop))
  {
    return (void*)(uintptr_t)D3DERR_NOTAVAILABLE;
  }
  vk_fill_display_mode((D3DDISPLAYMODE*)argv[1], &desktop);
  return (void*)(uintptr_t)S_OK;
}

/* IDirect3D9::GetAdapterMonitor - the monitor adapter N shows on, as Windows (or Wine) names it: the
 * engine matches it against the monitor of the window it is about to create, to pick the adapter it
 * creates its device on. Adapter 0 is the primary monitor; this renderer answers one adapter's modes
 * (GetAdapterModeCount), so every adapter maps to the primary one. 2026-12-11: unanswered, this was
 * where every `r_backend vulkan` client quit, before it had a window. The generated row returns it
 * pointer-sized (gen_vk_d3d9_slots.py RET["HMONITOR"]), so x64 gets the whole handle. */
static void* vk_answer_adapter_monitor(void* self, void** argv)
{
  POINT origin = {0, 0};

  (void)self;
  (void)argv;

  return (void*)MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
}

/* IDirect3D9::CreateDevice - the step-1 claim: the game gets OUR device object, with the generated
 * IDirect3DDevice9 vtable, and no d3d9 runtime is involved anywhere below it. The object is the one
 * the row's own obj/outIdx columns name, so this only answers it and says what it is. */
static void* vk_answer_create_device(void* self, void** argv)
{
  struct vk_object* device;

  (void)self;

  if (!argv[5])
  {
    return (void*)(uintptr_t)D3DERR_INVALIDCALL;
  }
  *(void**)argv[5] = NULL;

  device = vk_object_new(vk_iface_of("IDirect3DDevice9"));
  if (!device)
  {
    return (void*)(uintptr_t)E_OUTOFMEMORY;
  }
  *(void**)argv[5] = device;
  vk_note("CreateDevice: our IDirect3DDevice9 (%d slots answered, nothing drawn yet)",
          (int)VK_D3D9_VT_3_SLOTS);
  return (void*)(uintptr_t)S_OK;
}

/* the rows above, by interface and method: the row's INDEX in the generated table is the order the
 * boundary file's interfaces sort in, which is a fact about the file rather than about COM, so an
 * interface added to it would quietly move every answer below it. A name cannot move. */
static const struct vk_answer
{
  const char* method;
  void* (*fn)(void* self, void** argv);
} vk_answers[] = {
    {"GetAdapterCount", vk_answer_adapter_count},
    {"GetAdapterModeCount", vk_answer_adapter_mode_count},
    {"GetAdapterIdentifier", vk_answer_adapter_identifier},
    {"GetDeviceCaps", vk_answer_get_device_caps},
    {"EnumAdapterModes", vk_answer_enum_adapter_modes},
    {"GetAdapterDisplayMode", vk_answer_adapter_display_mode},
    {"GetAdapterMonitor", vk_answer_adapter_monitor},
    {"CreateDevice", vk_answer_create_device},
};

/* ------------------------------------------------------------------ the dispatcher */

// Formats a string from variable arguments and calls vkrender_log with the resulting message.
static void vk_note(const char* format, ...)
{
  char line[448];
  va_list args;

  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  vkrender_log(line);
}

/* IW4x-32 (2026-12-13): the same line twice - into the game console and straight past every buffer.
 * The engine writes the console through a 4 KB buffer and a client that dies takes the unflushed
 * half with it (run t1797096679: its console ended at the first pipeline built and named nothing
 * that followed), so the three witnesses below - the row trace, the exit note, the crash line - are
 * said both ways. The row trace is one line per row EVER met, so the last one in the run's
 * client.log is the last new question the engine asked our device. */
static void vk_note_now(const char* format, ...)
{
  char line[448];
  va_list args;

  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);
  vkrender_log_line(line);
  vkrender_log_now(line);
}

/* one line per row, whatever the frame rate: the census of a live run is then a list of what step 1
 * answered and what it owes */
static void vk_note_row(u32 row, const char* what)
{
  static unsigned char noted[VK_D3D9_ROW_COUNT];
  const struct vk_d3d9_slot_row* r = &vk_d3d9_slot_rows[row];

  if (noted[row])
  {
    return;
  }
  noted[row] = 1;
  vk_note("vkdev unimplemented %s::%s - %s", vk_iface_name(r->iface), r->method, what);
}

/* IW4x-32 2026-12-11: the last row any answer came through, and the crash line that names it. A
 * client that dies inside or right after one of our rows otherwise leaves no line at all (the RX 570
 * run t1796923664 ended on "Direct3DCreate9 answered" and nothing else), and the next row to port
 * is only guessable. The handler only prints - it never handles anything - and gives up after a few
 * lines, because a first-chance exception is not always fatal. Through the game console like every
 * other vkrender line (a printf here reaches no captured stream). */
static volatile long vk_last_row = -1;
static volatile long vk_crash_lines;

/* every row's first call, in call order, in the game console: where a client that exits on its own
 * stopped asking is the next thing to port */
static void vk_trace_row(u32 row)
{
  static unsigned char traced[VK_D3D9_ROW_COUNT];
  static volatile long order;

  if (row >= VK_D3D9_ROW_COUNT || traced[row])
  {
    return;
  }
  traced[row] = 1;
  vk_note_now("vkdev call #%ld %s::%s", InterlockedIncrement(&order), vk_iface_name(vk_d3d9_slot_rows[row].iface),
              vk_d3d9_slot_rows[row].method);
}

/* the process is ending: which row came last says where the engine gave up on our device */
static void vk_exit_note(void)
{
  long row = vk_last_row;

  vk_note_now("vkdev exit: the process is ending - last row answered: %s%s%s",
         row >= 0 ? vk_iface_name(vk_d3d9_slot_rows[row].iface) : "none yet", row >= 0 ? "::" : "",
         row >= 0 ? vk_d3d9_slot_rows[row].method : "");
}

// Handles specific exceptions to log crash details when certain error codes occur.
static LONG CALLBACK vk_crash_note(EXCEPTION_POINTERS* info)
{
  const EXCEPTION_RECORD* e = info->ExceptionRecord;
  HMODULE module = NULL;
  char name[MAX_PATH] = "?";
  long row = vk_last_row;

  if (e->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && e->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
      e->ExceptionCode != EXCEPTION_INT_DIVIDE_BY_ZERO && e->ExceptionCode != EXCEPTION_STACK_OVERFLOW &&
      e->ExceptionCode != EXCEPTION_PRIV_INSTRUCTION)
  {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (InterlockedIncrement(&vk_crash_lines) > 3)
  {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                         (LPCSTR)e->ExceptionAddress, &module))
  {
    GetModuleFileNameA(module, name, sizeof(name));
  }
  vk_note_now("vkdev crash 0x%08lX at %p (%s+0x%llX) reading %p - last row answered: %s",
         (unsigned long)e->ExceptionCode, e->ExceptionAddress, strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name,
         (unsigned long long)((uintptr_t)e->ExceptionAddress - (uintptr_t)module),
         e->NumberParameters > 1 ? (void*)e->ExceptionInformation[1] : NULL,
         row >= 0 ? vk_d3d9_slot_rows[row].method : "none yet");
  if (row >= 0)
  {
    vk_note_now("vkdev crash: last row was %s::%s", vk_iface_name(vk_d3d9_slot_rows[row].iface),
           vk_d3d9_slot_rows[row].method);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// Returns a function pointer if the row implements "IDirect3D9," otherwise it returns an object or null.
static void* vk_d3d9_hand_row_inner(u32 row, void* self, void** argv)
{
  const struct vk_d3d9_slot_row* r = &vk_d3d9_slot_rows[row];
  void* object;

  vk_last_row = (long)row;
  vk_trace_row(row);

  /* the answers above are IDirect3D9's: the same method name on another interface (a device's
   * GetDeviceCaps, a texture's GetLevelCount) means something else and takes other arguments */
  if (r->iface == (u32)vk_iface_of("IDirect3D9"))
  {
    for (u32 i = 0; i < (u32)(sizeof(vk_answers) / sizeof(*vk_answers)); i++)
    {
      if (strcmp(vk_answers[i].method, r->method) == 0)
      {
        return vk_answers[i].fn(self, argv);
      }
    }
  }

  if (r->obj != 0)
  {
    /* a call that hands an object out, and this file answers none of them by hand: the game gets an
     * object with the generated vtable of the interface its own signature names, so the calls it
     * makes on the object reach our answers (and the log says the object is empty rather than letting
     * the caller believe it is not). */
    object = vk_object_new((int)r->obj - 1);
    if (!object)
    {
      vk_note_row(row, "no memory for the object it hands out");
      return (void*)(uintptr_t)E_OUTOFMEMORY;
    }
    if (r->outIdx < VK_D3D9_ROW_COUNT && argv[r->outIdx])
    {
      *(void**)argv[r->outIdx] = object;
    }
    vk_note_row(row, "answered with an empty object of the interface step 2 fills");
    return (void*)(uintptr_t)S_OK;
  }

  vk_note_row(row, "not answered in step 1");
  return NULL;
}

/* IW4x-32 (2026-12-13, the task of the silent death after the first draw): every generated answer of
 * this device reaches the code above through this one name, so this is where a fault inside an answer
 * is caught - named unbuffered (code, address, the row it was answering) and answered as the row that
 * was never met, instead of taking the client down with it. A wrong answer is recoverable to the
 * engine; a dead render process is not, and builds since r5245 leave no minidump behind.
 * vk_d3d9_stub_call needs no guard: it only counts and prints. */
static int vk_row_guard(EXCEPTION_POINTERS* info)
{
  long row = vk_last_row;

  vk_note_now("vkdev EXCEPTION code 0x%08lX at %p while answering row %ld %s - answered as not met",
              (unsigned long)info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress,
              row, row >= 0 ? vk_d3d9_slot_rows[row].method : "?");
  return EXCEPTION_EXECUTE_HANDLER;
}

// Calls an inner function and returns its result, or null if an exception occurs.
static void* vk_d3d9_hand_row(u32 row, void* self, void** argv)
{
  void* out;

  __try
  {
    out = vk_d3d9_hand_row_inner(row, self, argv);
  }
  __except (vk_row_guard(GetExceptionInformation()))
  {
    out = NULL;
  }
  return out;
}

// Records the current row number and prints a note indicating the step was not answered.
static void* vk_d3d9_stub_call(u32 row, void* self, void** argv)
{
  (void)self;
  (void)argv;

  vk_last_row = (long)row;
  vk_trace_row(row);
  vk_note_row(row, "not answered in step 1");
  return NULL;
}

// Returns a null pointer and logs a message when a specific device interface and slot are not implemented.
static void* vk_d3d9_missing(u32 iface, u32 slot, void* self)
{
  (void)self;

  vk_note("vkdev unimplemented %s.slot%u", vk_iface_name(iface), slot);
  return (void*)(uintptr_t)E_NOTIMPL;
}

/* ------------------------------------------------------------------ Direct3DCreate9 */

/* IW4x-32: this file is shared by every x64 branch (the private tree), but src/backend is compiled
 * only where the branch's premake5.lua lists it (feat/x64-vk-step2-*). Every other branch built this
 * file without vk_d3d9.c and failed to link on vk_d3d9_create (task 1033, 2026-12-11). When no object
 * defines vk_d3d9_create, MSVC binds the name to this stub instead: r_backend vulkan then refuses
 * with the note below, and every d3d9 build links as before. */
void* vk_d3d9_create_absent(u32 sdk_version)
{
  (void)sdk_version;
  return NULL;
}
#if defined(_M_IX86)
#pragma comment(linker, "/alternatename:_vk_d3d9_create=_vk_d3d9_create_absent") /* x86 C names carry a _ */
#else
#pragma comment(linker, "/alternatename:vk_d3d9_create=vk_d3d9_create_absent")
#endif

// Attempts to create a Direct3D 9 interface, returning NULL if either the Vulkan device or the D3D9 object creation
// fails.
void* vkrender_direct3d_create9(u32 sdk_version)
{
  struct vkrender_vk* vk = vkrender_vk();
  void* d3d9;

  if (!vk->ok)
  {
    /* no answer rather than a broken one: the caller's own error path then says the renderer could
     * not start, which is the truth, and the reason is the line above it */
    vk_note("Direct3DCreate9(%u) refused: no Vulkan device (%s)", sdk_version,
            vk->why ? vk->why : "unknown");
    return NULL;
  }

  /* IW4x-32 step 2: the object is the backend's. Its rows answer the resource, state and draw
   * calls, and its GetSwapChain hands out the object whose Present reaches vkwin_frame.c; the
   * step-1 rows below stay as the witness of what the adapter half measured, answered only for as
   * long as an object of THIS table is alive (nothing hands one out since step 2). */
  d3d9 = vk_d3d9_create(sdk_version);
  if (!d3d9)
  {
    vk_note("Direct3DCreate9(%u) refused: the renderer's IDirect3D9 could not come up "
            "(or this build does not compile src/backend)", sdk_version);
    return NULL;
  }
  {
    static volatile long installed;
    if (InterlockedExchange(&installed, 1) == 0)
    {
      AddVectoredExceptionHandler(1, vk_crash_note);
      atexit(vk_exit_note);
    }
  }
  vk_note("Direct3DCreate9(%u) answered with our IDirect3D9 on %s: %d slots, %d rows, "
          "one calling convention",
          sdk_version, vk->name, (int)(VK_D3D9_VT_0_SLOTS + VK_D3D9_VT_PAD), (int)VK_D3D9_ROW_COUNT);
  return d3d9;
}
