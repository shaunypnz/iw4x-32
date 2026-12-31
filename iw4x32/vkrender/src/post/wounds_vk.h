#ifndef IW4X32_WOUNDS_VK_H
#define IW4X32_WOUNDS_VK_H
// IW4x-32: bullet wounds painted onto the bodies of the finished 3D picture, before the HUD.
//
// Each wound is a rectangle on the screen whose pixel shader reads the depth, finds the surface there, and darkens
// and reddens it. One colour attachment, loaded and stored; the depth is only read. The caller records every
// barrier: colour COLOR_ATTACHMENT_OPTIMAL, depth SHADER_READ_ONLY_OPTIMAL.

#include <stddef.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "wound.h"

#ifdef __cplusplus
extern "C" {
#endif

struct iw4x32_wounds_device
{
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
};

// How the picture was drawn: the four rows of the view projection, whose origin is the eye.
struct iw4x32_wounds_view
{
  float clip[4][4];
  float eye[3];
  VkViewport vp;
};

struct iw4x32_wounds_push
{
  float dx[4], dy[4], d1[4], d0[4], view[4], range[4], look[4], rect[4];
};

struct iw4x32_wounds_fn
{
  PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
  PFN_vkCreateShaderModule CreateShaderModule;
  PFN_vkDestroyShaderModule DestroyShaderModule;
  PFN_vkCreateSampler CreateSampler;
  PFN_vkDestroySampler DestroySampler;
  PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
  PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
  PFN_vkCreatePipelineLayout CreatePipelineLayout;
  PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
  PFN_vkCreateRenderPass CreateRenderPass;
  PFN_vkDestroyRenderPass DestroyRenderPass;
  PFN_vkCreateGraphicsPipelines CreateGraphicsPipelines;
  PFN_vkDestroyPipeline DestroyPipeline;
  PFN_vkCreateDescriptorPool CreateDescriptorPool;
  PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
  PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
  PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
  PFN_vkCreateImageView CreateImageView;
  PFN_vkDestroyImageView DestroyImageView;
  PFN_vkCreateFramebuffer CreateFramebuffer;
  PFN_vkDestroyFramebuffer DestroyFramebuffer;
  PFN_vkCmdBeginRenderPass CmdBeginRenderPass;
  PFN_vkCmdEndRenderPass CmdEndRenderPass;
  PFN_vkCmdBindPipeline CmdBindPipeline;
  PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
  PFN_vkCmdPushConstants CmdPushConstants;
  PFN_vkCmdSetViewport CmdSetViewport;
  PFN_vkCmdSetScissor CmdSetScissor;
  PFN_vkCmdDraw CmdDraw;
};

struct iw4x32_wounds
{
  struct iw4x32_wounds_device dev;
  struct iw4x32_wounds_fn fn;
  VkSampler sampler;
  VkDescriptorSetLayout setLayout;
  VkPipelineLayout layout;
  VkRenderPass pass;
  VkPipeline pipe;
  VkDescriptorPool pool;
  VkDescriptorSet set;
  VkImageView depthView; // the depth alone, without the stencil
  VkFramebuffer fb;
  uint32_t w, h;
  int ready;
};

// Can a shader read this depth format? Asked before the depth image is made (it needs the usage bit).
int iw4x32_wounds_depth_ok(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical,
                           VkFormat depth);

int iw4x32_wounds_init(struct iw4x32_wounds* fx, const struct iw4x32_wounds_device* dev, VkFormat color, char* err,
                       size_t errSize);
int iw4x32_wounds_size(struct iw4x32_wounds* fx, VkImageView color, VkImage depth, VkFormat depthFormat, uint32_t w,
                       uint32_t h, char* err, size_t errSize);

// What one wound hands its shaders; 0 when none of it is in the picture. Plain arithmetic, tested on its own.
int iw4x32_wounds_place(const struct iw4x32_wound* wound, const struct iw4x32_wounds_view* view,
                        struct iw4x32_wounds_push* push);

// Records them; the answer is how many were in the picture.
uint32_t iw4x32_wounds_record(struct iw4x32_wounds* fx, VkCommandBuffer cmd, const struct iw4x32_wound* wound,
                              uint32_t count, const struct iw4x32_wounds_view* view);

void iw4x32_wounds_drop(struct iw4x32_wounds* fx); // the framebuffer and the view; the queue must be idle

#ifdef __cplusplus
}
#endif

#endif
