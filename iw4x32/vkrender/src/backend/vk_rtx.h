#ifndef IW4X32_VK_RTX_H
#define IW4X32_VK_RTX_H
// IW4x-32: vk_rtx - ray-traced sun shadows, ambient occlusion and reflections on the renderer's own
// device (r_rtEffects, VK_KHR_ray_query).
//
// Three parts meet here:
//   the map      src/IW4x32Vk.cpp hands over the loaded map's triangles and its static models once
//                (vk_rtx_world); they become bottom level structures that live as long as the map does
//   what moves   the draws of the engine's own shadow pass name every player, weapon and vehicle that
//                casts a shadow, with its skinned vertices and its matrix (vk_rtx_caster); they are
//                built anew each frame
//   the pixels   vk_spirv.c links shaders/rtx_helper.glsl into the game's lighting shaders; this file
//                gives those draws their scene (descriptor set 1) and their numbers (vk_rtx_constants,
//                rows 240.. of the pixel shader's constant block, past what ps_3_0 can name)
//
// A device without ray queries answers 0 to everything here and draws what it always drew.

#include "../win32.h"

#include <vulkan/vulkan.h>

#include "vk_rtx_map.h"
#include "vk_spirv.h"

struct vk_res;
struct vk_draw_bind;

#define VK_RTX_SUN 1u
#define VK_RTX_AO 2u
#define VK_RTX_REFLECT 4u
#define VK_RTX_HISTORY 8u // not a setting: the draw may average its light over frames (vk_draw.c)
#define VK_RTX_READS 16u  // nor this: a blended draw, which takes over what the ground below it settled on

// ---- the device (vk_res.c) ----
// Ask for ray queries on a device about to be made: 1 = `info` carries the features, and the names in
// `ext` (count in *extCount, room for 8) grew by the extensions.
int vk_rtx_device_ask(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical,
                      const VkPhysicalDeviceFeatures* features, VkDeviceCreateInfo* info, const char** ext,
                      u32* extCount);
void vk_rtx_device_opened(int asked);
int vk_rtx_supported(void);
VkBufferUsageFlags vk_rtx_buffer_usage(void); // what a vertex / index buffer needs to be traced
const void* vk_rtx_memory_next(void);         // and its memory (VkMemoryAllocateInfo.pNext)

// ---- the frame (vk_draw.c, vk_target.c: the draw thread) ----
VkDescriptorSetLayout vk_rtx_set_layout(void); // VK_NULL_HANDLE without ray queries
u32 vk_rtx_live(void); // the effects this draw may use
void vk_rtx_caster(const struct vk_draw_bind* b, u64 pass, int indexed, u32 baseVertex, u32 startIndex,
                   u32 primCount); // pass: a name for the shadow map being drawn, never 0
int vk_rtx_built(void); // this frame's scene is recorded already
void vk_rtx_build(VkCommandBuffer cmd, u32 width, u32 height); // outside a render pass; the target's size
VkDescriptorSet vk_rtx_set(void);
void vk_rtx_constants(const struct vk_draw_bind* b, const VkViewport* vp);
void vk_rtx_present(void);           // the frame is over
void vk_rtx_image_gone(VkImage img); // the map's textures are being released: stop

#endif // IW4X32_VK_RTX_H
