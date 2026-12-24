#ifndef IW4X32_VK_D3D9_H
#define IW4X32_VK_D3D9_H
// IW4x-32: the loader's OWN IDirect3D9 and IDirect3DDevice9 - what a run with `r_backend vulkan`
// answers the engine's Direct3DCreate9 with, so the engine's device slots (0x066DEF84 / 0x066DEF88)
// hold our objects and no d3d9.dll, DXVK or wined3d is ever mapped (phase 5.1a).
//
// The engine imports exactly ONE D3D9 function - Direct3DCreate9 - and reaches everything else
// through COM vtable calls on the objects it keeps (iw4x32/reference/vulkan_boundary.json, phase 1).
// That is why the native backend can be an object instead of a library: the boundary is the vtable.
//
// What this step is: every slot the boundary file lists for the interfaces it describes has an entry
// in our vtable, and every slot counts its calls. A slot the renderer has to answer for real - the
// adapter probe, the device creation, the device-loss polls - answers from the loader's Vulkan
// physical device; the rest answer success with plausible values and say so in the census
// (`stub`). A slot the file names no method for answers E_NOTIMPL and logs
// `vkdev unimplemented <Interface>.slot<N>`. Nothing here draws.
//
// The census is the work list for 5.1b-5.1d, so it is printed at the end of every run that used the
// object, one line per slot that was called, named exactly as the boundary file names it.
//

#include "../win32.h"

struct vk_res_slot; // the resource layer's record of what an object is on the device (vk_res.h)

// The Direct3DCreate9 answer for a Vulkan run: our own IDirect3D9, refcounted, or NULL when this
// process is not a rendering one. The caller must NOT have loaded a D3D9 library for this.
void* vk_d3d9_create(u32 sdkVersion);

// The device this object handed out (0x066DEF88's object), NULL until CreateDevice answered.
void* vk_d3d9_device(void);

// One "vkdev census <Interface>.<Method> calls <N> <stub|real>" line per slot that was called, and
// one "vkdev census slots <N> calls <M> unimplemented <K>" summary. Called at the end of the run
// (src/vkrun.c), after the run's own numbers.
void vk_d3d9_census(void);

// How many census lines vk_d3d9_census would print (0 when the object was never asked for).
u32 vk_d3d9_census_slots(void);

// How many calls landed on a vtable index the boundary file names no method for - each one answered
// E_NOTIMPL and printed one "vkdev unimplemented <Interface>.slot<N>" line. The census summary
// prints the same number; tests/test_vk_d3d9_pool.c measures the answer behind it.
u32 vk_d3d9_unimplemented_count(void);

// IW4x-32: one console line naming the renderer that answered Direct3DCreate9, for the frame status
// tick to re-say it while a run is live (the harness judges the backend from the console's end).
void vk_d3d9_answer_again(void);

// IW4x-32: 5.1d. What a device object IS on the loader's Vulkan device - the VkBuffer a vertex stream
// binds, the VkImage a sampler samples. NULL when the object holds nothing there (a surface, an
// object of another interface, or a pointer this loader never handed out).
const struct vk_res_slot* vk_d3d9_res_of(const void* obj);

// The HWND the engine handed its device (a guest handle, not the SDL window it maps to), or 0 before
// CreateDevice answers. The window a surface must be made on is the one the client shows, and the
// object that answered the create is the only one that was told: the DXVK proxy keeps the same witness
// for its own device (src/d3d9_proxy.c's d3d9_device_window), and a run that selected Vulkan has our
// object in the engine's slot instead of a proxy (2026-11-27: vkrun asked the proxy, got nothing, and
// made its swapchain on the loader's first window - a 322x102 utility window nobody presents to).
void* vk_d3d9_device_window(void);

// The extent CreateDevice / Reset was asked for (0/0 until it answers) and the object GetBackBuffer
// hands out for it, which is what the DLL's shot channel reads a frame out of.
int vk_d3d9_extent(u32* width, u32* height);
void* vk_d3d9_backbuffer(void);

// The host bytes of an object sized by a Create* call (a plain surface, a render target): its mirror,
// allocated at its own extent. NULL when the object is unknown or sized 0. `bytesOut` may be NULL.
void* vk_d3d9_object_mirror(void* obj, u32* bytesOut);

// The D3DFORMAT that object's Create* call named - the index WIDTH for a vertex/index buffer, which
// which a VkBuffer carries no format of its own. 0 for an object no create call sized.
u32 vk_d3d9_object_format(const void* obj);

// IW4x-32: what the buffer Unlocks cost the thread that made them (the IW4X32_VK_COST line).
struct vk_d3d9_cost
{
  u64 uploadUs, uploadBytes;
  u32 uploads;
};
void vk_d3d9_cost(struct vk_d3d9_cost* out);

#endif // IW4X32_VK_D3D9_H
