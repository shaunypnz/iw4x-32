#ifndef IW4X32_FSR1_VK_H
#define IW4X32_FSR1_VK_H
// IW4x-32: AMD FSR 1 on Vulkan - EASU (upscale) then RCAS (sharpen), two compute passes.
//
//
// What r_upscaler fsr1 needs from the renderer once step 2 has a scene target of its own: the scene at
// render size in, the display-size frame out. The pass owns only what sits BETWEEN its two halves (the
// EASU image, the sampler, two pipelines and their descriptor sets); the scene image and the output
// image are the caller's, so the same pass serves the x64 DLL's device (vkrender_vk.c) and a headless
// probe (tools/fsr1_probe.c) without knowing which one it is in.
//
// That is also why it takes a device and not a struct vk_backend: the backend is the native loader's SDL
// shape, and the DLL does not have one. Every entry point comes through the given vkGetInstanceProcAddr,
// as everywhere else in this renderer: nothing here links a Vulkan library.
//
// The constants are not computed here. SceneUpscale::EasuCon and SceneUpscale::RcasCon already answer AMD's
// FsrEasuCon()/FsrRcasCon() words (A_CPU, UpscaleCon.cpp) for the D3D9 pass; the caller hands the same
// words in, so the two backends cannot disagree about what a setting means.
//
// Layout contract of iw4x32_fsr1_vk_record():
//   in:  the input image is in SHADER_READ_ONLY_OPTIMAL and its writes are visible to compute reads;
//        the output image is in GENERAL and nothing still reads or writes it.
//   out: the output is still GENERAL, written by the compute stage; the caller's next barrier makes
//        it visible to whatever reads it (a blit to the swapchain, the UI pass).
// The EASU image in between is the pass's own business, and record() keeps its barriers.

#include <stddef.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// The push block both shaders declare (Fsr1Push): easu0..3, rcas, outSize - six uvec4.
#define IW4X32_FSR1_PUSH_BYTES 96u
// One invocation writes four pixels of a 16x16 tile; a group is 64 invocations.
#define IW4X32_FSR1_TILE 16u

// The formats the pass is built for. The output must be a storage image, so it is never the swapchain's
// BGRA: the caller blits it there. The EASU image is half floats so RCAS sharpens what EASU made rather
// than what an 8-bit rounding made of it.
#define IW4X32_FSR1_OUTPUT_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define IW4X32_FSR1_EASU_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT

// The device the pass is built on. Borrowed: the pass destroys only what it created.
struct iw4x32_fsr1_vk_device
{
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
};

// FsrEasuCon()'s sixteen words and FsrRcasCon()'s four, as SceneUpscale::EasuCon / SceneUpscale::RcasCon answer
// them (EasuCon's float[4][4] is the same bits: memcpy it in).
struct iw4x32_fsr1_con
{
  uint32_t easu[16];
  uint32_t rcas[4];
};

struct iw4x32_fsr1_vk_fn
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

struct iw4x32_fsr1_vk
{
  struct iw4x32_fsr1_vk_device dev;
  struct iw4x32_fsr1_vk_fn fn;

  VkSampler samplerLinear; // clamp-to-edge, what EASU's gathers read the scene through
  VkSampler samplerPoint; // clamp-to-edge, nearest: RCAS only fetches texels, so no filter is asked of FP16
  VkDescriptorSetLayout dsLayout; // binding 0: sampled input, binding 1: storage output
  VkPipelineLayout layout; // the one layout of both pipelines, so one push serves both
  VkPipeline easu;
  VkPipeline rcas;
  VkDescriptorPool dsPool;
  VkDescriptorSet easuSet; // scene -> EASU image
  VkDescriptorSet rcasSet; // EASU image -> output

  VkImage mid; // EASU's output at display size, RCAS' input
  VkDeviceMemory midMemory;
  VkImageView midView;

  unsigned int inW, inH, outW, outH; // as bound
  unsigned int recorded; // frames recorded since init
  int ready; // init succeeded
  int bound; // bind succeeded for the sizes above
};

// Build the sampler, the layouts and both pipelines. Checks that the device can use the two formats as
// the pass uses them. On failure everything built so far is released and `err` names the step.
int iw4x32_fsr1_vk_init(struct iw4x32_fsr1_vk* fsr, const struct iw4x32_fsr1_vk_device* dev, char* err,
                        size_t errSize);

// Point the pass at a scene view (render size) and an output view (display size, IW4X32_FSR1_OUTPUT_FORMAT,
// created with STORAGE usage), and (re)make the EASU image for that display size. Call again after a
// resize; the device must be idle with respect to frames this pass recorded before.
int iw4x32_fsr1_vk_bind(struct iw4x32_fsr1_vk* fsr, VkImageView input, unsigned int inW, unsigned int inH,
                        VkImageView output, unsigned int outW, unsigned int outH, char* err, size_t errSize);

// Record both passes into `cmd` (see the layout contract above). A pass that is not bound records nothing
// and returns 0.
int iw4x32_fsr1_vk_record(struct iw4x32_fsr1_vk* fsr, VkCommandBuffer cmd, const struct iw4x32_fsr1_con* con);

// The groups one pass dispatches for `outW` x `outH`: ceil(n / 16) each way.
void iw4x32_fsr1_vk_groups(unsigned int outW, unsigned int outH, unsigned int* gx, unsigned int* gy);

// Release everything the pass created (safe twice, safe after a failed init or bind).
void iw4x32_fsr1_vk_close(struct iw4x32_fsr1_vk* fsr);

#ifdef __cplusplus
}
#endif

#endif
