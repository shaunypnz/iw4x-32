#ifndef IW4X32_VK_RES_H
#define IW4X32_VK_RES_H
// IW4x-32: vk_res - the loader's OWN Vulkan resource layer (phase 5.1b).
//
// 5.1a put our IDirect3DDevice9 in the engine's device slots; every texture and buffer it handed
// out was a C object with a malloc'ed mirror behind it. This file is what turns those into Vulkan
// objects on the loader's own device: one VkImage per texture / cube / volume the front end creates,
// one VkBuffer per vertex and index buffer, host bytes up through a staging buffer, and the way back
// down again (vkCmdCopyImageToBuffer) so an upload can be PROVEN - the gate compares the bytes the
// engine wrote through LockRect with the bytes this layer reads out of the VkImage.
//
// Its own device: the engine creates its textures while the front end boots, long before the
// loader's swapchain half (src/vk_backend.c) gets its turn - and an image needs a logical device,
// not a surface. So this layer brings up instance -> physical -> device -> queue on its own, on the
// same physical device the adapter probe named, and keeps it for the run.
//
// The mip layout is here, not in the object file: the D3D9 row/mip geometry (pitch, block rounding,
// the "levels 0 means the whole chain" rule) decides BOTH where the engine's LockRect bytes sit in
// the mirror and where each level goes in the staging buffer. Kept in one place, the two cannot
// drift; vk_d3d9.c calls these helpers for the mirror.
//
// A format with no VkFormat for this device is refused and logged - never faked with a neighbour.
//

#include "../win32.h"

#include <vulkan/vulkan.h>

#define VK_RES_READS 16u

// What this layer made for one D3D9 resource. vk_d3d9.c owns the struct (it lives in the object
// slot); this layer fills it and destroys what is in it.
struct vk_res_slot
{
  int made;    // 1 once a VkImage / VkBuffer exists
  int isImage; // 1 = VkImage (a texture), 0 = VkBuffer (a vertex/index buffer)
  VkImage image;
  VkDeviceMemory memory;
  u64 memAt, memSize; // IW4x-32: its place in a shared block (vk_pool.h); memSize 0 = the memory is its own
  VkBuffer buffer;
  u32 w, h, depth;   // an image's extent in texels; depth 0 = 2D or cube
  u32 levels;        // mip levels the image really has
  u32 arraySize;     // 6 for a cube texture, else 1
  u32 bytes;         // a buffer's length
  u32 format;        // the D3DFORMAT id (0 for a buffer)
  VkFormat vkformat; // what this device's mapping chose
  VkImageLayout layout; // the layout this image's bytes are really in right now (UNDEFINED until the
                        // first copy transitions it - an unannounced layout is what Vulkan calls
                        // undefined behaviour, and the driver decides what the bytes come out as)
  u64 upSerial;         // IW4x-32: the upload batch that last wrote this buffer, and the range it did
  u64 upLo, upHi;
  u64 drawnSerial;      // IW4x-32: the submission whose draws read this buffer, and the one that wrote it
  u64 wroteSerial;      // last: vk_target_buffer_write keeps the two in order
  u32 readN;            // the bytes that submission's commands have used so far, in a few ranges
  struct
  {
    u32 lo, hi;
  } read[VK_RES_READS];
};

// The run's one layer: NULL when the device cannot come up (then vk_res_why() says why, in the run's
// own words, and every resource is refused out loud rather than handed back as a mirror).
struct vk_res* vk_res_get(void);
struct vk_res* vk_res_existing(void); // the layer only if it is ALREADY up: a Release must not bring
                                      // a device up just to destroy one object on it
const char* vk_res_why(void);

// Make the Vulkan object. 1 = it exists (the slot names it), 0 = refused, `why` filled.
// `usage` is the caller's claim about what the image is for: 5.1b copies into and out of a staging
// buffer (TRANSFER), and a depth format has to be asked for as a depth attachment or no driver makes
// one. The extent of a compressed image is rounded up to whole blocks here, once, so the mirror, the
// staging rows and the image agree on the same geometry.
int vk_res_make_image(struct vk_res* res, struct vk_res_slot* slot, u32 w, u32 h, u32 depth,
                      u32 levels, u32 arraySize, u32 d3d9format, VkFormat format,
                      VkImageUsageFlags usage, char* why, size_t whySize);
int vk_res_make_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 bytes, char* why,
                       size_t whySize);

// Host bytes -> the object. `src` is the engine's own mirror, at the offset a Lock/LockRect handed
// out for that level or range; `srcBytes` how many of them the engine may have written. 1 = the copy
// went through. For an image the level's slices go up: all of them when `slice` is
// VK_RES_ALL_SLICES (a volume's LockBox hands the whole box), one face of a cube when `face` names it
// (`src` then starts at that face's level, which is how D3D9's mirror lays a cube out); for a buffer
// the [offset, offset+len) range of it.
#define VK_RES_ALL_SLICES 0xFFFFFFFFu

// The byte a read-back window is filled with before the driver writes it. Not a value a texture of
// this game holds in every byte of a 64-byte window, so "the answer is all marker" means "the copy
// back wrote nothing".
#define VK_RES_READBACK_MARKER 0xA5u

int vk_res_upload(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice, u32 face,
                  const void* src, u32 srcBytes, char* why, size_t whySize);
int vk_res_upload_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                         const void* src, char* why, size_t whySize);

// IW4x-32 (task 1075): the upload batch. A dynamic vertex/index buffer Unlock is no longer a
// command buffer, a submission and a vkQueueWaitIdle of its own; the copies are recorded into one
// long-lived upload command buffer over a staging ring, and that batch goes to the queue in one
// submission when something on it has to see the bytes. The rule for the layers that SUBMIT on
// this device: flush before your own submission (vk_target.c's submit_now does), so the queue runs
// the copies ahead of the draws that read them. vk_res_wait_uploads is for the paths that must
// read the result themselves (a read-back); it waits, and it is why the proof lines still compare
// bytes the driver really wrote.
int vk_res_upload_pending(struct vk_res* res);                      // copies recorded, not submitted
int vk_res_flush_uploads(struct vk_res* res, char* why, size_t whySize);   // submit, do not wait
int vk_res_wait_uploads(struct vk_res* res, char* why, size_t whySize);    // submit, wait for it

// The same image upload with the CALLER's staging geometry: Vulkan counts bufferRowLength and
// bufferImageHeight in TEXELS even for a multi-texel block format, and getting that wrong (counting
// blocks) is the one mistake an upload of a DXT texture can make silently. The layer refuses such a
// region by name rather than handing it to a driver; only the device test's sabotage mode calls this
// entry point, so the test can show that what it proves is the geometry that round-trips.
int vk_res_upload_geom(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 face,
                       const void* src, u32 srcBytes, u32 rowLengthTexels, u32 imageHeightTexels,
                       char* why, size_t whySize);

// The object -> host bytes. `dst` takes min(dstBytes, one slice) bytes; *got answers how many. The
// gate reads the first 64 of them and compares them with what the engine wrote.
int vk_res_readback(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice,
                    void* dst, u32 dstBytes, u32* got, char* why, size_t whySize);
int vk_res_readback_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                           void* dst, u32* got, char* why, size_t whySize);

// The layer's own bad case (see the .c): the copy with its guards stepped over, for the device test.
// Answers 1 when the copy was recorded, 0 when the guard stepped in.
int vk_res_test_unsafe(struct vk_res* res, struct vk_res_slot* slot, u32 level, const void* src,
                       u32 srcBytes, int skipGuard, int skipLayout, u32* regionBytesOut,
                       u32* needBytesOut);

// Free what a released resource holds (the object slot itself stays in the pool).
void vk_res_destroy(struct vk_res* res, struct vk_res_slot* slot);

// IW4x-32: frames in flight. The device memory of a released resource is freed when the submission
// that was being recorded at its Release has finished; the target layer names both ends of that. The
// queue lock goes around every vkQueue* call on this device, inside any other lock.
void vk_res_open_serial(struct vk_res* res, u64 serial);
void vk_res_collect(struct vk_res* res, u64 done, void (*gone)(void* ctx, VkImage image), void* ctx);
void vk_res_queue_lock(void);
void vk_res_queue_unlock(void);
void vk_res_queue_idle(struct vk_res* res);

// IW4x-32: 5.1c's pipeline layer (src/backend/vk_draw.c) builds VkShaderModules and VkPipelines on
// THIS device - the same logical device the seam hands to iw4x.dll and the one the VkImages of 5.1b
// live on. Handles only: the pipeline layer never destroys the device and never touches the command
// buffer or the staging arena this layer owns.
VkDevice vk_res_device_handle(struct vk_res* res);
VkPhysicalDevice vk_res_physical_handle(struct vk_res* res);
PFN_vkGetDeviceProcAddr vk_res_device_proc_addr(struct vk_res* res);
// IW4x-32 step 2: the same questions of the instance, and the two answers src/vkwin_frame.c
// refuses with (the surface pair on the instance, VK_KHR_swapchain on the device).
VkInstance vk_res_instance_handle(struct vk_res* res);
PFN_vkGetInstanceProcAddr vk_res_instance_proc_addr(struct vk_res* res);
int vk_res_surface_ext(struct vk_res* res);
int vk_res_swapchain_enabled(struct vk_res* res);
// What this device can do with a format (vkGetPhysicalDeviceFormatProperties on the layer's physical
// device). 1 = answered, 0 = no layer / no entry point.
int vk_res_format_properties(struct vk_res* res, VkFormat format, VkFormatProperties* out);

// IW4x-32: 5.1d's target layer (src/backend/vk_target.c) records into this device's queue and
// allocates its own render-target memory on it. One logical device, one queue family - the render
// pass, the VkImages of 5.1b and the pipelines of 5.1c all live on it, so the target has to draw on
// it too; a second device could not combine any of those objects.
VkQueue vk_res_queue_handle(struct vk_res* res);
u32 vk_res_queue_family(struct vk_res* res);
u64 vk_res_up_serial(struct vk_res* res); // the upload batch now open (compare vk_res_slot.upSerial)
// The memory type to allocate `req` with, from this device's own list (the same choice the resource
// layer makes for its objects: device-local when the heap offers it, host-visible for a staging
// buffer). 1 = `*typeOut` is a type the requirements allow.
int vk_res_pick_memory(struct vk_res* res, const VkMemoryRequirements* req,
                       VkMemoryPropertyFlags want, u32* typeOut);

// IW4x-32: 5.1d. The target layer records the layout transition of one of these images into the
// frame's own command buffer, so it announces the change here: the slot's record stays the truth the
// next upload starts from.
void vk_res_note_layout(struct vk_res* res, struct vk_res_slot* slot, VkImageLayout to);
// IW4x-32: moved whenever an image is made, destroyed or put in another layout: textures looked at while this
// stands still are as they were
u32 vk_res_image_epoch(void);

// One "vkdev res layer ..." line: the device it runs on, what it made, refused, uploaded and read
// back. The gate's numbers come from the run, so the layer has to report its own worst case too.
void vk_res_report(void);

// The counters a test reads (a probe that cannot move is a broken probe - the numbers here move when
// the engine uploads, and the gate refuses an all-zero read-back).
struct vk_res_counts
{
  u32 images;     // VkImages that exist now
  u32 buffers;    // VkBuffers that exist now
  u32 made;       // objects this layer made over the whole run
  u32 refused;    // objects it refused (no VkFormat, no memory, a device that never came up)
  u32 uploads;    // staging uploads it issued
  u32 uploadBytes;
  u32 uploadPeak; // one upload's byte count: what the staging arena had to hold at once
  u32 uploadsSkipped; // locks let go WITHOUT an upload because this step's budget is spent - the
                      // mirror still holds the engine's bytes, nothing is claimed about the GPU
  u32 readbacks;
  u32 readbacksEmpty; // read-backs that answered the marker in every byte: the copy landed nothing
  u32 readbackPartial; // read-backs with the marker somewhere in them: the copy covered part of it
  u32 readbackBytes;
  u32 readPeak;   // one read-back's byte count
  u32 arenaBytes; // the staging buffer's size right now
  u32 upFlushes;   // IW4x-32 (task 1075): upload-batch submissions (all the epoch's copies in one)
  u32 upOverlaps;  // copies that overwrote bytes the same batch had already written
  u64 upWaitUs;    // IW4x-32: waiting for the GPU to finish an older batch - GPU time, not copying
  u32 upRingWraps; // ring wraps that had to wait for the batch still reading the bytes ahead
  u32 objectBytes; // the bytes of every live object (the mip chains included)
  u32 memBlocks, memOwn; // IW4x-32: driver allocations live now: shared blocks, and objects with memory of their own
  u32 memStalls;  // times the device said "out of memory" and this layer stopped making objects
  u32 threads;    // distinct threads that called through this layer (the run has more than one)
  u32 crossThread; // calls from any thread but the first one to get here
  u32 collisions; // calls that arrived while ANOTHER thread was inside: 0 with the lock, a number
                  // the -DVK_RES_NO_LOCK=1 build shows (see the lock in vk_res.c)
};
void vk_res_counts(struct vk_res_counts* out);

// The D3D9 geometry, shared by the mirror and the upload path (one source, no drift).
u32 vk_res_mip_stride(const struct vk_res_slot* slot); // one face's mip chain (a cube's mirror holds
                                                       // its faces back to back at this stride)
u32 vk_res_level_offset(const struct vk_res_slot* slot, u32 level, u32 face);
u32 vk_res_bpp(u32 d3d9format);
int vk_res_compressed(u32 d3d9format);
int vk_res_depth_format(VkFormat format);
u32 vk_res_pitch(u32 d3d9format, u32 width);
// Where the texel (x, y) of slice z of a w x h level starts in that level's bytes.
u32 vk_res_texel_offset(u32 d3d9format, u32 w, u32 h, u32 x, u32 y, u32 z);
// What a shader reads from the channels a D3D9 format does not have: grey in all three, alpha one.
VkComponentMapping vk_res_swizzle(u32 d3d9format);

float vk_res_max_anisotropy(const struct vk_res* res); // 0 = the device was opened without it
int vk_res_precise_queries(const struct vk_res* res);   // occlusion queries may count exactly
// The same bytes read (D3DSAMP_SRGBTEXTURE) or written (D3DRS_SRGBWRITEENABLE) as sRGB; 0 = D3D9 has no such
// format, and the state changes nothing.
VkFormat vk_res_srgb_twin(VkFormat format);
// Lets views of both formats be made of the image `ici` describes. `list` and `pair` must outlive the create call.
void vk_res_allow_srgb(const struct vk_res* res, VkImageCreateInfo* ici, VkImageFormatListCreateInfo* list,
                       VkFormat pair[2]);
u32 vk_res_level_size(u32 edge, u32 level);
u32 vk_res_level_bytes(u32 d3d9format, u32 w, u32 h);
u32 vk_res_level_count(u32 w, u32 h, u32 levels);
u32 vk_res_slices(u32 arraySize, u32 depth, u32 level);
u32 vk_res_level_total(const struct vk_res_slot* slot, u32 level); // the bytes ONE lock hands back:
                                                                   // one face's level (2D, cube,
                                                                   // volume texture), the whole box
                                                                   // for a volume
u32 vk_res_mip_total(const struct vk_res_slot* slot);  // every mip of every face and slice
u32 vk_res_object_bytes(const struct vk_res_slot* slot); // the same, spelled out per level

// Lower-case hex of the first `bytes` at `src`, into `out`, which is always NUL-terminated and never
// overflowed. The gate compares the bytes the engine wrote with the bytes read back out of the
// VkImage, so both sets have to appear in the run's console; a checksum cannot be compared byte for
// byte, and a hex prefix is exactly what the corrupted-read-back case flips.
u32 vk_res_hex(const void* src, u32 bytes, char* out, size_t outSize);

#endif // IW4X32_VK_RES_H
