/* IW4x-32: vkrender.h - what the x64 renderer shows the rest of the DLL.
 *
 * Three things, and that is all of step 1: the Vulkan device of our own (vkrender_vk.c, its entry
 * points taken from vulkan-1.dll at run time - never linked, and never a d3d9 implementation in the
 * chain), the IDirect3D9 the game gets when r_backend says vulkan (vkrender_device.c, whose vtables
 * are generated from iw4x32/vkrender/reference/vulkan_boundary.json), and the takeover of the exe's
 * Direct3DCreate9 import (vkrender_hook.c).
 *
 * Nothing here draws: no materials, no depth, no world (step 2). An unimplemented slot answers
 * E_NOTIMPL and prints one line, so what step 2 still owes is in the log before it is in the frame.
 */
#ifndef IW4X32_VKRENDER_H
#define IW4X32_VKRENDER_H

#include "vk_win32.h"

/* One line of the renderer's own log. The C++ side installs a sink that writes it into the game
 * console; without one (before the console exists, or in a unit that has none) it goes to the
 * debugger. Never NULL-checked twice: set it once, early. */
typedef void (*vkrender_log_fn)(const char* line);

void vkrender_set_logger(vkrender_log_fn logger);
void vkrender_log(const char* format, ...);

/* IW4x-32 step 2: a line that is already formatted. src/backend/vk_port.c routes the backend's
 * printf through here after it has truncated to one line; the C++ sink must not be handed a
 * half-line, and this is the same door vkrender_log uses, without the format step. */
void vkrender_log_line(const char* line);

/* IW4x-32 step 2 (2026-12-13): one line written straight to the process's error handle - no buffer
 * in front of it, so the line exists the moment it is said. The game console is the renderer's log,
 * but the engine writes that through its own buffer, and a process that dies takes the unflushed
 * part with it: run t1797096679 ended its client's console at the first pipeline built, with the
 * twenty seconds of engine lines after it lost, so nothing could say where the client stopped. The
 * lines that name an ending - the crash witness, the exit note, the beat of the watch thread, the
 * first refusal of a frame - go here as well as to the console. It is the same stream the run's
 * client.log captures (the launch redirects 2>&1), so the CHECKs read it too. */
void vkrender_log_now(const char* line);

/* The Vulkan half. vkrender_vk_open() loads vulkan-1.dll through the system loader, creates the
 * instance, picks the physical device the game will draw on and creates one logical device with a
 * graphics queue. It returns 0 with why() filled when any of that is impossible - no vulkan-1.dll,
 * no physical device, no queue - and the D3D9 half then reports the card it has rather than
 * pretending. vkrender_vk() is the one instance, opened on first use; it is not thread-safe to open,
 * which is fine because the game creates its renderer on one thread. */
struct vkrender_vk
{
  int ok;                           /* 1 = instance, physical device and device are ours */
  const char* why;                  /* what stopped it when ok == 0 */
  char name[256];                   /* the device name Vulkan reports */
  u32 vendor_id;
  u32 device_id;
  u32 api_version;                  /* Vulkan, as VK_VERSION_* */
  u32 driver_version;
  u32 physical_count;               /* adapters we could have drawn on */
  /* the device limits the D3D9 caps answer is built from (vkrender_device.c vk_caps_fill), never a wish */
  u32 max_dim_2d;                   /* maxImageDimension2D */
  u32 max_dim_3d;                   /* maxImageDimension3D */
  u32 max_aniso;                    /* maxSamplerAnisotropy, truncated */
  u32 max_color_targets;            /* maxColorAttachments */
  u32 queue_family;
  u32 queue_index;
  void* instance;                   /* VkInstance */
  void* physical;                   /* VkPhysicalDevice */
  void* device;                     /* VkDevice */
  void* queue;                      /* VkQueue of the graphics family */
};

struct vkrender_vk* vkrender_vk(void);
void vkrender_vk_close(void);

/* The IDirect3D9 to answer the exe's Direct3DCreate9 with, or NULL when the Vulkan device could not
 * be opened. The reference the caller gets is the object's own (see vkrender_device.c). */
void* vkrender_direct3d_create9(u32 sdk_version);

/* The import handover (vkrender_hook.c). iat_slot is the game's own IAT slot for d3d9.dll's
 * Direct3DCreate9 - the one x64_boundary.json records, found again by name at run time, because the
 * loader may have moved the image and the game may be a build with a different layout. A slot that is
 * already ours is answered 1 without touching it, and previous (when not NULL) leaves with what the
 * slot held, which is the function a non-vulkan start would have called. why names the failure when
 * the answer is 0. vkrender_release_import() puts it back. */
int vkrender_take_import(void** iat_slot, void** previous, char* why, size_t why_length);
void vkrender_release_import(void);

/* Which backend the next Direct3DCreate9 answers. The renderer cannot read the dvar itself (it is C
 * and knows nothing of the client's dvar machinery) and the component cannot decide once at startup:
 * the game applies a `+set r_backend vulkan` from its own command line after the DLL was loaded, so
 * the question has to be asked at the call. The policy is asked every time the game asks for its
 * renderer, and no policy at all means d3d9 - a start that never came here answers what it always
 * answered, with one jmp through a thunk of ours on the way. */
typedef int (*vkrender_policy_fn)(void);

void vkrender_set_policy(vkrender_policy_fn policy);

/* IW4x-32: r_shadowQuality (0..3), asked the same way - the renderer is C and cannot read the dvar,
 * and the level is the renderer's decision at its sun-shadow path: level 0 keeps the game's own map
 * size and filter, 1 and 2 ask that map bigger (2048 / 4096) with PCF, 3 asks for the PCSS blocker
 * search and penumbra on top of the 4096 map. The tables behind the levels are IW4x32Lighting's in
 * src/Components/Modules/LightingShaders/lighting_math.h; the pass they feed (shadow_pcss_frag.glsl)
 * and the map resize itself are step-2 work that does not run yet, so the level the renderer answers
 * here is what the player asked for, not a promise about the frame - and the dvar's own console line
 * says so at every start. */
typedef int (*vkrender_shadow_quality_fn)(void);

void vkrender_set_shadow_quality_policy(vkrender_shadow_quality_fn policy);

/* The level clamped into the table's range (lighting_math.h stops at 3), 0 when nobody installed a
 * policy - which is every start that never registered the dvar, and a dedicated server. */
int vkrender_shadow_quality(void);

/* The renderer's own name, in the binary: check_x64_vk.py's dll gate looks for it, so that "the DLL
 * built" can never quietly mean "the renderer was left out of the build". */
#define IW4X32_VKRENDER_MARKER "IW4x32-vkrender-x64"

const char* vkrender_version(void);

/* Who answered the game's Direct3DCreate9: -1 nobody yet, 0 the runtime (D3D9, DXVK under Wine), 1 our
 * IDirect3D9. A refused vulkan start that fell back to the runtime answers 0. */
int vkrender_answered(void);

/* Whether the Vulkan device opened - opening it first if nothing has yet, because this is the call
 * that loads vulkan-1.dll. Nobody asks it at startup: a d3d9 start would then carry a Vulkan device
 * it never uses. The Direct3DCreate9 answer of a vulkan start asks it, and a status line can. */
int vkrender_available(void);

/* IW4x-32: whether the device is open WITHOUT opening it: a d3d9 start asks this on every policy
 * call and must not answer itself by loading vulkan-1.dll. 0 until vkrender_available() (or the
 * Direct3DCreate9 answer of a vulkan start) has opened it. */
int vkrender_device_opened(void);

/* Why it did not, in the words that went to the log: "no vulkan-1.dll", "Vulkan reports no physical
 * device", and so on. Never NULL once vkrender_available() has said no. */
const char* vkrender_reason(void);

/* The device Vulkan reports for the adapter we drew on, "" before there is one. What the game shows
 * in its video options and what the log names when a frame is wrong on one card and not another. */
const char* vkrender_name(void);

/* The same device's Vulkan version, as a major and a minor: D3D9 wants a driver version split in
 * halves, and how Vulkan packs the two is this header's business, not the answering file's. */
u32 vkrender_driver_major(void);
u32 vkrender_driver_minor(void);

/* The procedure lookup of vkrender_vk.c (instance exports, or the loader with a null instance), for the
 * units that include <vulkan/vulkan.h> themselves: this header leaves the Vulkan types out. */
#ifdef VKAPI_PTR
PFN_vkVoidFunction vkrender_proc(VkInstance instance, const char* name);
#endif

#endif /* IW4X32_VKRENDER_H */
