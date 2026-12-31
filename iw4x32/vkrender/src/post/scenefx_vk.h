#ifndef IW4X32_SCENEFX_VK_H
#define IW4X32_SCENEFX_VK_H
// IW4x-32: the two compute effects that need to know where the 3D scene ends and the HUD begins.
//
//   SMAA  scene -> edges -> weights -> blended scene, at render size, before the HUD is drawn
//   HDR   finished picture (+ the scene without its HUD) -> PQ or scRGB at window size, at present
//
// Both share this module's `scene` image: SMAA's result is in it, and the HDR pass reads it back to tell
// the world from the HUD. With SMAA off the caller copies the drawn scene into it instead.
//
// The caller owns every image but the module's own four and records all the barriers of its images. Inputs
// are SHADER_READ_ONLY_OPTIMAL. `scene` and `hdr` are left in GENERAL by record; layouts are in the calls.

#include <stddef.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

struct iw4x32_scenefx_device
{
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
};

struct iw4x32_scenefx_image
{
  VkImage image;
  VkDeviceMemory memory;
  VkImageView view;
  unsigned int w, h;
};

struct iw4x32_scenefx_hdr
{
  int pq;       // 1: HDR10 (ST 2084, BT.2020); 0: scRGB (linear, 1.0 = 80 nits)
  int hasScene; // `scene` holds this frame without its HUD
  float paper;  // nits
  float peak;   // nits
};

struct iw4x32_scenefx_fn
{
  PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
  PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
  PFN_vkCreateShaderModule CreateShaderModule;
  PFN_vkDestroyShaderModule DestroyShaderModule;
  PFN_vkCreateSampler CreateSampler;
  PFN_vkDestroySampler DestroySampler;
  PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
  PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
  PFN_vkCreatePipelineLayout CreatePipelineLayout;
  PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
  PFN_vkCreateComputePipelines CreateComputePipelines;
  PFN_vkDestroyPipeline DestroyPipeline;
  PFN_vkCreateDescriptorPool CreateDescriptorPool;
  PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
  PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
  PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
  PFN_vkCreateImage CreateImage;
  PFN_vkDestroyImage DestroyImage;
  PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
  PFN_vkAllocateMemory AllocateMemory;
  PFN_vkFreeMemory FreeMemory;
  PFN_vkBindImageMemory BindImageMemory;
  PFN_vkCreateImageView CreateImageView;
  PFN_vkDestroyImageView DestroyImageView;
  PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
  PFN_vkCmdBindPipeline CmdBindPipeline;
  PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
  PFN_vkCmdPushConstants CmdPushConstants;
  PFN_vkCmdDispatch CmdDispatch;
};

enum
{
  IW4X32_SCENEFX_EDGE,
  IW4X32_SCENEFX_WEIGHT,
  IW4X32_SCENEFX_BLEND,
  IW4X32_SCENEFX_HDR,
  IW4X32_SCENEFX_PASSES
};

struct iw4x32_scenefx
{
  struct iw4x32_scenefx_device dev;
  struct iw4x32_scenefx_fn fn;
  VkSampler sampler; // linear, clamp to edge
  VkDescriptorSetLayout setLayout; // 0..2 sampled, 3 storage
  VkPipelineLayout layout;
  VkPipeline pipe[IW4X32_SCENEFX_PASSES];
  VkDescriptorPool pool;
  VkDescriptorSet set[IW4X32_SCENEFX_PASSES];
  struct iw4x32_scenefx_image edges, weights, scene; // render size
  struct iw4x32_scenefx_image hdr;                   // window size, R16G16B16A16_SFLOAT
  int ready;
};

int iw4x32_scenefx_init(struct iw4x32_scenefx* fx, const struct iw4x32_scenefx_device* dev, char* err, size_t errSize);

// The render-size images, and SMAA's sets pointed at the drawn colour. The queue must be idle.
int iw4x32_scenefx_size(struct iw4x32_scenefx* fx, VkImageView color, unsigned int w, unsigned int h, char* err,
                        size_t errSize);

// color (as given to _size) must be SHADER_READ_ONLY_OPTIMAL. `scene` ends in GENERAL with the result.
int iw4x32_scenefx_smaa(struct iw4x32_scenefx* fx, VkCommandBuffer cmd);

// The window-size image, and the HDR set pointed at its inputs. The queue must be idle. `picture` may be `frame`.
int iw4x32_scenefx_hdr_size(struct iw4x32_scenefx* fx, VkImageView picture, VkImageView frame, unsigned int w,
                            unsigned int h, char* err, size_t errSize);

// picture, frame and `scene` must be SHADER_READ_ONLY_OPTIMAL. `hdr` ends in GENERAL with the result.
int iw4x32_scenefx_hdr_record(struct iw4x32_scenefx* fx, VkCommandBuffer cmd, const struct iw4x32_scenefx_hdr* how);

void iw4x32_scenefx_drop(struct iw4x32_scenefx* fx); // the images; the queue must be idle
void iw4x32_scenefx_close(struct iw4x32_scenefx* fx);

#ifdef __cplusplus
}
#endif

#endif
