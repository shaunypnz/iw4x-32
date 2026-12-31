// IW4x-32: scenefx_vk.c - SMAA and the HDR output as Vulkan compute passes. See scenefx_vk.h.
//

#include "scenefx_vk.h"
#include "scenefx_spv.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

struct fx_push
{
  int32_t size[4];
  float a[4];
  float b[4];
};

// Formats and writes a formatted error message to a provided buffer if the buffer and size are non-null.
static int fx_err(char* err, size_t errSize, const char* fmt, ...)
{
  if (err && errSize)
  {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, errSize, fmt, ap);
    va_end(ap);
  }
  return 0;
}

// Every entry point up front, so a missing one fails init by name instead of a frame later.
static int fx_resolve(struct iw4x32_scenefx* fx, char* err, size_t errSize)
{
  PFN_vkGetInstanceProcAddr gipa = fx->dev.gipa;

#define FX_FN(name)                                                                                            \
  fx->fn.name = (PFN_vk##name)gipa(fx->dev.instance, "vk" #name);                                              \
  if (!fx->fn.name)                                                                                            \
  {                                                                                                            \
    return fx_err(err, errSize, "vk%s is not exported", #name);                                                \
  }
  FX_FN(GetPhysicalDeviceFormatProperties)
  FX_FN(GetPhysicalDeviceMemoryProperties)
  FX_FN(CreateShaderModule)
  FX_FN(DestroyShaderModule)
  FX_FN(CreateSampler)
  FX_FN(DestroySampler)
  FX_FN(CreateDescriptorSetLayout)
  FX_FN(DestroyDescriptorSetLayout)
  FX_FN(CreatePipelineLayout)
  FX_FN(DestroyPipelineLayout)
  FX_FN(CreateComputePipelines)
  FX_FN(DestroyPipeline)
  FX_FN(CreateDescriptorPool)
  FX_FN(DestroyDescriptorPool)
  FX_FN(AllocateDescriptorSets)
  FX_FN(UpdateDescriptorSets)
  FX_FN(CreateImage)
  FX_FN(DestroyImage)
  FX_FN(GetImageMemoryRequirements)
  FX_FN(AllocateMemory)
  FX_FN(FreeMemory)
  FX_FN(BindImageMemory)
  FX_FN(CreateImageView)
  FX_FN(DestroyImageView)
  FX_FN(CmdPipelineBarrier)
  FX_FN(CmdBindPipeline)
  FX_FN(CmdBindDescriptorSets)
  FX_FN(CmdPushConstants)
  FX_FN(CmdDispatch)
#undef FX_FN
  return 1;
}

// Checks if a given format supports storage image, sampled image, and blit source features for the physical device.
static int fx_format(struct iw4x32_scenefx* fx, VkFormat format, const char* what, char* err, size_t errSize)
{
  const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                                    VK_FORMAT_FEATURE_BLIT_SRC_BIT;
  VkFormatProperties props;

  memset(&props, 0, sizeof(props));
  fx->fn.GetPhysicalDeviceFormatProperties(fx->dev.physical, format, &props);
  return (props.optimalTilingFeatures & need) == need ||
         fx_err(err, errSize, "the device cannot write %s images from a shader", what);
}

// Creates and returns a compute pipeline using provided shader code, which is needed to execute the post-processing
// effect.
static int fx_pipeline(struct iw4x32_scenefx* fx, const unsigned int* words, size_t count, VkPipeline* out, char* err,
                       size_t errSize)
{
  VkShaderModuleCreateInfo mi;
  VkComputePipelineCreateInfo info;
  VkShaderModule module = VK_NULL_HANDLE;
  VkResult r;

  memset(&mi, 0, sizeof(mi));
  mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  mi.codeSize = count * sizeof(unsigned int);
  mi.pCode = (const uint32_t*)words;
  if (fx->fn.CreateShaderModule(fx->dev.device, &mi, NULL, &module) != VK_SUCCESS)
  {
    return fx_err(err, errSize, "vkCreateShaderModule failed");
  }
  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  info.stage.module = module;
  info.stage.pName = "main";
  info.layout = fx->layout;
  r = fx->fn.CreateComputePipelines(fx->dev.device, VK_NULL_HANDLE, 1, &info, NULL, out);
  fx->fn.DestroyShaderModule(fx->dev.device, module, NULL);
  if (r != VK_SUCCESS)
  {
    *out = VK_NULL_HANDLE;
    return fx_err(err, errSize, "vkCreateComputePipelines failed (%d)", (int)r);
  }
  return 1;
}

// Initializes the scene effects structure by creating necessary Vulkan resources like samplers, descriptor sets,
// and pipelines.
int iw4x32_scenefx_init(struct iw4x32_scenefx* fx, const struct iw4x32_scenefx_device* dev, char* err, size_t errSize)
{
  VkSamplerCreateInfo si;
  VkDescriptorSetLayoutBinding b[4];
  VkDescriptorSetLayoutCreateInfo li;
  VkPushConstantRange push;
  VkPipelineLayoutCreateInfo pi;
  VkDescriptorPoolSize sizes[2];
  VkDescriptorPoolCreateInfo poolInfo;
  VkDescriptorSetLayout layouts[IW4X32_SCENEFX_PASSES];
  VkDescriptorSetAllocateInfo ai;
  uint32_t i;

  memset(fx, 0, sizeof(*fx));
  if (!dev || !dev->gipa || !dev->instance || !dev->physical || !dev->device)
  {
    return fx_err(err, errSize, "no device to build on");
  }
  fx->dev = *dev;
  if (!fx_resolve(fx, err, errSize) || !fx_format(fx, VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8", err, errSize) ||
      !fx_format(fx, VK_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16 float", err, errSize))
  {
    return 0;
  }

  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  si.magFilter = VK_FILTER_LINEAR;
  si.minFilter = VK_FILTER_LINEAR;
  si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  memset(b, 0, sizeof(b));
  for (i = 0; i < 4u; ++i)
  {
    b[i].binding = i;
    b[i].descriptorType = i < 3u ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[i].descriptorCount = 1;
    b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  }
  memset(&li, 0, sizeof(li));
  li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  li.bindingCount = 4;
  li.pBindings = b;
  memset(sizes, 0, sizeof(sizes));
  sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sizes[0].descriptorCount = 3u * IW4X32_SCENEFX_PASSES;
  sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  sizes[1].descriptorCount = IW4X32_SCENEFX_PASSES;
  memset(&poolInfo, 0, sizeof(poolInfo));
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.maxSets = IW4X32_SCENEFX_PASSES;
  poolInfo.poolSizeCount = 2;
  poolInfo.pPoolSizes = sizes;
  if (fx->fn.CreateSampler(dev->device, &si, NULL, &fx->sampler) != VK_SUCCESS ||
      fx->fn.CreateDescriptorSetLayout(dev->device, &li, NULL, &fx->setLayout) != VK_SUCCESS ||
      fx->fn.CreateDescriptorPool(dev->device, &poolInfo, NULL, &fx->pool) != VK_SUCCESS)
  {
    iw4x32_scenefx_close(fx);
    return fx_err(err, errSize, "the device refused a sampler, a set layout or a pool");
  }

  memset(&push, 0, sizeof(push));
  push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  push.size = sizeof(struct fx_push);
  memset(&pi, 0, sizeof(pi));
  pi.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pi.setLayoutCount = 1;
  pi.pSetLayouts = &fx->setLayout;
  pi.pushConstantRangeCount = 1;
  pi.pPushConstantRanges = &push;
  for (i = 0; i < IW4X32_SCENEFX_PASSES; ++i)
  {
    layouts[i] = fx->setLayout;
  }
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  ai.descriptorPool = fx->pool;
  ai.descriptorSetCount = IW4X32_SCENEFX_PASSES;
  ai.pSetLayouts = layouts;
  if (fx->fn.CreatePipelineLayout(dev->device, &pi, NULL, &fx->layout) != VK_SUCCESS ||
      fx->fn.AllocateDescriptorSets(dev->device, &ai, fx->set) != VK_SUCCESS)
  {
    iw4x32_scenefx_close(fx);
    return fx_err(err, errSize, "the device refused the pipeline layout or the sets");
  }
  if (!fx_pipeline(fx, iw4x32_spv_smaa_edge, IW4X32_SPV_SMAA_EDGE_WORDS, &fx->pipe[IW4X32_SCENEFX_EDGE], err,
                   errSize) ||
      !fx_pipeline(fx, iw4x32_spv_smaa_weight, IW4X32_SPV_SMAA_WEIGHT_WORDS, &fx->pipe[IW4X32_SCENEFX_WEIGHT], err,
                   errSize) ||
      !fx_pipeline(fx, iw4x32_spv_smaa_blend, IW4X32_SPV_SMAA_BLEND_WORDS, &fx->pipe[IW4X32_SCENEFX_BLEND], err,
                   errSize) ||
      !fx_pipeline(fx, iw4x32_spv_hdr, IW4X32_SPV_HDR_WORDS, &fx->pipe[IW4X32_SCENEFX_HDR], err, errSize))
  {
    iw4x32_scenefx_close(fx);
    return 0;
  }
  fx->ready = 1;
  return 1;
}

// Destroys and cleans up the view, image, and memory associated with a scene effect image structure.
static void fx_image_drop(struct iw4x32_scenefx* fx, struct iw4x32_scenefx_image* im)
{
  if (im->view)
  {
    fx->fn.DestroyImageView(fx->dev.device, im->view, NULL);
  }
  if (im->image)
  {
    fx->fn.DestroyImage(fx->dev.device, im->image, NULL);
  }
  if (im->memory)
  {
    fx->fn.FreeMemory(fx->dev.device, im->memory, NULL);
  }
  memset(im, 0, sizeof(*im));
}

// Creates and initializes a 2D image resource, which is needed if the image view is null or dimensions have
// changed.
static int fx_image_make(struct iw4x32_scenefx* fx, struct iw4x32_scenefx_image* im, VkFormat format, unsigned int w,
                         unsigned int h, char* err, size_t errSize)
{
  VkImageCreateInfo ci;
  VkImageViewCreateInfo vi;
  VkMemoryRequirements req;
  VkPhysicalDeviceMemoryProperties mem;
  VkMemoryAllocateInfo ai;
  uint32_t type = UINT32_MAX, i;

  if (im->view && im->w == w && im->h == h)
  {
    return 1;
  }
  fx_image_drop(fx, im);
  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = format;
  ci.extent.width = w;
  ci.extent.height = h;
  ci.extent.depth = 1;
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
             VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (fx->fn.CreateImage(fx->dev.device, &ci, NULL, &im->image) != VK_SUCCESS)
  {
    im->image = VK_NULL_HANDLE;
    return fx_err(err, errSize, "vkCreateImage failed for %ux%u", w, h);
  }
  fx->fn.GetImageMemoryRequirements(fx->dev.device, im->image, &req);
  fx->fn.GetPhysicalDeviceMemoryProperties(fx->dev.physical, &mem);
  for (i = 0; i < mem.memoryTypeCount; ++i)
  {
    if ((req.memoryTypeBits & (1u << i)) &&
        (type == UINT32_MAX || (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)))
    {
      type = i;
      if (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
      {
        break;
      }
    }
  }
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = type;
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = im->image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  if (type == UINT32_MAX || fx->fn.AllocateMemory(fx->dev.device, &ai, NULL, &im->memory) != VK_SUCCESS ||
      fx->fn.BindImageMemory(fx->dev.device, im->image, im->memory, 0) != VK_SUCCESS ||
      fx->fn.CreateImageView(fx->dev.device, &vi, NULL, &im->view) != VK_SUCCESS)
  {
    fx_image_drop(fx, im);
    return fx_err(err, errSize, "no memory for a %ux%u image", w, h);
  }
  im->w = w;
  im->h = h;
  return 1;
}

// A set's three inputs and its output. Every input is written: an unwritten descriptor a pipeline names is
// undefined behaviour even when the shader does not read it.
static void fx_bind(struct iw4x32_scenefx* fx, int pass, VkImageView in0, VkImageView in1, VkImageView in2,
                    VkImageView out)
{
  VkDescriptorImageInfo info[4];
  VkWriteDescriptorSet w[4];
  uint32_t i;

  memset(info, 0, sizeof(info));
  memset(w, 0, sizeof(w));
  info[0].imageView = in0;
  info[1].imageView = in1;
  info[2].imageView = in2;
  info[3].imageView = out;
  for (i = 0; i < 4u; ++i)
  {
    info[i].sampler = i < 3u ? fx->sampler : VK_NULL_HANDLE;
    info[i].imageLayout = i < 3u ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[i].dstSet = fx->set[pass];
    w[i].dstBinding = i;
    w[i].descriptorCount = 1;
    w[i].descriptorType = i < 3u ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[i].pImageInfo = &info[i];
  }
  fx->fn.UpdateDescriptorSets(fx->dev.device, 4, w, 0, NULL);
}

// Creates and binds necessary image views for scene effects, returning failure if any required resource creation
// fails.
int iw4x32_scenefx_size(struct iw4x32_scenefx* fx, VkImageView color, unsigned int w, unsigned int h, char* err,
                        size_t errSize)
{
  if (!fx->ready || !color || !w || !h)
  {
    return fx_err(err, errSize, "nothing to size the images for");
  }
  if (!fx_image_make(fx, &fx->edges, VK_FORMAT_R8G8B8A8_UNORM, w, h, err, errSize) ||
      !fx_image_make(fx, &fx->weights, VK_FORMAT_R8G8B8A8_UNORM, w, h, err, errSize) ||
      !fx_image_make(fx, &fx->scene, VK_FORMAT_R8G8B8A8_UNORM, w, h, err, errSize))
  {
    return 0;
  }
  fx_bind(fx, IW4X32_SCENEFX_EDGE, color, color, color, fx->edges.view);
  fx_bind(fx, IW4X32_SCENEFX_WEIGHT, fx->edges.view, fx->edges.view, fx->edges.view, fx->weights.view);
  fx_bind(fx, IW4X32_SCENEFX_BLEND, color, fx->weights.view, color, fx->scene.view);
  return 1;
}

// Checks for necessary inputs and creates a depth-and-stencil-attached HDR image view if all prerequisites are met.
int iw4x32_scenefx_hdr_size(struct iw4x32_scenefx* fx, VkImageView picture, VkImageView frame, unsigned int w,
                            unsigned int h, char* err, size_t errSize)
{
  if (!fx->ready || !picture || !frame || !fx->scene.view || !w || !h)
  {
    return fx_err(err, errSize, "nothing to size the output for");
  }
  if (!fx_image_make(fx, &fx->hdr, VK_FORMAT_R16G16B16A16_SFLOAT, w, h, err, errSize))
  {
    return 0;
  }
  fx_bind(fx, IW4X32_SCENEFX_HDR, picture, frame, fx->scene.view, fx->hdr.view);
  return 1;
}

// Inserts a pipeline barrier to synchronize image layout transitions and memory access between compute and transfer
// stages.
static void fx_barrier(struct iw4x32_scenefx* fx, VkCommandBuffer cmd, VkImage image, VkImageLayout from,
                       VkImageLayout to, VkAccessFlags src, VkAccessFlags dst)
{
  VkImageMemoryBarrier b;

  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = src;
  b.dstAccessMask = dst;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  b.subresourceRange.levelCount = 1;
  b.subresourceRange.layerCount = 1;
  // From UNDEFINED the old contents go, but last frame's reads of the image (a blit, a dispatch) come first
  fx->fn.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// Executes a compute shader pass, binding necessary resources and dispatching work groups to process the output
// image.
static void fx_run(struct iw4x32_scenefx* fx, VkCommandBuffer cmd, int pass, const struct iw4x32_scenefx_image* out,
                   const struct fx_push* push)
{
  fx_barrier(fx, cmd, out->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT);
  fx->fn.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fx->pipe[pass]);
  fx->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fx->layout, 0, 1, &fx->set[pass], 0, NULL);
  fx->fn.CmdPushConstants(cmd, fx->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(*push), push);
  fx->fn.CmdDispatch(cmd, (out->w + 7u) / 8u, (out->h + 7u) / 8u, 1);
}

// Executes three scene effects, writing and reading intermediate image data between them.
int iw4x32_scenefx_smaa(struct iw4x32_scenefx* fx, VkCommandBuffer cmd)
{
  struct fx_push push;

  if (!fx->ready || !fx->scene.view || !cmd)
  {
    return 0;
  }
  memset(&push, 0, sizeof(push));
  push.size[0] = (int32_t)fx->scene.w;
  push.size[1] = (int32_t)fx->scene.h;
  fx_run(fx, cmd, IW4X32_SCENEFX_EDGE, &fx->edges, &push);
  fx_barrier(fx, cmd, fx->edges.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
             VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
  fx_run(fx, cmd, IW4X32_SCENEFX_WEIGHT, &fx->weights, &push);
  fx_barrier(fx, cmd, fx->weights.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
             VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
  fx_run(fx, cmd, IW4X32_SCENEFX_BLEND, &fx->scene, &push);
  return 1;
}

// Prepares and executes a scene effect rendering pass using provided header data.
int iw4x32_scenefx_hdr_record(struct iw4x32_scenefx* fx, VkCommandBuffer cmd, const struct iw4x32_scenefx_hdr* how)
{
  struct fx_push push;

  if (!fx->ready || !fx->hdr.view || !cmd || !how)
  {
    return 0;
  }
  memset(&push, 0, sizeof(push));
  push.size[0] = (int32_t)fx->hdr.w;
  push.size[1] = (int32_t)fx->hdr.h;
  push.size[2] = how->pq;
  push.size[3] = how->hasScene;
  push.a[0] = how->paper;
  push.a[1] = how->peak > how->paper ? how->peak : how->paper;
  fx_run(fx, cmd, IW4X32_SCENEFX_HDR, &fx->hdr, &push);
  return 1;
}

// Releases image resources associated with the scene effects structure.
void iw4x32_scenefx_drop(struct iw4x32_scenefx* fx)
{
  if (!fx->dev.device || !fx->fn.DestroyImage)
  {
    return;
  }
  fx_image_drop(fx, &fx->edges);
  fx_image_drop(fx, &fx->weights);
  fx_image_drop(fx, &fx->scene);
  fx_image_drop(fx, &fx->hdr);
}

// Cleans up and releases all Vulkan resources associated with the scene effects structure.
void iw4x32_scenefx_close(struct iw4x32_scenefx* fx)
{
  VkDevice device = fx->dev.device;
  uint32_t i;

  if (device && fx->fn.CmdDispatch)
  {
    iw4x32_scenefx_drop(fx);
    for (i = 0; i < IW4X32_SCENEFX_PASSES; ++i)
    {
      if (fx->pipe[i])
      {
        fx->fn.DestroyPipeline(device, fx->pipe[i], NULL);
      }
    }
    if (fx->layout)
    {
      fx->fn.DestroyPipelineLayout(device, fx->layout, NULL);
    }
    if (fx->pool)
    {
      fx->fn.DestroyDescriptorPool(device, fx->pool, NULL);
    }
    if (fx->setLayout)
    {
      fx->fn.DestroyDescriptorSetLayout(device, fx->setLayout, NULL);
    }
    if (fx->sampler)
    {
      fx->fn.DestroySampler(device, fx->sampler, NULL);
    }
  }
  memset(fx, 0, sizeof(*fx));
}
