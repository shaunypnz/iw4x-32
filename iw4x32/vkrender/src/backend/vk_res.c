// IW4x-32: vk_res.c - the loader's Vulkan resource layer: a VkImage per texture, a VkBuffer per
// vertex/index buffer, staging uploads of the engine's own bytes, and a copy back that proves them
// (phase 5.1b). See vk_res.h.
//
// What makes this measurable rather than decorative: every object it makes reports itself
// ("vkdev res tex ... ok|refused"), and one upload per run is copied back out of the VkImage with
// vkCmdCopyImageToBuffer so the harness can compare it with the bytes the engine wrote. The layer
// also counts its own worst case (the biggest upload and the biggest read-back it carried), because
// a probe that always reads "perfect" is broken - the gate has to be able to see a bad run.
//

#include "vk_res.h"
#include "vk_pool.h"
#include "vk_rtx.h"
#include "vk_target.h" // IW4x-32: vk_target_now_us

#include "vk_sys.h" // IW4x-32 step 2: dlopen/pthread on both lines (vk_port.h here, POSIX there)
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The device this layer brings up. No surface, no swapchain: the engine creates its textures while
// the front end boots, before src/vk_backend.c gets its turn, and an image needs a logical device
// only. Every entry point comes from vkGetInstanceProcAddr / vkGetDeviceProcAddr - the only Vulkan
// symbol needed at link time is none at all, so the run says which libvulkan answered.
#define VK_RES_ARENA_MIN (256u * 1024u)   // the staging buffer starts here
#define VK_RES_ARENA_MAX (4u * 1024u * 1024u) // and grows to here; a level bigger than this is
                                              // uploaded in row groups, never in one block
// IW4x-32 (task 1075): the upload batch's staging ring. The engine's dynamic vertex/index buffer
// Unlocks - thousands a frame - go up through here at a write cursor of their own, so the queue
// round trip happens once an epoch (the span between two flushes) instead of once a call. 16 MB
// covers a match frame's changed spans with room to spare; a wrap waits for the batch reading the
// bytes ahead (up_flush), so the ceiling bounds the memory, not the correctness.
#define VK_RES_RING_MIN (16u * 1024u * 1024u)
#define VK_RES_RING_MAX (64u * 1024u * 1024u)
#define VK_RES_PHYS_MAX 8

// The D3D9 format ids this layer knows the geometry of, read off deps/dxsdk/Include/d3d9types.h -
// the header the fork's D3D9 hook table builds against and the one the engine's own bytes follow.
// The ids this block carried before had drifted (G32R32F 116 where the header says 115,
// A32B32G32R32F 119 where it says 116, L6V5U5 49 where it says 61), which is the same mistake round
// 8 found in vk_d3d9.c's block: a drifted id is a format that silently falls into the default
// branch, and the default branch is a 4-byte guess.
#define D3DFMT_R8G8B8 20u
#define D3DFMT_A8R8G8B8 21u
#define D3DFMT_X8R8G8B8 22u
#define D3DFMT_R5G6B5 23u
#define D3DFMT_X1R5G5B5 24u
#define D3DFMT_A1R5G5B5 25u
#define D3DFMT_A4R4G4B4 26u
#define D3DFMT_R3G3B2 27u
#define D3DFMT_A8 28u
#define D3DFMT_A8R3G3B2 29u
#define D3DFMT_X4R4G4B4 30u
#define D3DFMT_A2B10G10R10 31u
#define D3DFMT_A8B8G8R8 32u
#define D3DFMT_X8B8G8R8 33u
#define D3DFMT_G16R16 34u
#define D3DFMT_A2R10G10B10 35u
#define D3DFMT_A16B16G16R16 36u
#define D3DFMT_A8P8 40u
#define D3DFMT_P8 41u
#define D3DFMT_L8 50u
#define D3DFMT_A8L8 51u
#define D3DFMT_A4L4 52u
#define D3DFMT_V8U8 60u
#define D3DFMT_L6V5U5 61u
#define D3DFMT_X8L8V8U8 62u
#define D3DFMT_Q8W8V8U8 63u
#define D3DFMT_V16U16 64u
#define D3DFMT_A2W10V10U10 67u
#define D3DFMT_UYVY 0x59565955u // MAKEFOURCC('U','Y','V','Y')
#define D3DFMT_R8G8_B8G8 0x47424752u
#define D3DFMT_YUY2 0x32565955u
#define D3DFMT_G8R8_G8B8 0x42475247u
#define D3DFMT_D16_LOCKABLE 70u
#define D3DFMT_D32 71u
#define D3DFMT_D15S1 73u
#define D3DFMT_D24S8 75u
#define D3DFMT_D24X8 77u
#define D3DFMT_D24X4S4 79u
#define D3DFMT_D16 80u
#define D3DFMT_L16 81u
#define D3DFMT_D32F_LOCKABLE 82u
#define D3DFMT_D24FS8 83u
#define D3DFMT_D32_LOCKABLE 84u
#define D3DFMT_S8_LOCKABLE 85u
#define D3DFMT_DXT1 0x31545844u
#define D3DFMT_DXT2 0x32545844u
#define D3DFMT_DXT3 0x33545844u
#define D3DFMT_DXT4 0x34545844u
#define D3DFMT_DXT5 0x35545844u
#define D3DFMT_INDEX16 101u
#define D3DFMT_INDEX32 102u
#define D3DFMT_Q16W16V16U16 110u
#define D3DFMT_R16F 111u
#define D3DFMT_G16R16F 112u
#define D3DFMT_A16B16G16R16F 113u
#define D3DFMT_R32F 114u
#define D3DFMT_G32R32F 115u
#define D3DFMT_A32B32G32R32F 116u
#define D3DFMT_CxV8U8 117u

// ---- the D3D9 geometry: one source for the mirror's layout and the upload's region list ----

// Checks if a given D3D9 format corresponds to a known DXT compression format.
int vk_res_compressed(u32 d3d9format)
{
  return d3d9format == D3DFMT_DXT1 || d3d9format == D3DFMT_DXT2 || d3d9format == D3DFMT_DXT3 ||
         d3d9format == D3DFMT_DXT4 || d3d9format == D3DFMT_DXT5;
}

// A Vulkan format whose texels are depth/stencil: its copies name the DEPTH aspect and its image has
// to be created as a depth attachment. The ids of that family in vk_format.h: D16_UNORM 124,
// D32_SFLOAT 126, D24_UNORM_S8_UINT 129, D32_SFLOAT_S8_UINT 130, X8_D24_UNORM_PACK32 131.
int vk_res_depth_format(VkFormat format)
{
  return format == VK_FORMAT_D16_UNORM || format == VK_FORMAT_D32_SFLOAT ||
         format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT ||
         format == VK_FORMAT_X8_D24_UNORM_PACK32;
}

// The aspect a copy of this image names. A depth-stencil image has a stencil aspect too; nothing here
// copies stencil bytes, so the depth aspect is the whole claim this layer makes.
static VkImageAspectFlags vk_res_aspect(VkFormat format)
{
  return vk_res_depth_format(format) ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
}

// The mirror offset of a level within ONE face - the cube/face part is added by
// vk_res_level_offset below it. Declared here because the two call each other.
static u32 vk_res_level_offset_1d(const struct vk_res_slot* slot, u32 level);

// The bytes per pixel a LockRect/LockRow hands the engine, per d3d9types.h - a packed 4-bit format is
// one byte, an eight-bit palette with an eight-bit alpha (A8P8) is two, and the fourcc YUV formats
// average two. A format not listed keeps the engine's usual 4, which the lock line shows openly.
u32 vk_res_bpp(u32 format)
{
  switch (format)
  {
  case D3DFMT_A8:
  case D3DFMT_L8:
  case D3DFMT_R3G3B2:
  case D3DFMT_A4L4:
  case D3DFMT_P8:
  case D3DFMT_CxV8U8:
  case D3DFMT_S8_LOCKABLE:
    return 1;
  case D3DFMT_R5G6B5:
  case D3DFMT_X1R5G5B5:
  case D3DFMT_A1R5G5B5:
  case D3DFMT_A4R4G4B4:
  case D3DFMT_A8R3G3B2:
  case D3DFMT_X4R4G4B4:
  case D3DFMT_A8P8:
  case D3DFMT_A8L8:
  case D3DFMT_V8U8:
  case D3DFMT_L6V5U5:
  case D3DFMT_L16:
  case D3DFMT_R16F:
  case D3DFMT_UYVY:
  case D3DFMT_YUY2:
  case D3DFMT_D15S1:
  case D3DFMT_D16:
  case D3DFMT_D16_LOCKABLE:
  case D3DFMT_INDEX16:
    return 2;
  case D3DFMT_R8G8B8:
    return 3;
  case D3DFMT_A8R8G8B8:
  case D3DFMT_X8R8G8B8:
  case D3DFMT_A2B10G10R10:
  case D3DFMT_A8B8G8R8:
  case D3DFMT_X8B8G8R8:
  case D3DFMT_R8G8_B8G8:
  case D3DFMT_G8R8_G8B8:
  case D3DFMT_A2R10G10B10:
  case D3DFMT_X8L8V8U8:
  case D3DFMT_Q8W8V8U8:
  case D3DFMT_V16U16:
  case D3DFMT_A2W10V10U10:
  case D3DFMT_G16R16:
  case D3DFMT_G16R16F:
  case D3DFMT_R32F:
  case D3DFMT_D24S8:
  case D3DFMT_D24X8:
  case D3DFMT_D24X4S4:
  case D3DFMT_D24FS8:
  case D3DFMT_D32:
  case D3DFMT_D32F_LOCKABLE:
  case D3DFMT_D32_LOCKABLE:
  case D3DFMT_INDEX32:
    return 4;
  case D3DFMT_A16B16G16R16:
  case D3DFMT_Q16W16V16U16:
  case D3DFMT_A16B16G16R16F:
  case D3DFMT_G32R32F:
    return 8;
  case D3DFMT_A32B32G32R32F:
    return 16;
  default:
    return 4; // the engine's usual one; the lock line names the format and pitch it answered with,
              // and a format with no VkFormat is refused before any of this is reached
  }
}

// A row of a locked rect or box in bytes. The compressed formats are BLOCKED: D3D9 rounds a DXT row
// up to whole 8- (DXT1) or 16-byte (DXT3/5) blocks, and the engine's own copy advances by that - so
// the mirror and the staging buffer both use the padded row, and the VkImage's extent stays the
// extent it was asked for. That is exactly what Vulkan's buffer-to-image copy wants: a row of
// whole blocks.
u32 vk_res_pitch(u32 format, u32 width)
{
  if (format == D3DFMT_DXT1)
  {
    return ((width + 3u) / 4u) * 8u;
  }
  if (format == D3DFMT_DXT3 || format == D3DFMT_DXT5 || format == D3DFMT_DXT2 || format == D3DFMT_DXT4)
  {
    return ((width + 3u) / 4u) * 16u;
  }
  return width * vk_res_bpp(format);
}

// Calculates the byte offset for a texel given a format, dimensions, and coordinates.
u32 vk_res_texel_offset(u32 format, u32 w, u32 h, u32 x, u32 y, u32 z)
{
  const u32 block = vk_res_compressed(format) ? 4u : 1u;

  return z * vk_res_level_bytes(format, w, h) + (y / block) * vk_res_pitch(format, w) +
         (x / block) * vk_res_pitch(format, block);
}

// Converts specific unorm formats to their srgb equivalents because the format needs to be adjusted for srgb color
// space.
VkFormat vk_res_srgb_twin(VkFormat format)
{
  switch (format)
  {
  case VK_FORMAT_B8G8R8A8_UNORM:
    return VK_FORMAT_B8G8R8A8_SRGB;
  case VK_FORMAT_R8G8B8A8_UNORM:
    return VK_FORMAT_R8G8B8A8_SRGB;
  case VK_FORMAT_BC1_RGB_UNORM_BLOCK:
    return VK_FORMAT_BC1_RGB_SRGB_BLOCK;
  case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
    return VK_FORMAT_BC1_RGBA_SRGB_BLOCK;
  case VK_FORMAT_BC2_UNORM_BLOCK:
    return VK_FORMAT_BC2_SRGB_BLOCK;
  case VK_FORMAT_BC3_UNORM_BLOCK:
    return VK_FORMAT_BC3_SRGB_BLOCK;
  default:
    return (VkFormat)0;
  }
}

// Maps different format types to component swizzling rules for rendering.
VkComponentMapping vk_res_swizzle(u32 format)
{
  VkComponentMapping m = { VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY,
                           VK_COMPONENT_SWIZZLE_IDENTITY };

  switch (format)
  {
  case D3DFMT_L8:
  case D3DFMT_L16:
    m.r = m.g = m.b = VK_COMPONENT_SWIZZLE_R;
    m.a = VK_COMPONENT_SWIZZLE_ONE;
    break;
  case D3DFMT_A8L8:
    m.r = m.g = m.b = VK_COMPONENT_SWIZZLE_R;
    m.a = VK_COMPONENT_SWIZZLE_G;
    break;
  case D3DFMT_A8:
    m.r = m.g = m.b = VK_COMPONENT_SWIZZLE_ZERO;
    m.a = VK_COMPONENT_SWIZZLE_R;
    break;
  case D3DFMT_X8R8G8B8:
  case D3DFMT_X8B8G8R8:
  case D3DFMT_X1R5G5B5:
    m.a = VK_COMPONENT_SWIZZLE_ONE;
    break;
  case D3DFMT_R16F:
  case D3DFMT_R32F:
    m.g = m.b = m.a = VK_COMPONENT_SWIZZLE_ONE;
    break;
  case D3DFMT_G16R16:
  case D3DFMT_G16R16F:
  case D3DFMT_G32R32F:
    m.b = m.a = VK_COMPONENT_SWIZZLE_ONE;
    break;
  default:
    break;
  }
  return m;
}

// One mip's edge: D3D9 never shifts a level below 1.
u32 vk_res_level_size(u32 edge, u32 level)
{
  u32 v = level < 32u ? edge >> level : 0u;

  return v ? v : 1u;
}

// The bytes one mip of an extent holds, block rows included.
u32 vk_res_level_bytes(u32 format, u32 w, u32 h)
{
  u32 rows = vk_res_compressed(format) ? (h + 3u) / 4u : h;

  return vk_res_pitch(format, w) * rows;
}

// The mip levels a texture has: D3D9's rule when the create call asked for 0 ("the whole chain").
u32 vk_res_level_count(u32 w, u32 h, u32 levels)
{
  u32 best = w > h ? w : h;
  u32 n = 1;

  if (levels)
  {
    return levels;
  }
  while (best > 1u)
  {
    best >>= 1;
    n++;
  }
  return n;
}

// The slices one mip has: 6 for a cube face chain, or the volume's depth at that level.
u32 vk_res_slices(u32 arraySize, u32 depth, u32 level)
{
  if (depth)
  {
    return vk_res_level_size(depth, level);
  }
  return arraySize ? arraySize : 1u;
}

// One level of the object as a LOCK hands it back: one slice for a 2D, cube or volume-texture lock
// (the LockRect / LockBox call fills one face's level, and the mirror lays a cube's faces out back to
// back), and every slice of the level for a VOLUME, whose LockBox hands the whole box. The bounds
// checks in vk_d3d9.c - "does this level fit in the buffer I handed out?" - read this number, so it
// has to be the bytes of the part the lock names, not of the whole object: with the slices folded in
// for a cube too, a lock of face 3 of a 16x16 cube was measured against six times its size and the
// check said "fits" while the copy ran past the end.
u32 vk_res_level_total(const struct vk_res_slot* slot, u32 level)
{
  u32 slices = slot->depth ? vk_res_slices(0u, slot->depth, level) : 1u;

  return vk_res_level_bytes(slot->format, vk_res_level_size(slot->w, level),
                            vk_res_level_size(slot->h, level)) * slices;
}

// Every slice of every level of the whole object: what Create* reserves and what the layer's counters
// add up. A cube's faces and a volume's slices are both inside it.
u32 vk_res_object_bytes(const struct vk_res_slot* slot)
{
  u32 level, total = 0;

  for (level = 0; level < slot->levels; level++)
  {
    total += vk_res_level_bytes(slot->format, vk_res_level_size(slot->w, level),
                                vk_res_level_size(slot->h, level)) *
             vk_res_slices(slot->arraySize, slot->depth, level);
  }
  return total;
}

// One face's whole mip chain: a cube's mirror holds its six faces back to back, each face carrying
// its own chain, which is what D3D9's LockRect(Face, Level, ...) layout is. A 2D texture or a volume
// has one face, so this is its mip total.
u32 vk_res_mip_stride(const struct vk_res_slot* slot)
{
  u32 total = 0;
  u32 i;

  for (i = 0; i < vk_res_level_count(slot->w, slot->h, slot->levels); i++)
  {
    total += vk_res_level_bytes(slot->format, vk_res_level_size(slot->w, i),
                               vk_res_level_size(slot->h, i));
  }
  return total;
}

// Returns the total number of bytes for a given resource slot.
u32 vk_res_mip_total(const struct vk_res_slot* slot)
{
  return vk_res_object_bytes(slot);
}

// Where a level starts in the mirror: every level of the chain laid out in order, never smeared, and
// for a cube behind `face` faces' worth of chains (a lock of face 3 level 0 must not land on the
// bytes of face 0 level 0 - that is what the run's six cube locks did to each other before the face
// was part of the address).
u32 vk_res_level_offset(const struct vk_res_slot* slot, u32 level, u32 face)
{
  u32 off = 0;

  if (slot->depth)
  {
    return face ? 0u : vk_res_level_offset_1d(slot, level);
  }
  if (face && slot->arraySize > 1u)
  {
    off = face * vk_res_mip_stride(slot);
  }
  return off + vk_res_level_offset_1d(slot, level);
}

// Calculates the starting offset for a given mipmap level within a resource slot.
static u32 vk_res_level_offset_1d(const struct vk_res_slot* slot, u32 level)
{
  u32 off = 0;
  u32 i;

  for (i = 0; i < level; i++)
  {
    off += vk_res_level_total(slot, i);
  }
  return off;
}

// Lower-case hex of the first `bytes` of a block of memory, into the caller's buffer: the gate's
// comparison is byte for byte, so the run has to print the bytes themselves, not a checksum of them.
u32 vk_res_hex(const void* src, u32 bytes, char* out, size_t outSize)
{
  static const char digits[] = "0123456789abcdef";
  const unsigned char* p = (const unsigned char*)src;
  size_t at = 0;
  u32 i;

  if (outSize)
  {
    out[0] = 0;
  }
  for (i = 0; i < bytes && at + 2 < outSize; i++)
  {
    out[at++] = digits[p[i] >> 4];
    out[at++] = digits[p[i] & 15u];
  }
  if (at < outSize)
  {
    out[at] = 0;
  }
  return i;
}

// ---- the layer ----

// Every Vulkan command this layer calls, named once, with the count of times it ran. The report line
// prints how many resolved, so a layer that "worked" without ever calling its driver is visible.
#define VK_RES_COMMAND_LIST(V) V(vkCreateBuffer) V(vkDestroyBuffer) V(vkGetBufferMemoryRequirements) \
  V(vkAllocateMemory) V(vkFreeMemory) V(vkBindBufferMemory) V(vkCreateImage) V(vkDestroyImage) \
  V(vkGetImageMemoryRequirements) V(vkBindImageMemory) V(vkMapMemory) V(vkUnmapMemory) \
  V(vkFlushMappedMemoryRanges) V(vkCreateCommandPool) V(vkDestroyCommandPool) \
  V(vkAllocateCommandBuffers) V(vkFreeCommandBuffers) V(vkBeginCommandBuffer) V(vkEndCommandBuffer) \
  V(vkResetCommandBuffer) \
  V(vkQueueSubmit) V(vkQueueWaitIdle) V(vkCmdCopyBuffer) V(vkCmdCopyBufferToImage) \
  V(vkCmdCopyImageToBuffer) V(vkCmdPipelineBarrier) V(vkGetDeviceQueue) \
  V(vkCmdDraw) V(vkCmdDispatch) V(vkCmdClearColorImage) \
  V(vkCreateFence) V(vkDestroyFence) V(vkWaitForFences) V(vkResetFences)

#define VK_RES_FIELD(V) PFN_##V V;

#define VK_RES_EPOCHS 3u

struct vk_up
{
  VkBuffer buffer;
  VkDeviceMemory memory;
  void* map;
  u32 bytes;           // 0 until the first upload makes the ring
  u32 used;            // ring bytes taken this epoch
  VkCommandBuffer cmd; // this epoch's copies; recording between the begin and the flush
  int recording;
  u32 copies;          // copies recorded since the last flush
  VkFence fence;       // signals that the queue has run past this epoch's batch
  int pending;         // submitted, and nobody has seen it complete yet
};

struct vk_dead
{
  VkImage image;
  VkBuffer buffer;
  VkDeviceMemory memory;
  u64 memAt, memSize;
  u64 serial; // the submission that was open when the engine let go of it
};

struct vk_res
{
  struct vk_pool memPool; // IW4x-32: the shared memory blocks
  void* lib;
  char libName[64];
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  // the instance-level queries, resolved against the instance (vkGetInstanceProcAddr answers NULL
  // for device commands asked about with no device, which is how this layer got fooled once)
  PFN_vkDestroyInstance vkDestroyInstance;
  PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices;
  PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties;
  PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties;
  PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties;
  PFN_vkEnumerateInstanceLayerProperties vkEnumerateInstanceLayerProperties;
  PFN_vkCreateDevice vkCreateDevice;
  PFN_vkDestroyDevice vkDestroyDevice;
  PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
  VkPhysicalDevice physical;
  VkDevice device;
  u32 queueFamily;
  VkQueue queue;
  VkPhysicalDeviceMemoryProperties memory;
  char deviceName[64];
  int deviceLocal; // this device offers a device-local heap (an iGPU may not)
  int hostCoherent;
  int surfaceExt; // IW4x-32 step 2: VK_KHR_surface + VK_KHR_win32_surface are ENABLED on the
                  // instance - src/vkwin_frame.c builds the game window's VkSurfaceKHR on it.
                  // 0 says the loader offered no pair, which is a line the frame says out loud.
  int precise;    // IW4x-32: occlusion queries count pixels, not just "any"
  int swapchain;  // IW4x-32 step 2: VK_KHR_swapchain is enabled on the logical device.
  int instance12;
  int api12;    // the device and the instance are Vulkan 1.2 or later
  float maxAniso, limitAniso; // what a sampler may ask for (0 = nothing), and the device's own limit
  u32 maxDim2D; // maxImageDimension2D / 3D: an extent past them is refused with a reason, not by a
  u32 maxDim3D; // vkCreateImage error the run would have to guess at

VK_RES_COMMAND_LIST(VK_RES_FIELD)
  u32 resolved; // entry points this layer actually got a pointer for
  u32 wanted;   // how many it asked for: the two numbers apart is a loader that answers nothing
  int validation; // a validation layer is installed, so a Vulkan misuse ends the run with a name
  u32 refusedCmd; // commands this layer refused to record (a broken argument, a bad region)

  VkCommandPool pool;
  VkCommandBuffer cmd;
  struct
  {
    VkBuffer buffer;
    VkDeviceMemory memory;
    void* map;
    u32 bytes;
  } arena;

  // IW4x-32 (task 1075): the upload batch. The engine's Unlock of a dynamic vertex/index buffer
  // used to be its own command buffer, its own submission and its own vkQueueWaitIdle - a GPU
  // round trip per Unlock, thousands a frame of a match, which is what held that match near 12
  // presents a second. The copies are recorded into ONE long-lived command buffer over a staging
  // ring now, and the whole batch is submitted once when the queue has to have the bytes: the
  // target layer flushes before its own submissions, a read-back flushes and waits, a Release
  // flushes and waits, and a ring wrap does. Three rules keep it honest without the per-Unlock
  // wait:
  //
  //   * an epoch's ring bytes are written once between flushes - every copy reads a span no later
  //     memcpy of the same epoch touches, so a submitted-but-unrun copy never sees a new Unlock's
  //     bytes as its own (the one-buffer reuse this replaced, and the reason the wait existed);
  //   * the batch submits ahead of whatever reads it on this queue, and the TRANSFER barrier
  //     recorded at the flush hands the writes over to the work that follows;
  //   * an epoch that reuses ring bytes waits for the batch reading them first (up_settled) - the
  //     old wait survives, once a ring instead of once an Unlock.
  //
  // IW4x-32: VK_RES_EPOCHS of them. Frames no longer wait for the queue at Present, so one ring
  // would make the first Unlock of every frame wait for the frame before it to finish.
  struct vk_up ups[VK_RES_EPOCHS];
  struct vk_up* up; // the epoch being recorded, or the last one that was
  u32 upAt;
  u64 upSerial;     // counts epochs: a slot remembers the epoch that last wrote it

  // IW4x-32: what the engine released while a command buffer that may name it is still recording or
  // in flight. The target layer says which submission is open and which are done (vk_res_collect).
  struct vk_dead* dead;
  u32 deadCount, deadCap;
  u64 openSerial; // 0 until the target layer submits: before that a Release waits and frees at once

  struct vk_res_counts counts;
  int ready; // the bring-up finished: a second thread that asks while another is inside vk_res_open
             // gets "not yet" (or the reason), never a device with half its commands resolved
};

static struct vk_res g_res;
static char g_resWhy[200];

// Vulkan is EXTERNALLY SYNCHRONIZED: the spec puts the threads on the caller, not on the driver.
// This run is not single-threaded, and three kinds of thread reach this layer -
//
//   * the one that walks the fastfiles and fills textures through LockRect / Lock,
//   * the render thread the client's own console names ("the renderer thread (thread N) allocates"),
//     whose Present prints the census and with it the read-backs of the objects the other thread has
//     just filled,
//   * Release, from wherever an object dies.
//
// All of them share ONE command buffer (res->cmd) and ONE staging buffer. That is not a theory
// here: the box run of 2026-11-15 died with DISPATCH c0000005 inside libvulkan_radeon.so's own
// barrier code (backtrace libvulkan_radeon.so+0xe4745 -> +0x11d1ff4 -> +0x19515d -> +0x194ab9 ->
// +0x19519f), and its innermost loader frame was transition_image - a census read-back on the
// present thread recording into the same command buffer the loading thread was recording into.
// So every Vulkan call this layer makes, and the staging bytes around it, happens under this lock.
//
// VK_RES_NO_LOCK=1 compiles the lock out. That build exists for one thing: the concurrency case in
// tests/test_vk_res_device.c has to go RED for it, or that case proves nothing about the lock.
#ifndef VK_RES_NO_LOCK
#define VK_RES_NO_LOCK 0
#endif

static pthread_mutex_t g_resLock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_resOpenLock = PTHREAD_MUTEX_INITIALIZER;
static u32 g_resBusy;       // calls inside the layer right now
static u32 g_resBusyTid;    // the thread that is inside
static u32 g_resCollisions; // a call that arrived while ANOTHER thread was inside: 0 with the lock
                            // (nobody can be inside twice), a number the lockless build shows
static u32 g_resTids[8];    // the threads this layer really served
static u32 g_resTidCount;
static u32 g_resCrossThread; // calls from any thread but the first one

// Returns the thread identifier of the calling thread as a 32-bit unsigned integer.
static u32 res_tid(void)
{
  return (u32)(uintptr_t)pthread_self(); // the low half: a witness inside one run, not an id that
}                                        // means anything across runs

// Checks if the current thread ID is already recorded and adds it if space permits or increments a counter if it's
// a new thread.
static void res_note_thread(void)
{
  u32 tid = res_tid(), i;

  for (i = 0; i < g_resTidCount; i++)
  {
    if (g_resTids[i] == tid)
    {
      break;
    }
  }
  if (i == g_resTidCount && g_resTidCount < (u32)(sizeof(g_resTids) / sizeof(g_resTids[0])))
  {
    g_resTids[g_resTidCount++] = tid;
  }
  if (g_resTidCount && g_resTids[0] != tid)
  {
    g_resCrossThread++;
  }
}

// IW4x-32: a VkQueue takes one caller at a time. The loading thread submits texture copies under this
// layer's lock and the render thread submits frames under the target's, so neither of those locks
// says it: this one does, innermost, around every submit, wait and present.
static pthread_mutex_t g_queueLock = PTHREAD_MUTEX_INITIALIZER;

// Locks a mutex to ensure exclusive access to a shared resource.
void vk_res_queue_lock(void)
{
  pthread_mutex_lock(&g_queueLock);
}

// Releases the mutex protecting the resource queue.
void vk_res_queue_unlock(void)
{
  pthread_mutex_unlock(&g_queueLock);
}

// Waits until the GPU queue has finished all its work.
void vk_res_queue_idle(struct vk_res* res)
{
  if (res && res->vkQueueWaitIdle && res->queue)
  {
    vk_res_queue_lock();
    res->vkQueueWaitIdle(res->queue);
    vk_res_queue_unlock();
  }
}

static volatile LONG g_imageEpoch; // see vk_res_image_epoch

u32 vk_res_image_epoch(void)
{
  return (u32)g_imageEpoch;
}

// Increments collision counters and marks the resource as busy, using a mutex if the resource is not in a no-lock
// state.
static void res_enter(void)
{
  if (VK_RES_NO_LOCK)
  {
    if (g_resBusy && g_resBusyTid != res_tid())
    {
      g_resCollisions++;
    }
    g_resBusy++;
    g_resBusyTid = res_tid();
    res_note_thread();
    return;
  }
  pthread_mutex_lock(&g_resLock);
  if (g_resBusy)
  {
    g_resCollisions++;
  }
  g_resBusy++;
  g_resBusyTid = res_tid();
  res_note_thread();
}

// Decrements a busy counter and saves thread and collision counts before releasing a mutex if necessary.
static void res_leave(void)
{
  if (g_resBusy)
  {
    g_resBusy--;
  }
  // the counters the run prints, kept with the calls rather than read off the globals at report
  // time: vk_res_counts() answers a copy, and a test that asks while a second thread is inside
  // still sees what that thread did
  g_res.counts.threads = g_resTidCount;
  g_res.counts.crossThread = g_resCrossThread;
  g_res.counts.collisions = g_resCollisions;
  if (!VK_RES_NO_LOCK)
  {
    pthread_mutex_unlock(&g_resLock);
  }
}

// The public entries below take the lock; the work lives in these, which never lock and never call
// each other (an upload and the read-back that follows it are separate submissions on purpose).
float vk_res_max_anisotropy(const struct vk_res* res)
{
  return res->maxAniso;
}

// Checks if the provided resource structure indicates the need for precise queries.
int vk_res_precise_queries(const struct vk_res* res)
{
  return res && res->precise;
}

// Sets up an image to support both its original and sRGB twin formats if the API supports it.
void vk_res_allow_srgb(const struct vk_res* res, VkImageCreateInfo* ici, VkImageFormatListCreateInfo* list,
                       VkFormat pair[2])
{
  pair[0] = ici->format;
  pair[1] = vk_res_srgb_twin(ici->format);
  if (!pair[1])
  {
    return;
  }
  ici->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
  if (res->api12) // core there; naming the two formats lets the driver keep the image compressed
  {
    memset(list, 0, sizeof(*list));
    list->sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
    list->viewFormatCount = 2u;
    list->pViewFormats = pair;
    list->pNext = ici->pNext;
    ici->pNext = list;
  }
}

static int res_make_image(struct vk_res* res, struct vk_res_slot* slot, u32 w, u32 h, u32 depth,
                          u32 levels, u32 arraySize, u32 d3d9format, VkFormat format,
                          VkImageUsageFlags usage, char* why, size_t whySize);
static int res_make_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 bytes, char* why,
                           size_t whySize);
static void res_destroy(struct vk_res* res, struct vk_res_slot* slot);
static int res_upload_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                             const void* src, char* why, size_t whySize);
static int res_readback(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice,
                        void* dst, u32 dstBytes, u32* got, char* why, size_t whySize);
static int res_readback_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                               void* dst, u32* got, char* why, size_t whySize);
static int res_test_unsafe(struct vk_res* res, struct vk_res_slot* slot, u32 level, const void* src,
                           u32 srcBytes, int skipGuard, int skipLayout, u32* regionBytesOut,
                           u32* needBytesOut);
static void barrier_copies(struct vk_res* res, VkCommandBuffer cmd); // IW4x-32 (task 1075): also
                                                                     // feeds the upload batch, which
                                                                     // sits above its definition

// Returns why the last resource call failed.
const char* vk_res_why(void)
{
  return g_resWhy;
}

// Formats and stores a variable-argument string into the global buffer g_resWhy.
static void say_why(const char* fmt, ...)
{
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(g_resWhy, sizeof(g_resWhy), fmt, ap);
  va_end(ap);
}

// The D3D9 row/mip geometry above decides the mirror's layout; the same numbers decide the staging
// buffer's region list. Block rounding for a compressed format, in blocks.
static u32 block_extent(u32 texels)
{
  return (texels + 3u) / 4u;
}

// ... and in texels: the extent an image (or a mip level of one) of a compressed format really has.
// Vulkan's own rule for a multi-texel block format (id0675) is blockSize * ceil(extent / blockSize /
// 2^level), which is this function applied to the level's D3D9 extent - so a DXT5 64x64 texture's
// level 5 is a 4x4 level holding the same 16 bytes D3D9 stores there, not a 2x2 one.
static u32 block_round(u32 texels)
{
  return block_extent(texels) * 4u;
}

// Selects the best memory type index based on specified bit requirements, avoidance, and desired properties.
static int memory_type(VkPhysicalDeviceMemoryProperties m, u32 bits, u32 want, u32 avoid,
                       u32* out)
{
  uint32_t i;
  int best = -1;

  for (i = 0; i < m.memoryTypeCount; i++)
  {
    u32 flags = m.memoryTypes[i].propertyFlags;

    if (!(bits & (1u << i)) || (flags & avoid) || (flags & want) != want)
    {
      continue;
    }
    if (best < 0 || (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
    {
      best = (int)i;
      if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
      {
        break;
      }
    }
  }
  if (best < 0)
  {
    return 0;
  }
  *out = (u32)best;
  return 1;
}

// Bring the device up. One attempt per run: a device that cannot come up says so once, and every
// resource after that is refused out loud (never mirrored and reported as if it were on the GPU).
static int vk_res_open(struct vk_res* res, char* why, size_t whySize)
{
  PFN_vkGetInstanceProcAddr gpa;
  VkApplicationInfo app;
  VkInstanceCreateInfo ici;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice phys[VK_RES_PHYS_MAX];
  VkPhysicalDeviceProperties props;
  VkDeviceQueueCreateFlags noFlags = 0;
  VkDeviceQueueCreateInfo qci;
  VkDeviceCreateInfo dci;
  VkResult r;
  uint32_t count = 0, i, chosen = 0;
  float priority = 1.0f;
  const char* devWant[8];
  u32 devWants = 0;
  const char* libName = getenv("IW4X_VULKAN_LIB");
  (void)whySize;
  (void)why; // IW4x-32: the reason goes out through say_why()/g_resWhy, this pair is the older spelling
  if (res->device)
  {
    return 1;
  }
  res->lib = dlopen(libName && *libName ? libName : "libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!res->lib)
  {
    say_why("no Vulkan loader (IW4X_VULKAN_LIB is %s): %s", libName ? libName : "unset", dlerror());
    return 0;
  }
  snprintf(res->libName, sizeof(res->libName), "%s", libName && *libName ? libName : "libvulkan.so.1");
  gpa = (PFN_vkGetInstanceProcAddr)dlsym(res->lib, "vkGetInstanceProcAddr");
  if (!gpa)
  {
    say_why("%s exports no vkGetInstanceProcAddr", res->libName);
    return 0;
  }
  res->gipa = gpa;

  memset(&app, 0, sizeof(app));
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "iw4x-native resources";
  app.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
  app.pEngineName = "IW4x-32";
  app.engineVersion = VK_MAKE_VERSION(1, 0, 0);
  app.apiVersion = VK_API_VERSION_1_0;
  {
    // IW4x-32: ray queries (vk_rtx.c) need 1.2; a 1.0 loader refuses any other number
    PFN_vkEnumerateInstanceVersion version = (PFN_vkEnumerateInstanceVersion)gpa(NULL, "vkEnumerateInstanceVersion");
    uint32_t v = 0;

    if (version && version(&v) == VK_SUCCESS && v >= VK_API_VERSION_1_2)
    {
      app.apiVersion = VK_API_VERSION_1_2;
      res->instance12 = 1;
    }
  }
  memset(&ici, 0, sizeof(ici));
  ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ici.pApplicationInfo = &app;
  // IW4x-32 step 2: the window half of this DLL (src/vkwin_frame.c) presents to the game's own
  // HWND, and a VkSurfaceKHR needs the surface pair on the INSTANCE. Ask what the loader offers
  // and enable the pair only when it is there: vkCreateInstance refuses an extension it never
  // offered, and a box without the pair must still get its resource device (a box with no
  // desktop, a loader built without the WSI) - the frame then says why it presents nothing.
  {
    PFN_vkEnumerateInstanceExtensionProperties listInst =
        (PFN_vkEnumerateInstanceExtensionProperties)gpa(NULL, "vkEnumerateInstanceExtensionProperties");

    if (listInst)
    {
      VkExtensionProperties instExt[64];
      uint32_t extCount = 0, extTake = 64u, haveSurface = 0, haveWin32 = 0, haveSpaces = 0;

      if (listInst(NULL, &extCount, NULL) == VK_SUCCESS && extCount)
      {
        if (extCount < extTake)
        {
          extTake = extCount;
        }
        VkResult ir = listInst(NULL, &extTake, instExt);

        if (ir == VK_SUCCESS || ir == VK_INCOMPLETE) // IW4x-32: a longer list still fills the first 64
        {
          uint32_t e;

          for (e = 0; e < extTake; e++)
          {
            if (!strcmp(instExt[e].extensionName, "VK_KHR_surface"))
            {
              haveSurface = 1;
            }
            else if (!strcmp(instExt[e].extensionName, "VK_KHR_win32_surface"))
            {
              haveWin32 = 1;
            }
            else if (!strcmp(instExt[e].extensionName, "VK_EXT_swapchain_colorspace"))
            {
              haveSpaces = 1; // IW4x-32: without it no driver lists an HDR format for a window
            }
          }
        }
      }
      if (haveSurface && haveWin32)
      {
        static const char* instWant[3] = {"VK_KHR_surface", "VK_KHR_win32_surface", "VK_EXT_swapchain_colorspace"};

        ici.enabledExtensionCount = haveSpaces ? 3u : 2u;
        ici.ppEnabledExtensionNames = instWant;
        res->surfaceExt = 1;
      }
    }
  }
  {
    PFN_vkCreateInstance createInstance = (PFN_vkCreateInstance)gpa(NULL, "vkCreateInstance");

    if (!createInstance)
    {
      say_why("%s answers no vkCreateInstance", res->libName);
      return 0;
    }
    r = createInstance(&ici, VK_NULL_HANDLE, &instance);
  }
  if (r != VK_SUCCESS || !instance)
  {
    say_why("vkCreateInstance answered %d", (int)r);
    return 0;
  }
  res->instance = instance;
  res->vkDestroyInstance = (PFN_vkDestroyInstance)gpa(instance, "vkDestroyInstance");

  res->vkEnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices)gpa(instance, "vkEnumeratePhysicalDevices");
  if (!res->vkEnumeratePhysicalDevices)
  {
    say_why("this Vulkan loader answers no vkEnumeratePhysicalDevices");
    return 0;
  }
  res->vkEnumeratePhysicalDevices(instance, &count, NULL);
  if (!count || count > VK_RES_PHYS_MAX)
  {
    count = count ? VK_RES_PHYS_MAX : 1u;
  }
  if (res->vkEnumeratePhysicalDevices(instance, &count, phys) != VK_SUCCESS || !count)
  {
    say_why("vkEnumeratePhysicalDevices brought no device");
    return 0;
  }
  res->vkGetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties)gpa(instance, "vkGetPhysicalDeviceProperties");
  res->vkGetPhysicalDeviceMemoryProperties =
      (PFN_vkGetPhysicalDeviceMemoryProperties)gpa(instance, "vkGetPhysicalDeviceMemoryProperties");
  res->vkGetPhysicalDeviceQueueFamilyProperties =
      (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gpa(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
  if (!res->vkGetPhysicalDeviceProperties || !res->vkGetPhysicalDeviceMemoryProperties)
  {
    say_why("the loader answers no physical-device query");
    return 0;
  }
  // Prefer the discrete GPU, the way the adapter probe does: the front end's textures belong on the
  // card the run draws on.
  // IW4x-32 (2026-12-13, task 1088): IW4X32_VK_DEVICE names a device by a substring of its name
  // ("llvmpipe", "RADV", ...) and wins when something matches - the probe lever for displays whose
  // GPU WSI cannot carry a frame (a software X server without DRI3 kills the hardware present after
  // the first one, so a run that must draw there may have to draw on the software device).
  // A name nothing matches says so and keeps the default; unset is the ordinary case.
  chosen = 0;
  res->physical = phys[0];
  {
    const char* want = getenv("IW4X32_VK_DEVICE");
    int byName = 0;

    if (want && *want)
    {
      for (i = 0; i < count; i++)
      {
        res->vkGetPhysicalDeviceProperties(phys[i], &props);
        if (strstr(props.deviceName, want))
        {
          chosen = i;
          res->physical = phys[i];
          byName = 1;
          break;
        }
      }
    }
    if (!byName)
    {
      for (i = 0; i < count; i++)
      {
        res->vkGetPhysicalDeviceProperties(phys[i], &props);
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
        {
          chosen = i;
          res->physical = phys[i];
          break;
        }
      }
    }
    res->vkGetPhysicalDeviceProperties(res->physical, &props);
    if (want && *want)
    {
      say_why("IW4X32_VK_DEVICE \"%s\": %s", want, byName ? props.deviceName : "no device matched, kept the default");
    }
  }
  snprintf(res->deviceName, sizeof(res->deviceName), "%.63s", props.deviceName);
  res->api12 = res->instance12 && props.apiVersion >= VK_API_VERSION_1_2;
  res->limitAniso = props.limits.maxSamplerAnisotropy;
  res->maxDim2D = props.limits.maxImageDimension2D;
  res->maxDim3D = props.limits.maxImageDimension3D;
  res->vkGetPhysicalDeviceMemoryProperties(res->physical, &res->memory);
  res->vkEnumerateInstanceLayerProperties =
      (PFN_vkEnumerateInstanceLayerProperties)gpa(instance, "vkEnumerateInstanceLayerProperties");
  res->vkCreateDevice = (PFN_vkCreateDevice)gpa(instance, "vkCreateDevice");
  if (!res->vkCreateDevice)
  {
    say_why("the loader answers no vkCreateDevice");
    return 0;
  }
  // The queue: any family that can transfer (a graphics family always can).
  res->queueFamily = 0xFFFFFFFFu;
  {
    PFN_vkGetPhysicalDeviceQueueFamilyProperties families =
        res->vkGetPhysicalDeviceQueueFamilyProperties;
    VkQueueFamilyProperties fq[VK_RES_PHYS_MAX];
    uint32_t qCount = 0;

    if (!families)
    {
      say_why("the loader answers no queue-family query");
      return 0;
    }
    families(res->physical, &qCount, NULL);
    if (qCount > VK_RES_PHYS_MAX)
    {
      qCount = VK_RES_PHYS_MAX;
    }
    if (qCount)
    {
      uint32_t take = qCount;

      families(res->physical, &take, fq);
      qCount = take;
      for (i = 0; i < qCount; i++)
      {
        if (fq[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT))
        {
          res->queueFamily = i;
          break;
        }
      }
    }
  }
  if (res->queueFamily == 0xFFFFFFFFu)
  {
    say_why("this device offers no queue that can copy");
    return 0;
  }
  memset(&qci, 0, sizeof(qci));
  qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  qci.queueFamilyIndex = res->queueFamily;
  qci.queueCount = 1;
  qci.pQueuePriorities = &priority;
  qci.flags = noFlags;
  memset(&dci, 0, sizeof(dci));
  dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  // IW4x-32 step 2: the swap chain of vkwin_frame.c needs VK_KHR_swapchain ON THIS DEVICE - the
  // same ask-before-enable rule as the instance pair, for the same reason.
  {
    PFN_vkEnumerateDeviceExtensionProperties listDev =
        (PFN_vkEnumerateDeviceExtensionProperties)gpa(instance, "vkEnumerateDeviceExtensionProperties");

    // IW4x-32 (2026-12-12, box run live5): the whole list, on the heap. RADV on the RX 570 lists more
    // than 128 device extensions; with a 128-entry buffer the second call answered VK_INCOMPLETE, the
    // `== VK_SUCCESS` test skipped the list, and the device came up without VK_KHR_swapchain - so every
    // present refused ("created without VK_KHR_swapchain") and no frame ever reached the window.
    // VK_INCOMPLETE still fills what fits, so it is read too.
    uint32_t extCount = 0, extSeen = 0, e;
    VkResult lr = VK_ERROR_INITIALIZATION_FAILED;

    if (listDev && listDev(res->physical, NULL, &extCount, NULL) == VK_SUCCESS && extCount)
    {
      VkExtensionProperties* devExt = (VkExtensionProperties*)calloc(extCount, sizeof(*devExt));

      if (devExt)
      {
        extSeen = extCount;
        lr = listDev(res->physical, NULL, &extSeen, devExt);
        if (lr == VK_SUCCESS || lr == VK_INCOMPLETE)
        {
          for (e = 0; e < extSeen; e++)
          {
            if (!strcmp(devExt[e].extensionName, "VK_KHR_swapchain"))
            {
              devWant[devWants++] = "VK_KHR_swapchain";
              dci.enabledExtensionCount = devWants;
              dci.ppEnabledExtensionNames = devWant;
              res->swapchain = 1;
              break;
            }
          }
          for (e = 0; res->swapchain && e < extSeen; e++)
          {
            if (!strcmp(devExt[e].extensionName, "VK_EXT_hdr_metadata")) // IW4x-32: tells the screen our peak
            {
              devWant[devWants++] = "VK_EXT_hdr_metadata";
              dci.enabledExtensionCount = devWants;
              break;
            }
          }
        }
        free(devExt);
      }
    }
    printf("vkdev res device extensions listed %u read %u (%d): VK_KHR_swapchain %s\n", extCount, extSeen, (int)lr,
           res->swapchain ? "enabled" : "NOT listed");
    fflush(stdout);
  }
  {
    VkDeviceCreateInfo plain = dci;
    PFN_vkGetPhysicalDeviceFeatures features =
        (PFN_vkGetPhysicalDeviceFeatures)gpa(instance, "vkGetPhysicalDeviceFeatures");
    VkPhysicalDeviceFeatures can, use;
    int rays;

    memset(&can, 0, sizeof(can));
    memset(&use, 0, sizeof(use));
    if (features)
    {
      features(res->physical, &can);
    }
    use.samplerAnisotropy = can.samplerAnisotropy;
    use.textureCompressionBC = can.textureCompressionBC;
    use.fillModeNonSolid = can.fillModeNonSolid;
    use.occlusionQueryPrecise = can.occlusionQueryPrecise;
    res->precise = can.occlusionQueryPrecise ? 1 : 0;
    res->maxAniso = can.samplerAnisotropy ? res->limitAniso : 0.0f;
    dci.pEnabledFeatures = plain.pEnabledFeatures = &use;
    rays = vk_rtx_device_ask(gpa, instance, res->physical, &use, &dci, devWant, &devWants);

    r = res->vkCreateDevice(res->physical, &dci, VK_NULL_HANDLE, &res->device);
    if (r != VK_SUCCESS && rays) // the driver offered them and refused them: a device without is still one
    {
      printf("vkdev rt: off, vkCreateDevice answered %d with ray queries\n", (int)r);
      rays = 0;
      r = res->vkCreateDevice(res->physical, &plain, VK_NULL_HANDLE, &res->device);
    }
    vk_rtx_device_opened(r == VK_SUCCESS && rays);
  }
  if (r != VK_SUCCESS || !res->device)
  {
    say_why("vkCreateDevice answered %d", (int)r);
    return 0;
  }
  // The device commands come from vkGetDeviceProcAddr, asked about WITH the device: the instance-level
  // query answers NULL for most of them (that is how an earlier probe came to think this loader
  // exported no device commands at all).
  res->vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)res->gipa(res->instance, "vkGetDeviceProcAddr");
  if (!res->vkGetDeviceProcAddr)
  {
    say_why("this Vulkan loader answers no vkGetDeviceProcAddr");
    return 0;
  }
  res->vkGetDeviceQueue = (PFN_vkGetDeviceQueue)res->vkGetDeviceProcAddr(res->device, "vkGetDeviceQueue");
  if (!res->vkGetDeviceQueue)
  {
    say_why("the loader answers no vkGetDeviceQueue");
    return 0;
  }
  res->vkGetDeviceQueue(res->device, res->queueFamily, 0, &res->queue);

  // The device commands, resolved against the device (vkGetInstanceProcAddr answers NULL for device
  // commands asked about with no device).
#define VK_RES_RESOLVE(V)                                                                       \
  res->V = (PFN_##V)res->vkGetDeviceProcAddr(res->device, #V);                                  \
  res->wanted++;                                                                                \
  if (res->V)                                                                                   \
  {                                                                                             \
    res->resolved++;                                                                            \
  }
  VK_RES_COMMAND_LIST(VK_RES_RESOLVE)
#undef VK_RES_RESOLVE
  if (res->resolved != res->wanted)
  {
    say_why("this Vulkan loader answers %u of the %u commands the resource layer needs",
            res->resolved, res->wanted);
    return 0;
  }
  // What watches this run? A validation layer names a Vulkan misuse out loud; without one a wrong
  // argument comes back as wrong bytes (or as a lost device) and the gate could read "perfect" off a
  // broken upload. This box may not have one installed, and refusing the device over it would refuse
  // every texture in the run, so the layer counts what it can see, says which of them watches, and
  // checks its own arguments instead: an extent of 0, a mip level the chain does not have, a region
  // past an image or a buffer, a depth format asked for without the depth-attachment usage, an image
  // over this device's extent. Every one of those answers `refused` with the reason in the log.
  {
    u32 n = 0;

    count = 0;
    if (res->vkEnumerateInstanceLayerProperties)
    {
      res->vkEnumerateInstanceLayerProperties(&count, NULL);
    }
    if (count)
    {
      VkLayerProperties lp[32];
      uint32_t take = count > 32u ? 32u : count;

      res->vkEnumerateInstanceLayerProperties(&take, lp);
      for (i = 0; i < take; i++)
      {
        n++;
        if (!strcmp(lp[i].layerName, "VK_LAYER_KHRONOS_validation"))
        {
          res->validation = 1;
        }
      }
    }
    if (!res->validation)
    {
      printf("vkdev res guard no validation layer on this box (%u layer(s) listed): this layer checks "
             "its own arguments and refuses what it cannot do, it does not trust a validator\n", n);
      fflush(stdout);
    }
  }
  res->deviceLocal = 0;
  res->hostCoherent = 0;
  for (i = 0; i < res->memory.memoryTypeCount; i++)
  {
    u32 flags = res->memory.memoryTypes[i].propertyFlags;

    if (flags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
    {
      res->deviceLocal = 1;
    }
    if ((flags & (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
        (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
    {
      res->hostCoherent = 1;
    }
  }
  if (!res->hostCoherent)
  {
    say_why("this device has no host-visible coherent memory to stage through");
    return 0;
  }
  {
    VkCommandPoolCreateInfo pci;

    memset(&pci, 0, sizeof(pci));
    pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = res->queueFamily;
    if (res->vkCreateCommandPool(res->device, &pci, VK_NULL_HANDLE, &res->pool) != VK_SUCCESS)
    {
      say_why("vkCreateCommandPool failed");
      return 0;
    }
  }
  // IW4x-32 (task 1075): the upload batch's fence. The batch's wait is what replaces the per-Unlock
  // vkQueueWaitIdle, so a device without a fence gets a refusal HERE, at the bring-up, named - not
  // a layer that silently never waits for its ring.
  {
    VkFenceCreateInfo fci;

    memset(&fci, 0, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    res->up = &res->ups[0];
    for (u32 e = 0; e < VK_RES_EPOCHS; e++)
    {
      if (res->vkCreateFence(res->device, &fci, VK_NULL_HANDLE, &res->ups[e].fence) == VK_SUCCESS)
      {
        continue;
      }
      res->ups[e].fence = VK_NULL_HANDLE;
      say_why("vkCreateFence for the upload batch failed");
      return 0;
    }
  }
  printf("vkdev res device \"%s\" physical %u of %u instance ours queue %u types %u device_local %d "
         "staging coherent 1 maxdim %u/%u commands %u/%u upload batch ring %u..%u one submit an epoch\n",
         res->deviceName, chosen, count, res->queueFamily, res->memory.memoryTypeCount,
         res->deviceLocal, res->maxDim2D, res->maxDim3D, res->resolved, res->wanted,
         (u32)VK_RES_RING_MIN, (u32)VK_RES_RING_MAX);
  fflush(stdout);
  return 1;
}

// The layer, only if it is already up. A Release frees what an object holds; it must never be the
// reason a device gets created.
// IW4x-32 5.1c: the pipeline layer's handles. vk_draw.c builds VkShaderModules and VkPipelines on
// this same logical device; it never destroys it, never records into this layer's command buffer and
// never touches the staging arena. res_enter()/res_leave() is the reason it may read the fields at
// all: a pipeline call that arrived while a resource upload was inside would otherwise see a device
// whose entry points are only half resolved.
VkDevice vk_res_device_handle(struct vk_res* res)
{
  VkDevice d;

  res_enter();
  d = res ? res->device : VK_NULL_HANDLE;
  res_leave();
  return d;
}

// Retrieves the physical device handle from the provided structure, returning VK_NULL_HANDLE if the structure is
// null.
VkPhysicalDevice vk_res_physical_handle(struct vk_res* res)
{
  VkPhysicalDevice p;

  res_enter();
  p = res ? res->physical : VK_NULL_HANDLE;
  res_leave();
  return p;
}

// Retrieves the device procedure address function pointer from the provided resource structure.
PFN_vkGetDeviceProcAddr vk_res_device_proc_addr(struct vk_res* res)
{
  PFN_vkGetDeviceProcAddr f;

  res_enter();
  f = res ? res->vkGetDeviceProcAddr : NULL;
  res_leave();
  return f;
}

// IW4x-32 step 2: the window half asks the same three questions of the INSTANCE. vkwin_frame.c
// resolves its surface / swap chain entry points the way vk_target.c resolves its commands - by
// name, against the handle that exports them - and vkGetInstanceProcAddr is that door.
VkInstance vk_res_instance_handle(struct vk_res* res)
{
  VkInstance i;

  res_enter();
  i = res ? res->instance : VK_NULL_HANDLE;
  res_leave();
  return i;
}

// Retrieves the vkGetInstanceProcAddr function pointer from the provided vk_res structure.
PFN_vkGetInstanceProcAddr vk_res_instance_proc_addr(struct vk_res* res)
{
  PFN_vkGetInstanceProcAddr f;

  res_enter();
  f = res ? res->gipa : NULL;
  res_leave();
  return f;
}

// 1 when this instance carries VK_KHR_surface + VK_KHR_win32_surface, and 1 when this device was
// created with VK_KHR_swapchain. The frame refuses with these names rather than with a
// vkCreateSwapchainKHR error code it would have to guess at.
int vk_res_surface_ext(struct vk_res* res)
{
  int v;

  res_enter();
  v = res ? res->surfaceExt : 0;
  res_leave();
  return v;
}

// Checks if the swapchain is enabled for the given resource structure.
int vk_res_swapchain_enabled(struct vk_res* res)
{
  int v;

  res_enter();
  v = res ? res->swapchain : 0;
  res_leave();
  return v;
}

// Retrieves format properties for a given format using a function pointer obtained from the instance.
int vk_res_format_properties(struct vk_res* res, VkFormat format, VkFormatProperties* out)
{
  PFN_vkGetPhysicalDeviceFormatProperties f;
  VkPhysicalDevice phys;
  VkInstance inst;
  PFN_vkGetInstanceProcAddr gipa;

  if (!res || !out)
  {
    return 0;
  }
  res_enter();
  phys = res->physical;
  inst = res->instance;
  gipa = res->gipa;
  res_leave();
  f = gipa ? (PFN_vkGetPhysicalDeviceFormatProperties)gipa(inst, "vkGetPhysicalDeviceFormatProperties") : NULL;
  if (!f || !phys)
  {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  f(phys, format, out);
  return 1;
}

// 5.1d: the target layer submits on THIS queue. One queue family is what the device was created
// with, so a render pass and a swapchain present share it; nothing here picks a second one.
VkQueue vk_res_queue_handle(struct vk_res* res)
{
  VkQueue q;

  res_enter();
  q = res ? res->queue : VK_NULL_HANDLE;
  res_leave();
  return q;
}

// Retrieves the queue family index stored within the provided resource structure.
u32 vk_res_queue_family(struct vk_res* res)
{
  u32 f;

  res_enter();
  f = res ? res->queueFamily : 0;
  res_leave();
  return f;
}

// The layout an image's bytes are REALLY in is this layer's record, and the target layer is the one
// that moves it: the barrier belongs in the frame's command buffer, not in a one-shot copy of this
// layer's. So the target records the barrier and announces the change here. A record left behind is
// how a later upload starts from a layout the image is not in - the class of mistake the box run of
// 2026-11-15 died inside the driver's own barrier code for.
void vk_res_note_layout(struct vk_res* res, struct vk_res_slot* slot, VkImageLayout to)
{
  if (!res || !slot || !slot->isImage || !slot->image)
  {
    return;
  }
  res_enter();
  InterlockedIncrement(&g_imageEpoch);
  slot->layout = to;
  res_leave();
}

// The same memory-type choice the layer makes for its own objects, offered to the target layer so a
// render target gets device-local memory where the heap has it and a working type where it does not
// (an iGPU without a device-local heap is the case this exists for).
int vk_res_pick_memory(struct vk_res* res, const VkMemoryRequirements* req,
                       VkMemoryPropertyFlags want, u32* typeOut)
{
  VkPhysicalDeviceMemoryProperties m;
  int ok;

  if (!res || !req || !typeOut)
  {
    return 0;
  }
  res_enter();
  m = res->memory;
  res_leave();
  ok = memory_type(m, req->memoryTypeBits, want, 0, typeOut);
  return ok;
}

// Retrieves a pointer to the existing resource structure using a mutex lock.
struct vk_res* vk_res_existing(void)
{
  struct vk_res* r;

  pthread_mutex_lock(&g_resOpenLock);
  r = g_res.ready ? &g_res : NULL;
  pthread_mutex_unlock(&g_resOpenLock);
  return r;
}

// The one bring-up. The engine's first CreateTexture and the census's first read-back can ask on two
// threads at once, so the open happens under its own lock and `ready` says it is finished: a device
// with half its entry points resolved is the sort of thing a driver then faults on.
struct vk_res* vk_res_get(void)
{
  struct vk_res* r;

  pthread_mutex_lock(&g_resOpenLock);
  if (g_res.ready)
  {
    r = &g_res;
  }
  else if (g_resWhy[0])
  {
    r = NULL; // already refused once: the reason stays the reason
  }
  else if (!vk_res_open(&g_res, g_resWhy, sizeof(g_resWhy)))
  {
    printf("vkdev res layer refused: %s\n", g_resWhy);
    fflush(stdout);
    r = NULL;
  }
  else
  {
    g_res.ready = 1;
    r = &g_res;
  }
  pthread_mutex_unlock(&g_resOpenLock);
  return r;
}

// ---- the staging buffer ----

// Resizes or creates a staging buffer if the requested size exceeds the current arena capacity.
static int arena_grow(struct vk_res* res, u32 need, char* why, size_t whySize)
{
  u32 size = VK_RES_ARENA_MIN;
  VkBufferCreateInfo bci;
  VkMemoryAllocateInfo mai;
  VkMemoryRequirements req;

  while (size < need && size < VK_RES_ARENA_MAX)
  {
    size *= 2u;
  }
  if (size < need)
  {
    snprintf(why, whySize, "a staging buffer of %u bytes will not fit (ceiling %u)", need,
             VK_RES_ARENA_MAX);
    return 0;
  }
  if (res->arena.buffer && res->arena.bytes >= need)
  {
    return 1;
  }
  if (res->arena.buffer)
  {
    res->vkDestroyBuffer(res->device, res->arena.buffer, VK_NULL_HANDLE);
    res->vkFreeMemory(res->device, res->arena.memory, VK_NULL_HANDLE);
    res->arena.buffer = VK_NULL_HANDLE;
    res->arena.memory = VK_NULL_HANDLE;
    res->arena.map = NULL;
  }
  memset(&bci, 0, sizeof(bci));
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = size;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (res->vkCreateBuffer(res->device, &bci, VK_NULL_HANDLE, &res->arena.buffer) != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkCreateBuffer(%u) failed", size);
    return 0;
  }
  res->vkGetBufferMemoryRequirements(res->device, res->arena.buffer, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  if (!memory_type(res->memory, req.memoryTypeBits,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0,
                   &mai.memoryTypeIndex))
  {
    res->vkDestroyBuffer(res->device, res->arena.buffer, VK_NULL_HANDLE);
    res->arena.buffer = VK_NULL_HANDLE;
    snprintf(why, whySize, "no host-visible memory type for the staging buffer");
    return 0;
  }
  if (res->vkAllocateMemory(res->device, &mai, VK_NULL_HANDLE, &res->arena.memory) != VK_SUCCESS)
  {
    res->vkDestroyBuffer(res->device, res->arena.buffer, VK_NULL_HANDLE);
    res->arena.buffer = VK_NULL_HANDLE;
    snprintf(why, whySize, "vkAllocateMemory(%u) failed", size);
    return 0;
  }
  res->vkBindBufferMemory(res->device, res->arena.buffer, res->arena.memory, 0);
  if (res->vkMapMemory(res->device, res->arena.memory, 0, size, 0, &res->arena.map) != VK_SUCCESS)
  {
    res->vkDestroyBuffer(res->device, res->arena.buffer, VK_NULL_HANDLE);
    res->arena.buffer = VK_NULL_HANDLE;
    res->arena.map = NULL;
    snprintf(why, whySize, "vkMapMemory of the staging buffer failed");
    return 0;
  }
  res->arena.bytes = size;
  res->counts.arenaBytes = size;
  return 1;
}

// ---- the upload batch (IW4x-32 task 1075) ----

// The batch's submitted copies seen complete, blocking. This is the old per-Unlock queue wait
// surviving once a ring epoch: the bytes the epoch about to begin is going to write are the ones
// that batch is still reading.
static int up_settle(struct vk_res* res, struct vk_up* up, char* why, size_t whySize)
{
  if (!up->pending)
  {
    return 1;
  }
  if (!up->fence || !res->vkWaitForFences || !res->vkResetFences)
  {
    snprintf(why, whySize, "the upload batch has no fence to wait on");
    return 0;
  }
  {
    const u64 from = vk_target_now_us();
    const VkResult r = res->vkWaitForFences(res->device, 1, &up->fence, VK_TRUE, UINT64_MAX);

    res->counts.upWaitUs += vk_target_now_us() - from;
    if (r != VK_SUCCESS)
    {
      snprintf(why, whySize, "the upload batch's fence did not signal");
      return 0;
    }
  }
  res->vkResetFences(res->device, 1, &up->fence);
  up->pending = 0;
  return 1;
}

// Iterates through all epochs, calling up_settle for each one to settle the resource state.
static int up_settled(struct vk_res* res, char* why, size_t whySize) // every epoch
{
  u32 i;

  for (i = 0; i < VK_RES_EPOCHS; i++)
  {
    if (!up_settle(res, &res->ups[i], why, whySize))
    {
      return 0;
    }
  }
  return 1;
}

// Make the ring exist, at least `need` bytes. Growing it waits its own batch first: a VkBuffer the
// queue is reading is not a buffer this layer destroys.
static int up_ensure(struct vk_res* res, u32 need, char* why, size_t whySize)
{
  VkBufferCreateInfo bci;
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;

  if (res->up->buffer && res->up->bytes >= need)
  {
    return 1;
  }
  if (!up_settle(res, res->up, why, whySize))
  {
    return 0;
  }
  if (res->up->buffer)
  {
    res->vkDestroyBuffer(res->device, res->up->buffer, VK_NULL_HANDLE);
    res->vkFreeMemory(res->device, res->up->memory, VK_NULL_HANDLE);
    res->up->buffer = VK_NULL_HANDLE;
    res->up->memory = VK_NULL_HANDLE;
    res->up->map = NULL;
    res->up->bytes = 0;
    res->up->used = 0;
  }
  memset(&bci, 0, sizeof(bci));
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = need;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  if (res->vkCreateBuffer(res->device, &bci, VK_NULL_HANDLE, &res->up->buffer) != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkCreateBuffer(%u) for the staging ring failed", need);
    return 0;
  }
  res->vkGetBufferMemoryRequirements(res->device, res->up->buffer, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  // memory_type, not vk_res_pick_memory: every caller holds the layer's lock, which that one takes
  // again - the first buffer upload then waited for itself and the game never drew a frame.
  if (!memory_type(res->memory, req.memoryTypeBits,
                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0,
                   &mai.memoryTypeIndex))
  {
    res->vkDestroyBuffer(res->device, res->up->buffer, VK_NULL_HANDLE);
    res->up->buffer = VK_NULL_HANDLE;
    snprintf(why, whySize, "no host-visible memory type for the staging ring");
    return 0;
  }
  if (res->vkAllocateMemory(res->device, &mai, VK_NULL_HANDLE, &res->up->memory) != VK_SUCCESS)
  {
    res->vkDestroyBuffer(res->device, res->up->buffer, VK_NULL_HANDLE);
    res->up->buffer = VK_NULL_HANDLE;
    snprintf(why, whySize, "vkAllocateMemory(%u) for the staging ring failed", need);
    return 0;
  }
  res->vkBindBufferMemory(res->device, res->up->buffer, res->up->memory, 0);
  if (res->vkMapMemory(res->device, res->up->memory, 0, need, 0, &res->up->map) != VK_SUCCESS)
  {
    res->vkDestroyBuffer(res->device, res->up->buffer, VK_NULL_HANDLE);
    res->vkFreeMemory(res->device, res->up->memory, VK_NULL_HANDLE);
    res->up->buffer = VK_NULL_HANDLE;
    res->up->memory = VK_NULL_HANDLE;
    res->up->map = NULL;
    snprintf(why, whySize, "vkMapMemory of the staging ring failed");
    return 0;
  }
  res->up->bytes = need;
  res->up->used = 0;
  return 1;
}

// End the epoch's recording, put its barrier on the front of what follows, and submit the batch as
// one. `wait` stands for the paths that read the result themselves (a read-back, a Release);
// everyone else takes the queue's own ordering and does not stop the CPU.
static int up_flush(struct vk_res* res, int wait, char* why, size_t whySize)
{
  VkMemoryBarrier b;
  VkSubmitInfo si;
  VkResult r;

  if (res->up->recording)
  {
    if (res->up->copies)
    {
      // The device-wide TRANSFER hand-off, recorded as the batch's last command: the draws of the
      // frame submitted after this line read these bytes as vertices and indices, and this is the
      // dependency that says "the copies landed". Its stage masks name the reader too, so the
      // driver is not asked to stop the world for a barrier that only feeds vertex fetch.
      memset(&b, 0, sizeof(b));
      b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
      b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT |
                        VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT |
                        VK_ACCESS_UNIFORM_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
      res->vkCmdPipelineBarrier(res->up->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, NULL, 0, NULL);
    }
    r = res->vkEndCommandBuffer(res->up->cmd);
    res->up->recording = 0;
    if (r != VK_SUCCESS)
    {
      snprintf(why, whySize, "vkEndCommandBuffer answered %d for the upload batch", (int)r);
      res->up->used = 0;
      res->up->copies = 0;
      return 0;
    }
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &res->up->cmd;
    vk_res_queue_lock();
    r = res->vkQueueSubmit(res->queue, 1, &si, res->up->fence);
    vk_res_queue_unlock();
    if (r != VK_SUCCESS)
    {
      snprintf(why, whySize, "vkQueueSubmit answered %d for the upload batch", (int)r);
      res->up->used = 0;
      res->up->copies = 0;
      return 0;
    }
    res->up->pending = 1;
    res->counts.upFlushes++;
  }
  res->up->used = 0;
  res->up->copies = 0;
  if (wait && !up_settled(res, why, whySize))
  {
    return 0;
  }
  return 1;
}

// A dynamic-buffer upload into the batch: the bytes at the ring's write cursor, the copy recorded
// against them, the epoch moved on. Wrap = flush + wait (the batch ahead is still reading), and the
// peak of an epoch grows the ring so the next one wraps later.
static int up_begin(struct vk_res* res, u32 need, char* why, size_t whySize)
{
  VkCommandBufferAllocateInfo cai;
  VkCommandBufferBeginInfo bi;
  VkMemoryBarrier b;

  res->upAt = (res->upAt + 1u) % VK_RES_EPOCHS;
  res->up = &res->ups[res->upAt];
  if (!up_settle(res, res->up, why, whySize)) // ring bytes: the batch that reads them has to be done
  {
    return 0;
  }
  if (!up_ensure(res, need < VK_RES_RING_MIN ? VK_RES_RING_MIN : need, why, whySize))
  {
    return 0;
  }
  if (!res->up->cmd)
  {
    memset(&cai, 0, sizeof(cai));
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = res->pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (res->vkAllocateCommandBuffers(res->device, &cai, &res->up->cmd) != VK_SUCCESS)
    {
      res->up->cmd = VK_NULL_HANDLE;
      snprintf(why, whySize, "no command buffer for the upload batch");
      return 0;
    }
  }
  else
  {
    res->vkResetCommandBuffer(res->up->cmd, 0);
  }
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (res->vkBeginCommandBuffer(res->up->cmd, &bi) != VK_SUCCESS)
  {
    snprintf(why, whySize, "the upload batch's command buffer refused to record");
    return 0;
  }
  // IW4x-32: the frames before this one may still be reading the bytes this batch overwrites (they
  // are no longer waited for), so the copies start after everything already on the queue.
  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  res->vkCmdPipelineBarrier(res->up->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
  res->up->recording = 1;
  res->up->copies = 0;
  res->up->used = 0;
  res->upSerial++;
  return 1;
}

// Room for `len` bytes in the open batch's ring, at *at (16-aligned: whole texels and whole blocks of
// every format). A batch is opened when none is, and a full ring sends its batch and opens the next.
static int up_space(struct vk_res* res, u32 len, u64* at, char* why, size_t whySize)
{
  if (!res->up->recording && !up_begin(res, len, why, whySize))
  {
    return 0;
  }
  *at = ((u64)res->up->used + 15u) & ~15ull;
  if (*at + len > res->up->bytes)
  {
    u32 want = res->up->bytes >= VK_RES_RING_MAX / 2u ? VK_RES_RING_MAX : res->up->bytes * 2u;

    if (!up_flush(res, 0, why, whySize))
    {
      return 0;
    }
    res->counts.upRingWraps++;
    if (!up_begin(res, want > len ? want : len, why, whySize))
    {
      return 0;
    }
    *at = 0;
  }
  return 1;
}

// Copies data from a source buffer to a destination offset in a ring buffer, managing ring wrap-around and tracking
// overlaps.
static int up_record_buffer(struct vk_res* res, struct vk_res_slot* slot, u64 dstOffset, u32 len,
                            const void* src, char* why, size_t whySize)
{
  u64 at;
  VkBufferCopy region;

  if (!len)
  {
    return 1;
  }
  if (!res->up->recording && !up_begin(res, len, why, whySize))
  {
    return 0;
  }
  at = ((u64)res->up->used + 15u) & ~15ull; // vkCmdCopyBuffer wants a 4-byte srcOffset; 16 keeps
                                            // every span this ring holds aligned for anything
  if (at + len > res->up->bytes)
  {
    // The ring is full: this batch goes, and the next epoch's ring is twice as big (to the cap).
    u32 want = res->up->bytes >= VK_RES_RING_MAX / 2u ? VK_RES_RING_MAX : res->up->bytes * 2u;

    if (!up_flush(res, 0, why, whySize))
    {
      return 0;
    }
    res->counts.upRingWraps++;
    if (!up_begin(res, want > len ? want : len, why, whySize))
    {
      return 0;
    }
    at = 0;
  }
  // Two copies of one batch into the same bytes need a dependency between them. The engine appends,
  // so they usually write disjoint ranges and stay barrier-free; the range this batch has written of
  // THIS object says when they do not.
  if (slot->upSerial == res->upSerial)
  {
    if (dstOffset < slot->upHi && dstOffset + len > slot->upLo)
    {
      barrier_copies(res, res->up->cmd);
      res->counts.upOverlaps++;
    }
    slot->upLo = dstOffset < slot->upLo ? dstOffset : slot->upLo;
    slot->upHi = dstOffset + len > slot->upHi ? dstOffset + len : slot->upHi;
  }
  else
  {
    slot->upSerial = res->upSerial;
    slot->upLo = dstOffset;
    slot->upHi = dstOffset + len;
  }
  memcpy((unsigned char*)res->up->map + at, src, len);
  region.srcOffset = (VkDeviceSize)at;
  region.dstOffset = (VkDeviceSize)dstOffset;
  region.size = len;
  res->vkCmdCopyBuffer(res->up->cmd, res->up->buffer, slot->buffer, 1, &region);
  res->up->used = (u32)(at + len);
  res->up->copies++;
  res->counts.uploads++;
  res->counts.uploadBytes += len;
  if (len > res->counts.uploadPeak)
  {
    res->counts.uploadPeak = len;
  }
  return 1;
}

// One command buffer, recorded and submitted per call. The queue is then waited on: the engine's
// upload must be finished before its next LockRect hands the same staging buffer out again, and a
// read-back must have landed before anyone compares it.
static VkCommandBuffer begin_cmd(struct vk_res* res)
{
  VkCommandBufferAllocateInfo cai;
  VkCommandBufferBeginInfo bi;

  if (!res->cmd)
  {
    memset(&cai, 0, sizeof(cai));
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = res->pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (res->vkAllocateCommandBuffers(res->device, &cai, &res->cmd) != VK_SUCCESS)
    {
      return VK_NULL_HANDLE;
    }
  }
  else if (res->vkResetCommandBuffer)
  {
    // One command buffer per call is the claim: it was submitted and waited on before this call, and
    // re-recording a buffer that carries a ONE_TIME_SUBMIT submission without resetting it is
    // something a driver forgives until the run it forgives ends in the driver's own copy routine.
    res->vkResetCommandBuffer(res->cmd, 0);
  }
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (res->vkBeginCommandBuffer(res->cmd, &bi) != VK_SUCCESS)
  {
    return VK_NULL_HANDLE;
  }
  return res->cmd;
}

// Finish a command buffer, submit it, wait for it, and answer the VkResult of each step: the copies
// that go through here get their failure named instead of coming back as "the staging buffer holds
// bytes nobody wrote".
static int cmd_done(struct vk_res* res, VkCommandBuffer cmd, VkResult* out, char* why,
                    size_t whySize)
{
  VkSubmitInfo si;
  VkResult r;

  r = res->vkEndCommandBuffer(cmd);
  if (r != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkEndCommandBuffer answered %d", (int)r);
    return 0;
  }
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  vk_res_queue_lock();
  r = res->vkQueueSubmit(res->queue, 1, &si, VK_NULL_HANDLE);
  vk_res_queue_unlock();
  if (r != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkQueueSubmit answered %d", (int)r);
    return 0;
  }
  vk_res_queue_lock();
  r = res->vkQueueWaitIdle(res->queue);
  vk_res_queue_unlock();
  if (r != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkQueueWaitIdle answered %d", (int)r);
    return 0;
  }
  if (out)
  {
    *out = r;
  }
  return 1;
}

// Checks if a command buffer is provided, returning an error message if it is not.
static int end_cmd(struct vk_res* res, VkCommandBuffer cmd, char* why, size_t whySize)
{
  if (!cmd)
  {
    snprintf(why, whySize, "the command buffer refused to record");
    return 0;
  }
  return cmd_done(res, cmd, NULL, why, whySize);
}

// Put an image's bytes into the layout the next copy names, inside the command buffer that is about
// to copy. A VkImage made with initialLayout UNDEFINED has NO layout the driver may read yet: a copy
// that names TRANSFER_DST_OPTIMAL without saying so is undefined behaviour, and what it does with it
// is the driver's - so this layer says it, once per image and once per layout change, and keeps the
// answer in the slot. The first transition names UNDEFINED as the old layout, which tells the driver
// it may throw the bytes away - the only thing true about a fresh image.
static int transition_image(struct vk_res* res, VkCommandBuffer cmd, struct vk_res_slot* slot,
                            VkImageLayout to, VkImageAspectFlags aspect)
{
  VkImageMemoryBarrier b;

  if (slot->layout == to)
  {
    return 1;
  }
  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = slot->layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
                        ? VK_ACCESS_TRANSFER_READ_BIT
                        : (slot->layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
                               ? VK_ACCESS_TRANSFER_WRITE_BIT
                               : 0u);
  b.dstAccessMask = to == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL ? VK_ACCESS_TRANSFER_READ_BIT
                                                               : VK_ACCESS_TRANSFER_WRITE_BIT;
  b.oldLayout = slot->layout; // VK_IMAGE_LAYOUT_UNDEFINED is 0: a fresh image says exactly that, and
                              // naming it tells the driver it may throw the old bytes away
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = slot->image;
  b.subresourceRange.aspectMask = aspect;
  b.subresourceRange.baseMipLevel = 0;
  b.subresourceRange.levelCount = slot->levels;
  b.subresourceRange.baseArrayLayer = 0;
  b.subresourceRange.layerCount = slot->arraySize;
  res->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
  InterlockedIncrement(&g_imageEpoch);
  slot->layout = to;
  return 1;
}

// ---- the objects ----

// A VkImage for a texture / volume / cube texture, on this device, in the format the adapter probe
// said this card holds. Usage comes from the caller and has to be honest: nothing is sampled from a
// 5.1b image, so the caller asks for TRANSFER (plus DEPTH_STENCIL_ATTACHMENT for a depth format,
// which Vulkan requires for an image of one). A compressed format's extent is rounded up to whole
// blocks - Vulkan wants an image extent that is a multiple of the block size (id0675), and D3D9's
// locked rows are whole blocks anyway, so the mirror, the staging buffer and the image line up.
int vk_res_make_image(struct vk_res* res, struct vk_res_slot* slot, u32 w, u32 h, u32 depth,
                      u32 levels, u32 arraySize, u32 d3d9format, VkFormat format,
                      VkImageUsageFlags usage, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = res_make_image(res, slot, w, h, depth, levels, arraySize, d3d9format, format, usage, why,
                     whySize);
  res_leave();
  return r;
}

// IW4x-32: memory for one object: a place in a shared block, or memory of its own when it is big, when it is a
// picture the card draws into (drivers want those apart), or when no block can be had. `kind` 0 = image, 1 = buffer.
static VkResult mem_take(struct vk_res* res, struct vk_res_slot* slot, const VkMemoryRequirements* req,
                         const VkMemoryAllocateInfo* own, u32 kind, int apart)
{
  VkDeviceSize block = res->memory.memoryHeaps[res->memory.memoryTypes[own->memoryTypeIndex].heapIndex].size / 32u;
  VkResult r;

  block = block >= VK_POOL_BLOCK ? VK_POOL_BLOCK : 16ull << 20; // a small card gets small blocks
  if (own->pNext)
  {
    kind |= 2u; // a block made for ray tracing addresses holds only objects that asked for them
  }
  slot->memAt = 0;
  slot->memSize = 0;
  if (!apart && req->size <= block / 4u)
  {
    int tried;

    for (tried = 0; tried < 2; tried++)
    {
      unsigned long long memory = 0, at = 0;
      VkMemoryAllocateInfo mai = *own;
      VkDeviceMemory made = VK_NULL_HANDLE;

      if (vk_pool_take(&res->memPool, req->size, req->alignment, own->memoryTypeIndex, kind, &memory, &at))
      {
        slot->memory = (VkDeviceMemory)(uintptr_t)memory;
        slot->memAt = at;
        slot->memSize = req->size;
        return VK_SUCCESS;
      }
      mai.allocationSize = block;
      if (tried || res->vkAllocateMemory(res->device, &mai, VK_NULL_HANDLE, &made) != VK_SUCCESS)
      {
        break;
      }
      if (!vk_pool_add(&res->memPool, (unsigned long long)(uintptr_t)made, block, own->memoryTypeIndex, kind))
      {
        res->vkFreeMemory(res->device, made, VK_NULL_HANDLE);
        break;
      }
      res->counts.memBlocks++;
    }
  }
  r = res->vkAllocateMemory(res->device, own, VK_NULL_HANDLE, &slot->memory);
  if (r == VK_SUCCESS)
  {
    res->counts.memOwn++;
  }
  return r;
}

// The memory of an object whose image or buffer is already gone.
static void mem_give(struct vk_res* res, VkDeviceMemory memory, u64 at, u64 size)
{
  if (!memory)
  {
    return;
  }
  if (size)
  {
    int known = 0;
    unsigned long long back = vk_pool_give(&res->memPool, (unsigned long long)(uintptr_t)memory, at, size, &known);

    if (back)
    {
      res->vkFreeMemory(res->device, memory, VK_NULL_HANDLE);
      res->counts.memBlocks--;
    }
    return;
  }
  res->vkFreeMemory(res->device, memory, VK_NULL_HANDLE);
  res->counts.memOwn--;
}

// Creates and allocates memory for a Vulkan image, checking various constraints to ensure validity.
static int res_make_image(struct vk_res* res, struct vk_res_slot* slot, u32 w, u32 h, u32 depth,
                          u32 levels, u32 arraySize, u32 d3d9format, VkFormat format,
                          VkImageUsageFlags usage, char* why, size_t whySize)
{
  VkImageCreateInfo ici;
  VkImageFormatListCreateInfo formats;
  VkFormat pair[2];
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;
  int compressed = vk_res_compressed(d3d9format);
  u32 maxDim;
  VkResult r;

  if (!res || !res->device || !format)
  {
    snprintf(why, whySize, "%s", res ? "no VkFormat for this device" : vk_res_why());
    return 0;
  }
  if (!w || !h || !levels)
  {
    snprintf(why, whySize, "an image of %ux%u with %u mip level(s) is not an image", w, h, levels);
    return 0;
  }
  if (!usage)
  {
    snprintf(why, whySize, "an image with no usage is not an image");
    return 0;
  }
  if (vk_res_depth_format(format) && !(usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
  {
    snprintf(why, whySize, "a depth image (vk %u) has to be asked for as a depth attachment",
             (unsigned)format);
    return 0;
  }
  if (!vk_res_depth_format(format) && (usage & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))
  {
    snprintf(why, whySize, "vk %u is not a depth format, so it cannot be a depth attachment",
             (unsigned)format);
    return 0;
  }
  if (compressed)
  {
    w = block_round(w);
    h = block_round(h);
  }
  maxDim = depth ? res->maxDim3D : res->maxDim2D;
  if ((maxDim && w > maxDim) || (maxDim && h > maxDim) || (depth && maxDim && depth > maxDim))
  {
    snprintf(why, whySize, "%ux%ux%u is past this device's %u texel extent", w, h, depth, maxDim);
    return 0;
  }
  // The chain has to end inside the image: vk_res_level_count's rule is that it runs until the
  // LONGER edge reaches 1, and the shorter edge reaches 1 sooner and stays there (a 16x32 texture
  // has six levels, its level 5 a 1x1). A level count past that is a level the chain does not have.
  // Checking the width alone refused seven runs' worth of honest textures: 8 measured, among them a
  // DXT3 16x32 with its six levels and an A8L8 8x32 with six.
  {
    u32 longer = w > h ? w : h;

    if (levels > 1u && (longer >> (levels - 1u)) == 0u)
    {
      snprintf(why, whySize, "%u mip level(s) do not fit in %ux%u", levels, w, h);
      return 0;
    }
  }
  memset(&ici, 0, sizeof(ici));
  ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ici.imageType = depth ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
  ici.format = format;
  ici.extent.width = w;
  ici.extent.height = h;
  ici.extent.depth = depth ? depth : 1u;
  ici.mipLevels = levels;
  ici.arrayLayers = depth ? 1u : (arraySize ? arraySize : 1u);
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = usage;
  ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (arraySize == 6u && !depth)
  {
    ici.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
  }
  vk_res_allow_srgb(res, &ici, &formats, pair);
  r = res->vkCreateImage(res->device, &ici, VK_NULL_HANDLE, &slot->image);
  if (r != VK_SUCCESS || !slot->image)
  {
    snprintf(why, whySize, "vkCreateImage %ux%u %u mips vk %u usage %x answered %d", w, h, levels,
             (unsigned)format, (unsigned)usage, (int)r);
    return 0;
  }
  res->vkGetImageMemoryRequirements(res->device, slot->image, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  if (!memory_type(res->memory, req.memoryTypeBits, res->deviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : 0u,
                   0, &mai.memoryTypeIndex))
  {
    res->vkDestroyImage(res->device, slot->image, VK_NULL_HANDLE);
    slot->image = VK_NULL_HANDLE;
    snprintf(why, whySize, "no memory type for a %u byte image", (u32)req.size);
    return 0;
  }
  if (mem_take(res, slot, &req, &mai, 0u,
               !!(usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT))) != VK_SUCCESS)
  {
    res->vkDestroyImage(res->device, slot->image, VK_NULL_HANDLE);
    slot->image = VK_NULL_HANDLE;
    res->counts.memStalls++;
    snprintf(why, whySize, "vkAllocateMemory for a %u byte image failed", (u32)req.size);
    return 0;
  }
  if (res->vkBindImageMemory(res->device, slot->image, slot->memory, slot->memAt) != VK_SUCCESS)
  {
    res->vkDestroyImage(res->device, slot->image, VK_NULL_HANDLE);
    mem_give(res, slot->memory, slot->memAt, slot->memSize);
    slot->image = VK_NULL_HANDLE;
    slot->memory = VK_NULL_HANDLE;
    res->counts.memStalls++;
    snprintf(why, whySize, "vkBindImageMemory failed");
    return 0;
  }
  slot->isImage = 1;
  slot->made = 1;
  slot->w = w;
  slot->h = h;
  slot->depth = depth;
  slot->levels = levels;
  slot->arraySize = depth ? 1u : (arraySize ? arraySize : 1u);
  slot->format = d3d9format;
  slot->vkformat = format;
  InterlockedIncrement(&g_imageEpoch);
  slot->layout = VK_IMAGE_LAYOUT_UNDEFINED; // nothing has touched it yet; the first copy says so
  res->counts.images++;
  res->counts.made++;
  res->counts.objectBytes += vk_res_mip_total(slot);
  return 1;
}

// Calls the underlying buffer creation logic while managing resource entry and exit.
int vk_res_make_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 bytes, char* why,
                       size_t whySize)
{
  int r;

  res_enter();
  r = res_make_buffer(res, slot, bytes, why, whySize);
  res_leave();
  return r;
}

// Creates and allocates memory for a buffer object, returning failure codes if any Vulkan call fails.
static int res_make_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 bytes, char* why,
                           size_t whySize)
{
  VkBufferCreateInfo bci;
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;

  if (!res || !res->device)
  {
    snprintf(why, whySize, "%s", vk_res_why());
    return 0;
  }
  if (!bytes)
  {
    snprintf(why, whySize, "a 0-byte buffer is not a buffer");
    return 0;
  }
  memset(&bci, 0, sizeof(bci));
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = bytes;
  bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | vk_rtx_buffer_usage();
  if (res->vkCreateBuffer(res->device, &bci, VK_NULL_HANDLE, &slot->buffer) != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkCreateBuffer(%u) failed", bytes);
    return 0;
  }
  res->vkGetBufferMemoryRequirements(res->device, slot->buffer, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.pNext = vk_rtx_memory_next();
  mai.allocationSize = req.size;
  if (!memory_type(res->memory, req.memoryTypeBits,
                   res->deviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : 0u, 0,
                   &mai.memoryTypeIndex))
  {
    res->vkDestroyBuffer(res->device, slot->buffer, VK_NULL_HANDLE);
    slot->buffer = VK_NULL_HANDLE;
    snprintf(why, whySize, "no memory type for a %u byte buffer", (u32)req.size);
    return 0;
  }
  if (mem_take(res, slot, &req, &mai, 1u, 0) != VK_SUCCESS)
  {
    res->vkDestroyBuffer(res->device, slot->buffer, VK_NULL_HANDLE);
    slot->buffer = VK_NULL_HANDLE;
    res->counts.memStalls++;
    snprintf(why, whySize, "vkAllocateMemory for a %u byte buffer failed", (u32)req.size);
    return 0;
  }
  if (res->vkBindBufferMemory(res->device, slot->buffer, slot->memory, slot->memAt) != VK_SUCCESS)
  {
    res->vkDestroyBuffer(res->device, slot->buffer, VK_NULL_HANDLE);
    mem_give(res, slot->memory, slot->memAt, slot->memSize);
    slot->buffer = VK_NULL_HANDLE;
    slot->memory = VK_NULL_HANDLE;
    snprintf(why, whySize, "vkBindBufferMemory failed");
    return 0;
  }
  slot->isImage = 0;
  slot->made = 1;
  slot->bytes = bytes;
  res->counts.buffers++;
  res->counts.made++;
  res->counts.objectBytes += bytes;
  return 1;
}

// Destroys a resource structure by calling the underlying destroy function within enter and leave guards.
void vk_res_destroy(struct vk_res* res, struct vk_res_slot* slot)
{
  res_enter();
  res_destroy(res, slot);
  res_leave();
}

// Decrements resource counts and destroys associated Vulkan resources if the resource slot was made.
static void res_destroy(struct vk_res* res, struct vk_res_slot* slot)
{
  if (!res || !res->device || !slot || !slot->made)
  {
    return;
  }
  if (slot->isImage)
  {
    if (slot->image)
    {
      res->counts.objectBytes -= vk_res_mip_total(slot);
      if (res->counts.images)
      {
        res->counts.images--;
      }
    }
  }
  else if (slot->buffer)
  {
    if (slot->bytes <= res->counts.objectBytes)
    {
      res->counts.objectBytes -= slot->bytes;
    }
    if (res->counts.buffers)
    {
      res->counts.buffers--;
    }
  }
  // IW4x-32: the frame being recorded, the frames on the queue and the upload batch may all name this
  // object, and none of them is waited for any more. It goes on the list and is freed when the
  // submission open right now has finished (vk_res_collect).
  if (res->openSerial)
  {
    if (res->deadCount == res->deadCap)
    {
      u32 cap = res->deadCap ? res->deadCap * 2u : 1024u;
      struct vk_dead* grown = realloc(res->dead, cap * sizeof(*grown));

      if (grown)
      {
        res->dead = grown;
        res->deadCap = cap;
      }
    }
    if (res->deadCount < res->deadCap)
    {
      struct vk_dead* d = &res->dead[res->deadCount++];

      d->image = slot->isImage ? slot->image : VK_NULL_HANDLE;
      d->buffer = slot->isImage ? VK_NULL_HANDLE : slot->buffer;
      d->memory = slot->memory;
      d->memAt = slot->memAt;
      d->memSize = slot->memSize;
      d->serial = res->openSerial;
    }
    // no room for the record (out of host memory): the object leaks, which is the safe answer
  }
  else
  {
    char dWhy[160];

    dWhy[0] = 0;
    if (!up_flush(res, 1, dWhy, sizeof(dWhy)))
    {
      printf("vkdev res destroy: the upload batch did not flush (%s) - releasing anyway\n",
             dWhy[0] ? dWhy : "no reason");
      fflush(stdout);
    }
    res->vkDestroyImage(res->device, slot->isImage ? slot->image : VK_NULL_HANDLE, VK_NULL_HANDLE);
    res->vkDestroyBuffer(res->device, slot->isImage ? VK_NULL_HANDLE : slot->buffer, VK_NULL_HANDLE);
    mem_give(res, slot->memory, slot->memAt, slot->memSize);
  }
  slot->image = VK_NULL_HANDLE;
  slot->buffer = VK_NULL_HANDLE;
  slot->memory = VK_NULL_HANDLE;
  slot->upSerial = 0;
  slot->made = 0;
  InterlockedIncrement(&g_imageEpoch);
  slot->layout = VK_IMAGE_LAYOUT_UNDEFINED;
}

// The submission now being recorded, said by the target layer each time it submits.
void vk_res_open_serial(struct vk_res* res, u64 serial)
{
  res_enter();
  res->openSerial = serial;
  res_leave();
}

// Free what was released while a submission up to `done` was the open one. `gone` hears about each
// image first, so the target layer lets go of its view of it (and never finds the view again when the
// driver hands the same handle to a new image).
void vk_res_collect(struct vk_res* res, u64 done, void (*gone)(void* ctx, VkImage image), void* ctx)
{
  u32 i, kept = 0;
  int settled = 0;

  res_enter();
  for (i = 0; i < res->deadCount; i++)
  {
    struct vk_dead* d = &res->dead[i];

    if (d->serial > done)
    {
      res->dead[kept++] = *d;
      continue;
    }
    if (!settled)
    {
      char why[160];

      why[0] = 0;
      settled = 1;
      if (!up_flush(res, 1, why, sizeof(why))) // a copy into it may still be in the batch
      {
        printf("vkdev res collect: the upload batch did not flush (%s)\n", why);
        fflush(stdout);
      }
    }
    if (d->image)
    {
      gone(ctx, d->image);
      res->vkDestroyImage(res->device, d->image, VK_NULL_HANDLE);
    }
    if (d->buffer)
    {
      res->vkDestroyBuffer(res->device, d->buffer, VK_NULL_HANDLE);
    }
    mem_give(res, d->memory, d->memAt, d->memSize);
  }
  res->deadCount = kept;
  res_leave();
}

// ---- the uploads and the copies back ----

// The engine's mirror -> the staging buffer -> the image, level by level and slice by slice, in row
// groups no bigger than the arena. The three numbers that have to agree are the D3D9 row (a whole
// number of blocks for a compressed format), the staging row length in TEXELS (4 * block rows for a
// compressed format) and the image extent (rounded up to blocks, as the image was made). A cube face
// is a slice of the array; a volume's slices are layers in Z, not array layers.
// The bytes a buffer region of (rowLength x imageHeight) texels holds, at the format's block size.
// Vulkan counts both numbers in TEXELS for a multi-texel block format - a DXT3 row 64 texels wide is
// a row of 16 blocks of 16 bytes, not a row of 16 bytes - and this is the arithmetic that a copy is
// easiest to get wrong.
static u32 vk_res_region_bytes(u32 format, u32 rowLengthTexels, u32 imageHeightTexels)
{
  u32 blockBytes = 4u;

  if (format == D3DFMT_DXT1)
  {
    blockBytes = 8u;
  }
  else if (vk_res_compressed(format))
  {
    blockBytes = 16u;
  }
  else
  {
    return rowLengthTexels * imageHeightTexels * vk_res_bpp(format); // one texel, one block
  }
  return block_extent(rowLengthTexels) * block_extent(imageHeightTexels) * blockBytes;
}

// A device-memory dependency between two copies recorded next to each other. It says nothing about a
// layout - both commands name the layout they work in - only that the second one waits for the first
// and sees its bytes.
static void barrier_copies(struct vk_res* res, VkCommandBuffer cmd)
{
  VkMemoryBarrier b;

  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
  res->vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                            1, &b, 0, NULL, 0, NULL);
}

// The copy, with the staging geometry either the layer's own (both 0) or the caller's. The guard is
// Vulkan's own rule for a buffer-to-image copy: the buffer region has to hold the image region it
// names. A row length counted in blocks where Vulkan counts texels makes it a quarter of that - a
// driver may then copy something else, copy nothing, or walk off a null pointer, and a box run did
// the first and the last of those in the same pass. So the layer checks the region and refuses it by
// name instead of handing it to the driver.
static int vk_res_upload_core(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice,
                              u32 face, const void* src, u32 srcBytes, u32 rowLenTexels,
                              u32 imgHeightTexels, char* why, size_t whySize)
{
  u32 lw = vk_res_level_size(slot->w, level);
  u32 lh = vk_res_level_size(slot->h, level);
  int compressed = vk_res_compressed(slot->format);
  u32 exW = compressed ? block_round(lw) : lw; // the extent the image really has
  u32 slices = slot->depth ? vk_res_level_size(slot->depth, level)
                           : (slot->arraySize ? slot->arraySize : 1u);
  u32 rowBytes = vk_res_pitch(slot->format, lw);
  u32 rows = compressed ? block_extent(lh) : lh;
  u32 rowTexels = compressed ? 4u * block_extent(lw) : lw;
  u32 sliceBytes = rowBytes * rows;
  u32 rowGroup;
  u64 at = 0;
  u32 first = 0, last = 0;
  VkImageAspectFlags aspect = vk_res_aspect(slot->vkformat);
  VkCommandBuffer cmd;

  if (!slot->made || !slot->isImage)
  {
    snprintf(why, whySize, "no VkImage behind this object");
    return 0;
  }
  if (!src || !srcBytes)
  {
    snprintf(why, whySize, "no bytes to upload");
    return 0;
  }
  // How many slices the caller's buffer really holds, and which of them go up. The mirror layout is
  // the one a lock hands back (see vk_res_level_total): a cube's LockRect(Face, Level) fills ONE
  // face's level and the faces sit back to back in the buffer, so a cube upload always carries one
  // slice, named by `face`, and the source starts at it. A volume's LockBox hands the whole box, so
  // its slices run back to back inside one level and go up as layers in Z. A 2D texture has one
  // slice. Measured on the current code: the six cube locks of a run offered one face's bytes each
  // and this clamp turned them into "0 whole slices", so none of them was ever uploaded.
  if (slot->depth)
  {
    u32 whole = sliceBytes * slices;

    if (srcBytes < whole)
    {
      slices = srcBytes / sliceBytes;
    }
    if (!slices)
    {
      snprintf(why, whySize, "%u byte(s) hold no whole %u byte slice of the volume level", srcBytes,
               sliceBytes);
      return 0;
    }
    if (slice == VK_RES_ALL_SLICES)
    {
      first = 0;
      last = slices ? slices - 1u : 0u;
    }
    else if (slice < slices)
    {
      first = last = slice;
    }
    else
    {
      snprintf(why, whySize, "slice %u of a %u slice level (%u byte(s) offered, a slice is %u)",
               slice, slices, srcBytes, sliceBytes);
      return 0;
    }
  }
  else
  {
    if (face >= (slot->arraySize ? slot->arraySize : 1u))
    {
      snprintf(why, whySize, "face %u of a %u face image", face, slot->arraySize);
      return 0;
    }
    if (sliceBytes > srcBytes)
    {
      snprintf(why, whySize, "%u byte(s) hold no whole %u byte level of face %u", srcBytes, sliceBytes,
               face);
      return 0;
    }
    first = last = 0u; // one slice: the face's level, starting at the bytes the lock handed out
  }
  // How many rows go up in one copy: a level of a big texture goes in groups of them. Every group and every
  // slice has bytes of its own in the upload batch's ring. (They used to share one staging buffer, filled
  // again before the copies recorded from it had run: all slices of a volume - the engine's light on
  // everything that moves - came out as the last one. And each call waited for the queue to go idle.)
  rowGroup = VK_RES_ARENA_MAX / rowBytes;
  if (!rowGroup)
  {
    rowGroup = 1;
  }
  if (rowGroup > rows)
  {
    rowGroup = rows;
  }
  if (!up_space(res, rowGroup * rowBytes, &at, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  cmd = res->up->cmd;
  if (!transition_image(res, cmd, slot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, aspect))
  {
    snprintf(why, whySize, "the image refused its layout transition");
    res->counts.refused++;
    return 0;
  }
  if (slot->upSerial == res->upSerial)
  {
    barrier_copies(res, cmd); // written before in this very batch
  }
  for (slice = first; slice <= last; slice++)
  {
    u32 left = rows;
    u32 row = 0;
    const unsigned char* p = (const unsigned char*)src + (size_t)slice * sliceBytes;

    while (left)
    {
      u32 take = left < rowGroup ? left : rowGroup;
      u32 bytes = take * rowBytes;
      VkBufferImageCopy copy;
      VkImageSubresourceLayers sub;

      u32 regBytes, needBytes;

      if (!up_space(res, bytes, &at, why, whySize))
      {
        res->counts.refused++;
        return 0;
      }
      cmd = res->up->cmd; // a full ring starts the next batch
      memcpy((unsigned char*)res->up->map + at, p, bytes);
      memset(&sub, 0, sizeof(sub));
      sub.aspectMask = aspect;
      sub.mipLevel = level;
      sub.baseArrayLayer = slot->depth ? 0u                                    // a volume's slices go
                                       : (slot->arraySize > 1u ? face : slice); // up in Z, not as
      sub.layerCount = 1u;                           // array layers; a cube's face IS its layer
      memset(&copy, 0, sizeof(copy));
      copy.bufferOffset = at;
      copy.bufferRowLength = rowLenTexels ? rowLenTexels : rowTexels;
      copy.bufferImageHeight = imgHeightTexels ? imgHeightTexels
                                               : (compressed ? 4u * take : take);
      copy.imageSubresource = sub;
      copy.imageOffset.x = 0;
      copy.imageOffset.y = compressed ? 4u * row : row;
      copy.imageOffset.z = slot->depth ? slice : 0u;
      copy.imageExtent.width = exW;
      copy.imageExtent.height = compressed ? 4u * take : take;
      copy.imageExtent.depth = 1;
      // The buffer side has to be able to hold the image side, and the staging buffer has to be able
      // to hold the buffer side. Both in bytes at this format's block size.
      regBytes = vk_res_region_bytes(slot->format, copy.bufferRowLength, copy.bufferImageHeight);
      needBytes = vk_res_region_bytes(slot->format, copy.imageExtent.width,
                                      copy.imageExtent.height);
      if (regBytes < needBytes || regBytes > res->up->bytes - at)
      {
        snprintf(why, whySize,
                 "a staging region of %u x %u texels holds %u byte(s), the image region %ux%u wants "
                 "%u (the ring has %u left)",
                 copy.bufferRowLength, copy.bufferImageHeight, regBytes, copy.imageExtent.width,
                 copy.imageExtent.height, needBytes, (u32)(res->up->bytes - at));
        res->counts.refused++;
        res->refusedCmd++;
        return 0;
      }
      res->vkCmdCopyBufferToImage(cmd, res->up->buffer, slot->image,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
      // No barrier between the groups: each writes other rows of the image from other bytes of the ring.
      res->up->used = (u32)(at + bytes);
      res->up->copies++;
      slot->upSerial = res->upSerial;
      p += bytes;
      row += take;
      left -= take;
      res->counts.uploads++;
      res->counts.uploadBytes += bytes;
      if (bytes > res->counts.uploadPeak)
      {
        res->counts.uploadPeak = bytes;
      }
    }
  }
  return 1;
}

// Uploads data to a specific mip level, slice, and face of a resource, using the core upload function.
int vk_res_upload(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice, u32 face,
                  const void* src, u32 srcBytes, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = vk_res_upload_core(res, slot, level, slice, face, src, srcBytes, 0u, 0u, why, whySize);
  res_leave();
  return r;
}

// The layer's own bad case, for tests/test_vk_res_device.c. Two honest steps, done wrongly:
// `skipGuard` records a buffer region the arena cannot hold (the region guard off), `skipLayout`
// records the copy without the layout transition that announces it. Both return the layer's verdict
// on the copy as it stands, and `empty` says whether the staging window still holds the read-back
// marker afterwards. This is the only place the layer's guards are stepped over, and it is a test
// entry point: a run of the game never calls it.
int vk_res_test_unsafe(struct vk_res* res, struct vk_res_slot* slot, u32 level, const void* src,
                       u32 srcBytes, int skipGuard, int skipLayout, u32* regionBytesOut,
                       u32* needBytesOut)
{
  int r;

  res_enter();
  r = res_test_unsafe(res, slot, level, src, srcBytes, skipGuard, skipLayout, regionBytesOut,
                      needBytesOut);
  res_leave();
  return r;
}

// Copies data from a source buffer to a specific image subresource, performing necessary layout transitions.
static int res_test_unsafe(struct vk_res* res, struct vk_res_slot* slot, u32 level, const void* src,
                           u32 srcBytes, int skipGuard, int skipLayout, u32* regionBytesOut,
                           u32* needBytesOut)
{
  u32 lw = vk_res_level_size(slot->w, level);
  u32 lh = vk_res_level_size(slot->h, level);
  int compressed = vk_res_compressed(slot->format);
  u32 exW = compressed ? block_round(lw) : lw;
  u32 exH = compressed ? block_round(lh) : lh;
  u32 rows = compressed ? block_extent(lh) : lh;
  u32 region = vk_res_region_bytes(slot->format, compressed ? block_extent(lw) : lw,
                                   compressed ? block_extent(lh) : lh); // counted in BLOCKS: a
                                   // quarter of the image region for a DXT row - the mistake
  u32 need = vk_res_region_bytes(slot->format, exW, exH);
  VkCommandBuffer cmd;
  VkBufferImageCopy copy;
  VkImageSubresourceLayers sub;

  if (regionBytesOut)
  {
    *regionBytesOut = region;
  }
  if (needBytesOut)
  {
    *needBytesOut = need;
  }
  if (!res || !res->device || !slot->made || !slot->isImage || !src || !srcBytes)
  {
    return 0;
  }
  if (!arena_grow(res, rows * vk_res_pitch(slot->format, lw), g_resWhy, sizeof(g_resWhy)))
  {
    return 0;
  }
  memcpy(res->arena.map, src, res->arena.bytes < srcBytes ? res->arena.bytes : srcBytes);
  cmd = begin_cmd(res);
  if (!cmd)
  {
    return 0;
  }
  if (!skipLayout)
  {
    transition_image(res, cmd, slot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     vk_res_aspect(slot->vkformat));
  }
  memset(&sub, 0, sizeof(sub));
  sub.aspectMask = vk_res_aspect(slot->vkformat);
  sub.mipLevel = level;
  sub.baseArrayLayer = 0;
  sub.layerCount = 1;
  memset(&copy, 0, sizeof(copy));
  copy.bufferOffset = 0;
  copy.bufferRowLength = compressed ? block_extent(exW) : exW;
  copy.bufferImageHeight = compressed ? block_extent(exH) : exH;
  copy.imageSubresource = sub;
  copy.imageExtent.width = exW;
  copy.imageExtent.height = exH;
  copy.imageExtent.depth = slot->depth ? 1u : 1u;
  if (!skipGuard && (region < need || region > res->arena.bytes))
  {
    return 0; // the guard standing: nothing is recorded, nothing is claimed
  }
  res->vkCmdCopyBufferToImage(cmd, res->arena.buffer, slot->image,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  end_cmd(res, cmd, g_resWhy, sizeof(g_resWhy));
  return 1;
}

// The same copy with the CALLER's staging geometry. Only tests/test_vk_res_device.c's sabotage mode
// calls it: the test has to be able to hand the layer the geometry it is not supposed to use and see
// either a refusal or different bytes come back, or "the upload works" proves nothing.
int vk_res_upload_geom(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 face,
                       const void* src, u32 srcBytes, u32 rowLengthTexels, u32 imageHeightTexels,
                       char* why, size_t whySize)
{
  int r;

  res_enter();
  r = vk_res_upload_core(res, slot, level, 0u, face, src, srcBytes, rowLengthTexels,
                         imageHeightTexels, why, whySize);
  res_leave();
  return r;
}

// Calls the underlying buffer upload function while managing resource entry and exit.
int vk_res_upload_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                         const void* src, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = res_upload_buffer(res, slot, offset, len, src, why, whySize);
  res_leave();
  return r;
}

// Copies data into a buffer slot, checking for buffer existence and size constraints to ensure safe data transfer.
static int res_upload_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                             const void* src, char* why, size_t whySize)
{
  if (!slot->made || slot->isImage)
  {
    snprintf(why, whySize, "no VkBuffer behind this object");
    return 0;
  }
  if (!src || !len || offset + len > slot->bytes)
  {
    snprintf(why, whySize, "%u bytes at %u do not fit in a %u byte buffer", len, offset,
             slot->bytes);
    return 0;
  }
  // IW4x-32 (task 1075): into the upload batch - ring span, recorded copy, no queue round trip of
  // its own. The chunk cap is the arena's old one (a single copy of a dynamic buffer's changed
  // span is far under it; the loop stands so a giant range still goes up in bounded pieces).
  while (len)
  {
    u32 take = len;

    if (take > VK_RES_ARENA_MAX)
    {
      take = VK_RES_ARENA_MAX;
    }
    if (!up_record_buffer(res, slot, offset, take, src, why, whySize))
    {
      res->counts.refused++;
      return 0;
    }
    src = (const unsigned char*)src + take;
    offset += take;
    len -= take;
  }
  return 1;
}

// IW4x-32 (task 1075): the batch's three doors, for the rules at the `up` field above.
// vk_res_upload_pending asks whether anything waits here; the SUBMITTER on this device (the target
// layer) flushes before its own submission so the queue runs the copies ahead of the draws that
// read them; the READER (a read-back, a Release) flushes with a wait, because for it the queue's
// ordering is not enough - the bytes have to have landed before the comparison, not just ahead of
// something else on the GPU.
int vk_res_upload_pending(struct vk_res* res)
{
  int r;

  res_enter();
  r = res->up && (res->up->copies != 0u || res->up->recording || res->up->pending);
  res_leave();
  return r;
}

// Calls up_flush to flush uploads for the given resource structure.
int vk_res_flush_uploads(struct vk_res* res, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = up_flush(res, 0, why, whySize);
  res_leave();
  return r;
}

// Flushes pending uploads to the resource structure, returning an error code if the flush fails.
int vk_res_wait_uploads(struct vk_res* res, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = up_flush(res, 1, why, whySize);
  res_leave();
  return r;
}

// The image -> the staging buffer -> a caller's buffer. Only the level's first slice: the gate
// compares the first 64 bytes, and a full-slice copy of a 2048x2048 mip for every upload would cost
// the run its frame time. The bytes it answers are bytes the driver put there.
int vk_res_readback(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice, void* dst,
                    u32 dstBytes, u32* got, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = res_readback(res, slot, level, slice, dst, dstBytes, got, why, whySize);
  res_leave();
  return r;
}

// Reads back image data from a specified level and slot, ensuring proper synchronization and handling of read-back
// status.
static int res_readback(struct vk_res* res, struct vk_res_slot* slot, u32 level, u32 slice,
                        void* dst, u32 dstBytes, u32* got, char* why, size_t whySize)
{
  u32 lw = vk_res_level_size(slot->w, level);
  u32 lh = vk_res_level_size(slot->h, level);
  int compressed = vk_res_compressed(slot->format);
  u32 exW = compressed ? block_round(lw) : lw;
  u32 rowBytes = vk_res_pitch(slot->format, lw);
  u32 rows = compressed ? block_extent(lh) : lh;
  u32 rowTexels = compressed ? 4u * block_extent(lw) : lw;
  u32 take;
  u32 bytes;
  VkCommandBuffer cmd;
  VkImageSubresourceLayers sub;
  VkBufferImageCopy copy;
  VkResult r;

  if (got)
  {
    *got = 0;
  }
  // IW4x-32 (task 1075): the upload batch goes over first - the bytes this comparison answers are
  // the bytes the engine's last Unlock wrote, and until the batch that carries them has run they
  // are only a promise in this layer.
  if (!up_flush(res, 1, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  if (!slot->made || !slot->isImage)
  {
    snprintf(why, whySize, "no VkImage behind this object");
    return 0;
  }
  if (slice >= (slot->depth ? 1u : (slot->arraySize ? slot->arraySize : 1u)))
  {
    snprintf(why, whySize, "slice %u of a %u slice image", slice, slot->arraySize);
    return 0;
  }
  // Copy the WHOLE level and hand the caller the first bytes of it. A region that is the image level
  // exactly - offset 0, the level's own extent, packed - is the copy every driver has a fast path
  // for; a strip of it (the few rows 64 bytes need) is a shape only the unusual driver sees, and the
  // read-back that answered another object's bytes asked for exactly such a strip.
  take = rows;
  if (take * rowBytes > VK_RES_ARENA_MAX)
  {
    take = (dstBytes + rowBytes - 1u) / rowBytes; // too big a level to bring back whole: the window
  }                                              // the comparison needs, and the run says how big
  bytes = take * rowBytes;
  if (bytes > dstBytes)
  {
    bytes = dstBytes;
  }
  if (!take || !arena_grow(res, take * rowBytes, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  // Poison the window the copy is about to write, so a copy that lands nothing is a fact the run can
  // see (the marker comes back) instead of a plausible-looking answer: two of the box run's
  // read-backs printed bytes another object had staged minutes earlier.
  memset(res->arena.map, VK_RES_READBACK_MARKER, take * rowBytes);
  cmd = begin_cmd(res);
  if (!cmd)
  {
    snprintf(why, whySize, "no command buffer");
    res->counts.refused++;
    return 0;
  }
  // Out to TRANSFER_SRC for the copy and back to TRANSFER_DST after it, in the same submission, so
  // the image is left in the layout the next upload of this object expects and the slot's record of
  // that layout is the truth either way.
  if (!transition_image(res, cmd, slot, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        vk_res_aspect(slot->vkformat)))
  {
    snprintf(why, whySize, "the image refused its layout transition");
    res->counts.refused++;
    return 0;
  }
  memset(&sub, 0, sizeof(sub));
  sub.aspectMask = vk_res_aspect(slot->vkformat);
  sub.mipLevel = level;
  sub.baseArrayLayer = slot->depth ? 0u : slice;
  sub.layerCount = 1;
  memset(&copy, 0, sizeof(copy));
  copy.bufferOffset = 0;
  copy.bufferRowLength = rowTexels;
  copy.bufferImageHeight = compressed ? 4u * take : take;
  copy.imageSubresource = sub;
  copy.imageOffset.x = 0;
  copy.imageOffset.y = 0;
  copy.imageOffset.z = 0;
  copy.imageExtent.width = exW;
  copy.imageExtent.height = compressed ? 4u * take : take;
  copy.imageExtent.depth = 1;
  res->vkCmdCopyImageToBuffer(cmd, slot->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                              res->arena.buffer, 1, &copy);
  transition_image(res, cmd, slot, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, vk_res_aspect(slot->vkformat));
  // No mapping of the staging buffer and no vkMapMemory of the read-back range: the copy writes
  // straight into a mapping that has been open since the arena was made, so the only thing between
  // "the driver wrote it" and "we read it" is the queue. vkEndCommandBuffer + vkQueueSubmit +
  // vkQueueWaitIdle say that out loud; the mapped-range calls do not, and a read-back that answered
  // the staging buffer's OLD bytes (which is exactly what two of the box run's looked like) is what
  // skipping the wait would look like.
  if (!cmd_done(res, cmd, &r, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  memcpy(dst, res->arena.map, bytes);
  {
    u32 i, marked = 0;

    for (i = 0; i < bytes; i++)
    {
      if (((const unsigned char*)dst)[i] == (unsigned char)VK_RES_READBACK_MARKER)
      {
        marked++;
      }
    }
    if (marked == bytes)
    {
      // Every byte still the marker: nothing came back from the image at all. Say so - and count it,
      // so a run that reads back nothing is visible in the layer's own numbers.
      res->counts.readbacksEmpty++;
      snprintf(why, whySize, "the copy back answered no bytes at all (%u byte(s) of marker)", bytes);
      res->counts.readbacks++;
      res->counts.readbackBytes += bytes;
      if (bytes > res->counts.readPeak)
      {
        res->counts.readPeak = bytes;
      }
      if (got)
      {
        *got = bytes;
      }
      return 0;
    }
    if (marked)
    {
      res->counts.readbackPartial++;
    }
  }
  if (got)
  {
    *got = bytes;
  }
  res->counts.readbacks++;
  res->counts.readbackBytes += bytes;
  if (bytes > res->counts.readPeak)
  {
    res->counts.readPeak = bytes;
  }
  return 1;
}

// Calls the underlying readback buffer function while managing resource entry and exit.
int vk_res_readback_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                           void* dst, u32* got, char* why, size_t whySize)
{
  int r;

  res_enter();
  r = res_readback_buffer(res, slot, offset, len, dst, got, why, whySize);
  res_leave();
  return r;
}

// Reads bytes from a buffer at a specified offset and length, ensuring prior execution and checking buffer
// validity.
static int res_readback_buffer(struct vk_res* res, struct vk_res_slot* slot, u32 offset, u32 len,
                               void* dst, u32* got, char* why, size_t whySize)
{
  VkCommandBuffer cmd;
  VkBufferCopy region;

  if (got)
  {
    *got = 0;
  }
  // IW4x-32 (task 1075): as in res_readback - the batch that carries the bytes has to have run
  // before this one reads them back.
  if (!up_flush(res, 1, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  if (!slot->made || slot->isImage)
  {
    snprintf(why, whySize, "no VkBuffer behind this object");
    return 0;
  }
  if (!len || offset + len > slot->bytes || !arena_grow(res, len, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  cmd = begin_cmd(res);
  if (!cmd)
  {
    snprintf(why, whySize, "no command buffer");
    res->counts.refused++;
    return 0;
  }
  // The object's RANGE, not its beginning: reading back at an offset has to ask the driver for the
  // bytes AT that offset. Answering the start of the buffer for a request 128 bytes in is the same
  // mistake as a read-back that returns another object's bytes.
  memset(res->arena.map, VK_RES_READBACK_MARKER, len);
  region.srcOffset = offset;
  region.dstOffset = 0;
  region.size = len;
  res->vkCmdCopyBuffer(cmd, slot->buffer, res->arena.buffer, 1, &region);
  if (!cmd_done(res, cmd, NULL, why, whySize))
  {
    res->counts.refused++;
    return 0;
  }
  memcpy(dst, res->arena.map, len);
  if (got)
  {
    *got = len;
  }
  res->counts.readbacks++;
  res->counts.readbackBytes += len;
  if (len > res->counts.readPeak)
  {
    res->counts.readPeak = len;
  }
  return 1;
}

// Copies the global resource counts structure to the provided output structure.
void vk_res_counts(struct vk_res_counts* out)
{
  *out = g_res.counts;
}

// Prints resource usage statistics if any resource calls were recorded.
void vk_res_report(void)
{
  struct vk_res_counts c;
  u32 threads, cross, collisions;

  res_enter();
  c = g_res.counts;
  threads = g_resTidCount;
  cross = g_resCrossThread;
  collisions = g_resCollisions;
  res_leave();

  if (!c.made && !c.refused && !g_res.device)
  {
    return; // no resource call ever reached us: nothing to report
  }
  // threads / cross_thread / collisions: this layer is called from more than one thread of the run
  // (see the lock above), so the line says how many it served, how many calls came from anything but
  // the first one, and how often a call arrived while another thread was inside. With the lock the
  // last number is 0 and the test's bad build shows it non-zero - the witness of a race, not a guess
  // about the game.
  printf("vkdev res layer device \"%s\" live images %u buffers %u made %u refused %u uploads %u "
         "bytes %u peak_upload %u uploads_skipped %u readbacks %u empty %u partial %u bytes %u "
         "peak_readback %u staging %u object_bytes %u mem_blocks %u mem_own %u mem_stalls %u bad_commands %u validation %d "
         "threads %u cross_thread %u collisions %u%s%s%s\n",
         g_res.deviceName, c.images, c.buffers, c.made, c.refused, c.uploads, c.uploadBytes,
         c.uploadPeak, c.uploadsSkipped, c.readbacks, c.readbacksEmpty, c.readbackPartial,
         c.readbackBytes, c.readPeak, c.arenaBytes,
         c.objectBytes, c.memBlocks, c.memOwn, c.memStalls, g_res.refusedCmd, g_res.validation,
         threads, cross, collisions,
         g_resWhy[0] ? " why \"" : "", g_resWhy[0] ? g_resWhy : "", g_resWhy[0] ? "\"" : "");
  fflush(stdout);
}

// IW4x-32: which upload batch is open: a slot whose upSerial is near it was written this frame.
u64 vk_res_up_serial(struct vk_res* res)
{
  return res ? res->upSerial : 0u;
}
