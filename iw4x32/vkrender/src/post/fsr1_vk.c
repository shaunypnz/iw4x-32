// IW4x-32: fsr1_vk.c - AMD FSR 1 (EASU, then RCAS) as two Vulkan compute passes. See fsr1_vk.h.
//

#include "fsr1_vk.h"
#include "fsr1_spv.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// Formats and writes a formatted error message to a provided character buffer if the buffer and size are valid.
static int fsr1_err(char* err, size_t errSize, const char* fmt, ...)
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

// Resolve every entry point up front, so a missing one fails init by name instead of a frame later.
static int fsr1_resolve(struct iw4x32_fsr1_vk* fsr, char* err, size_t errSize)
{
  PFN_vkGetInstanceProcAddr gipa = fsr->dev.gipa;

#define FSR1_FN(name)                                                                                          \
  fsr->fn.name = (PFN_vk##name)gipa(fsr->dev.instance, "vk" #name);                                         \
  if (!fsr->fn.name)                                                                                           \
  {                                                                                                            \
    return fsr1_err(err, errSize, "fsr1: vk%s is not exported", #name);                                        \
  }
  FSR1_FN(GetPhysicalDeviceFormatProperties)
  FSR1_FN(GetPhysicalDeviceMemoryProperties)
  FSR1_FN(CreateShaderModule)
  FSR1_FN(DestroyShaderModule)
  FSR1_FN(CreateSampler)
  FSR1_FN(DestroySampler)
  FSR1_FN(CreateDescriptorSetLayout)
  FSR1_FN(DestroyDescriptorSetLayout)
  FSR1_FN(CreatePipelineLayout)
  FSR1_FN(DestroyPipelineLayout)
  FSR1_FN(CreateComputePipelines)
  FSR1_FN(DestroyPipeline)
  FSR1_FN(CreateDescriptorPool)
  FSR1_FN(DestroyDescriptorPool)
  FSR1_FN(AllocateDescriptorSets)
  FSR1_FN(UpdateDescriptorSets)
  FSR1_FN(CreateImage)
  FSR1_FN(DestroyImage)
  FSR1_FN(GetImageMemoryRequirements)
  FSR1_FN(AllocateMemory)
  FSR1_FN(FreeMemory)
  FSR1_FN(BindImageMemory)
  FSR1_FN(CreateImageView)
  FSR1_FN(DestroyImageView)
  FSR1_FN(CmdPipelineBarrier)
  FSR1_FN(CmdBindPipeline)
  FSR1_FN(CmdBindDescriptorSets)
  FSR1_FN(CmdPushConstants)
  FSR1_FN(CmdDispatch)
#undef FSR1_FN
  return 1;
}

// Checks if the physical device supports the required tiling features for a given format.
static int fsr1_format(struct iw4x32_fsr1_vk* fsr, VkFormat format, VkFormatFeatureFlags need, const char* what,
                       char* err, size_t errSize)
{
  VkFormatProperties props;

  memset(&props, 0, sizeof(props));
  fsr->fn.GetPhysicalDeviceFormatProperties(fsr->dev.physical, format, &props);
  if ((props.optimalTilingFeatures & need) != need)
  {
    return fsr1_err(err, errSize, "fsr1: the device cannot use %s as it needs (features 0x%x of 0x%x)", what,
                    (unsigned int)(props.optimalTilingFeatures & need), (unsigned int)need);
  }
  return 1;
}

// Creates a compute pipeline by first creating a shader module from provided words and then using that module to
// create the pipeline.
static int fsr1_pipeline(struct iw4x32_fsr1_vk* fsr, const unsigned int* words, size_t wordCount, VkPipeline* out,
                         const char* what, char* err, size_t errSize)
{
  VkShaderModuleCreateInfo moduleInfo;
  VkComputePipelineCreateInfo info;
  VkShaderModule module = VK_NULL_HANDLE;
  VkResult res;

  memset(&moduleInfo, 0, sizeof(moduleInfo));
  moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  moduleInfo.codeSize = wordCount * sizeof(unsigned int);
  moduleInfo.pCode = (const uint32_t*)words;
  if (fsr->fn.CreateShaderModule(fsr->dev.device, &moduleInfo, NULL, &module) != VK_SUCCESS)
  {
    return fsr1_err(err, errSize, "fsr1: vkCreateShaderModule failed for %s", what);
  }

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
  info.stage.module = module;
  info.stage.pName = "main";
  info.layout = fsr->layout;
  res = fsr->fn.CreateComputePipelines(fsr->dev.device, VK_NULL_HANDLE, 1, &info, NULL, out);
  fsr->fn.DestroyShaderModule(fsr->dev.device, module, NULL);
  if (res != VK_SUCCESS)
  {
    *out = VK_NULL_HANDLE;
    return fsr1_err(err, errSize, "fsr1: vkCreateComputePipelines failed for %s (%d)", what, (int)res);
  }
  return 1;
}

// Creates and returns a Vulkan sampler object with specified filtering and addressing modes.
static int fsr1_sampler(struct iw4x32_fsr1_vk* fsr, VkFilter filter, VkSampler* out, char* err, size_t errSize)
{
  VkSamplerCreateInfo info;

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  info.magFilter = filter;
  info.minFilter = filter;
  info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  info.maxLod = 0.0f;
  if (fsr->fn.CreateSampler(fsr->dev.device, &info, NULL, out) != VK_SUCCESS)
  {
    return fsr1_err(err, errSize, "fsr1: vkCreateSampler failed");
  }
  return 1;
}

// Initializes all necessary Vulkan resources for FSR1, including layouts, pipelines, and descriptor sets.
int iw4x32_fsr1_vk_init(struct iw4x32_fsr1_vk* fsr, const struct iw4x32_fsr1_vk_device* dev, char* err,
                        size_t errSize)
{
  VkDescriptorSetLayoutBinding bindings[2];
  VkDescriptorSetLayoutCreateInfo dslInfo;
  VkPushConstantRange push;
  VkPipelineLayoutCreateInfo layoutInfo;
  VkDescriptorPoolSize sizes[2];
  VkDescriptorPoolCreateInfo poolInfo;
  VkDescriptorSetLayout setLayouts[2];
  VkDescriptorSetAllocateInfo allocInfo;
  VkDescriptorSet sets[2];

  memset(fsr, 0, sizeof(*fsr));
  if (!dev || !dev->gipa || !dev->instance || !dev->physical || !dev->device)
  {
    return fsr1_err(err, errSize, "fsr1: no device to build on");
  }
  fsr->dev = *dev;
  if (!fsr1_resolve(fsr, err, errSize))
  {
    return 0;
  }
  if (!fsr1_format(fsr, IW4X32_FSR1_OUTPUT_FORMAT, VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT, "R8G8B8A8_UNORM storage",
                   err, errSize) ||
      !fsr1_format(fsr, IW4X32_FSR1_EASU_FORMAT,
                   VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT,
                   "R16G16B16A16_SFLOAT storage + sampled", err, errSize))
  {
    return 0;
  }

  if (!fsr1_sampler(fsr, VK_FILTER_LINEAR, &fsr->samplerLinear, err, errSize) ||
      !fsr1_sampler(fsr, VK_FILTER_NEAREST, &fsr->samplerPoint, err, errSize))
  {
    iw4x32_fsr1_vk_close(fsr);
    return 0;
  }

  memset(bindings, 0, sizeof(bindings));
  bindings[0].binding = 0;
  bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  bindings[0].descriptorCount = 1;
  bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  bindings[1].binding = 1;
  bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  bindings[1].descriptorCount = 1;
  bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  memset(&dslInfo, 0, sizeof(dslInfo));
  dslInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  dslInfo.bindingCount = 2;
  dslInfo.pBindings = bindings;
  if (fsr->fn.CreateDescriptorSetLayout(fsr->dev.device, &dslInfo, NULL, &fsr->dsLayout) != VK_SUCCESS)
  {
    iw4x32_fsr1_vk_close(fsr);
    return fsr1_err(err, errSize, "fsr1: vkCreateDescriptorSetLayout failed");
  }

  memset(&push, 0, sizeof(push));
  push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  push.offset = 0;
  push.size = IW4X32_FSR1_PUSH_BYTES;
  memset(&layoutInfo, 0, sizeof(layoutInfo));
  layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  layoutInfo.setLayoutCount = 1;
  layoutInfo.pSetLayouts = &fsr->dsLayout;
  layoutInfo.pushConstantRangeCount = 1;
  layoutInfo.pPushConstantRanges = &push;
  if (fsr->fn.CreatePipelineLayout(fsr->dev.device, &layoutInfo, NULL, &fsr->layout) != VK_SUCCESS)
  {
    iw4x32_fsr1_vk_close(fsr);
    return fsr1_err(err, errSize, "fsr1: vkCreatePipelineLayout failed");
  }

  if (!fsr1_pipeline(fsr, iw4x32_spv_fsr1_easu, IW4X32_SPV_FSR1_EASU_WORDS, &fsr->easu, "EASU", err, errSize) ||
      !fsr1_pipeline(fsr, iw4x32_spv_fsr1_rcas, IW4X32_SPV_FSR1_RCAS_WORDS, &fsr->rcas, "RCAS", err, errSize))
  {
    iw4x32_fsr1_vk_close(fsr);
    return 0;
  }

  memset(sizes, 0, sizeof(sizes));
  sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sizes[0].descriptorCount = 2;
  sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  sizes[1].descriptorCount = 2;
  memset(&poolInfo, 0, sizeof(poolInfo));
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.maxSets = 2;
  poolInfo.poolSizeCount = 2;
  poolInfo.pPoolSizes = sizes;
  if (fsr->fn.CreateDescriptorPool(fsr->dev.device, &poolInfo, NULL, &fsr->dsPool) != VK_SUCCESS)
  {
    iw4x32_fsr1_vk_close(fsr);
    return fsr1_err(err, errSize, "fsr1: vkCreateDescriptorPool failed");
  }
  setLayouts[0] = fsr->dsLayout;
  setLayouts[1] = fsr->dsLayout;
  memset(&allocInfo, 0, sizeof(allocInfo));
  allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  allocInfo.descriptorPool = fsr->dsPool;
  allocInfo.descriptorSetCount = 2;
  allocInfo.pSetLayouts = setLayouts;
  if (fsr->fn.AllocateDescriptorSets(fsr->dev.device, &allocInfo, sets) != VK_SUCCESS)
  {
    iw4x32_fsr1_vk_close(fsr);
    return fsr1_err(err, errSize, "fsr1: vkAllocateDescriptorSets failed");
  }
  fsr->easuSet = sets[0];
  fsr->rcasSet = sets[1];
  fsr->ready = 1;
  return 1;
}

// Cleans up and releases the image view, image, and memory associated with the mid-view.
static void fsr1_drop_mid(struct iw4x32_fsr1_vk* fsr)
{
  if (fsr->midView)
  {
    fsr->fn.DestroyImageView(fsr->dev.device, fsr->midView, NULL);
  }
  if (fsr->mid)
  {
    fsr->fn.DestroyImage(fsr->dev.device, fsr->mid, NULL);
  }
  if (fsr->midMemory)
  {
    fsr->fn.FreeMemory(fsr->dev.device, fsr->midMemory, NULL);
  }
  fsr->midView = VK_NULL_HANDLE;
  fsr->mid = VK_NULL_HANDLE;
  fsr->midMemory = VK_NULL_HANDLE;
  fsr->bound = 0;
}

// Creates, allocates memory for, and creates a view of a 2D image resource.
static int fsr1_make_mid(struct iw4x32_fsr1_vk* fsr, unsigned int w, unsigned int h, char* err, size_t errSize)
{
  VkImageCreateInfo info;
  VkMemoryRequirements req;
  VkPhysicalDeviceMemoryProperties mem;
  VkMemoryAllocateInfo alloc;
  VkImageViewCreateInfo viewInfo;
  uint32_t type = UINT32_MAX;
  uint32_t i;

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = IW4X32_FSR1_EASU_FORMAT;
  info.extent.width = w;
  info.extent.height = h;
  info.extent.depth = 1;
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (fsr->fn.CreateImage(fsr->dev.device, &info, NULL, &fsr->mid) != VK_SUCCESS)
  {
    return fsr1_err(err, errSize, "fsr1: vkCreateImage failed for the %ux%u EASU image", w, h);
  }

  fsr->fn.GetImageMemoryRequirements(fsr->dev.device, fsr->mid, &req);
  fsr->fn.GetPhysicalDeviceMemoryProperties(fsr->dev.physical, &mem);
  for (i = 0; i < mem.memoryTypeCount; ++i)
  {
    if ((req.memoryTypeBits & (1u << i)) && (mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
    {
      type = i;
      break;
    }
  }
  for (i = 0; type == UINT32_MAX && i < mem.memoryTypeCount; ++i)
  {
    if (req.memoryTypeBits & (1u << i))
    {
      type = i; // no device-local type the image accepts (a CPU device): any type it accepts
    }
  }
  if (type == UINT32_MAX)
  {
    return fsr1_err(err, errSize, "fsr1: no memory type for the EASU image");
  }
  memset(&alloc, 0, sizeof(alloc));
  alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  alloc.allocationSize = req.size;
  alloc.memoryTypeIndex = type;
  if (fsr->fn.AllocateMemory(fsr->dev.device, &alloc, NULL, &fsr->midMemory) != VK_SUCCESS)
  {
    return fsr1_err(err, errSize, "fsr1: vkAllocateMemory failed for the EASU image (%llu bytes)",
                    (unsigned long long)req.size);
  }
  if (fsr->fn.BindImageMemory(fsr->dev.device, fsr->mid, fsr->midMemory, 0) != VK_SUCCESS)
  {
    return fsr1_err(err, errSize, "fsr1: vkBindImageMemory failed for the EASU image");
  }

  memset(&viewInfo, 0, sizeof(viewInfo));
  viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewInfo.image = fsr->mid;
  viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.format = IW4X32_FSR1_EASU_FORMAT;
  viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.subresourceRange.levelCount = 1;
  viewInfo.subresourceRange.layerCount = 1;
  if (fsr->fn.CreateImageView(fsr->dev.device, &viewInfo, NULL, &fsr->midView) != VK_SUCCESS)
  {
    return fsr1_err(err, errSize, "fsr1: vkCreateImageView failed for the EASU image");
  }
  return 1;
}

// Sets up and updates descriptor sets for the FSR1 effect using provided input and output image views.
int iw4x32_fsr1_vk_bind(struct iw4x32_fsr1_vk* fsr, VkImageView input, unsigned int inW, unsigned int inH,
                        VkImageView output, unsigned int outW, unsigned int outH, char* err, size_t errSize)
{
  VkDescriptorImageInfo images[4];
  VkWriteDescriptorSet writes[4];
  unsigned int i;

  if (!fsr->ready)
  {
    return fsr1_err(err, errSize, "fsr1: bind before a successful init");
  }
  if (!input || !output || !inW || !inH || !outW || !outH)
  {
    return fsr1_err(err, errSize, "fsr1: bind needs both views and four non-zero sizes");
  }
  if (fsr->mid && (fsr->outW != outW || fsr->outH != outH))
  {
    fsr1_drop_mid(fsr);
  }
  fsr->bound = 0;
  if (!fsr->mid && !fsr1_make_mid(fsr, outW, outH, err, errSize))
  {
    fsr1_drop_mid(fsr);
    return 0;
  }

  memset(images, 0, sizeof(images));
  images[0].sampler = fsr->samplerLinear;
  images[0].imageView = input;
  images[0].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  images[1].imageView = fsr->midView;
  images[1].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
  images[2].sampler = fsr->samplerPoint;
  images[2].imageView = fsr->midView;
  images[2].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  images[3].imageView = output;
  images[3].imageLayout = VK_IMAGE_LAYOUT_GENERAL;

  memset(writes, 0, sizeof(writes));
  for (i = 0; i < 4; ++i)
  {
    writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i].dstSet = i < 2 ? fsr->easuSet : fsr->rcasSet;
    writes[i].dstBinding = i & 1u;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = (i & 1u) ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[i].pImageInfo = &images[i];
  }
  fsr->fn.UpdateDescriptorSets(fsr->dev.device, 4, writes, 0, NULL);

  fsr->inW = inW;
  fsr->inH = inH;
  fsr->outW = outW;
  fsr->outH = outH;
  fsr->bound = 1;
  return 1;
}

// Calculates the number of tile groups required for the output width and height.
void iw4x32_fsr1_vk_groups(unsigned int outW, unsigned int outH, unsigned int* gx, unsigned int* gy)
{
  *gx = (outW + IW4X32_FSR1_TILE - 1u) / IW4X32_FSR1_TILE;
  *gy = (outH + IW4X32_FSR1_TILE - 1u) / IW4X32_FSR1_TILE;
}

// Inserts a memory barrier to synchronize image layout and access between compute shader stages.
static void fsr1_mid_barrier(struct iw4x32_fsr1_vk* fsr, VkCommandBuffer cmd, VkImageLayout from, VkImageLayout to,
                             VkAccessFlags srcAccess, VkAccessFlags dstAccess)
{
  VkImageMemoryBarrier barrier;

  memset(&barrier, 0, sizeof(barrier));
  barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  barrier.srcAccessMask = srcAccess;
  barrier.dstAccessMask = dstAccess;
  barrier.oldLayout = from;
  barrier.newLayout = to;
  barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  barrier.image = fsr->mid;
  barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  barrier.subresourceRange.levelCount = 1;
  barrier.subresourceRange.layerCount = 1;
  fsr->fn.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0,
                             NULL, 0, NULL, 1, &barrier);
}

// Records compute dispatches to process image data using provided constants and pipeline states.
int iw4x32_fsr1_vk_record(struct iw4x32_fsr1_vk* fsr, VkCommandBuffer cmd, const struct iw4x32_fsr1_con* con)
{
  uint32_t push[IW4X32_FSR1_PUSH_BYTES / 4u];
  unsigned int gx, gy;

  if (!fsr->ready || !fsr->bound || !cmd || !con)
  {
    return 0;
  }
  memset(push, 0, sizeof(push));
  memcpy(push, con->easu, sizeof(con->easu));
  memcpy(push + 16, con->rcas, sizeof(con->rcas));
  push[20] = fsr->outW;
  push[21] = fsr->outH;
  iw4x32_fsr1_vk_groups(fsr->outW, fsr->outH, &gx, &gy);

  // The EASU image's last contents are not wanted (UNDEFINED discards them); the stage dependency still
  // orders this frame's writes after the previous frame's RCAS reads of it.
  fsr1_mid_barrier(fsr, cmd, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT);

  fsr->fn.CmdPushConstants(cmd, fsr->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, IW4X32_FSR1_PUSH_BYTES, push);
  fsr->fn.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr->easu);
  fsr->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr->layout, 0, 1, &fsr->easuSet, 0, NULL);
  fsr->fn.CmdDispatch(cmd, gx, gy, 1);

  fsr1_mid_barrier(fsr, cmd, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);

  // Same layout, so the push above is still the one RCAS reads.
  fsr->fn.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr->rcas);
  fsr->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fsr->layout, 0, 1, &fsr->rcasSet, 0, NULL);
  fsr->fn.CmdDispatch(cmd, gx, gy, 1);

  fsr->recorded++;
  return 1;
}

// Cleans up and releases all Vulkan resources associated with the structure.
void iw4x32_fsr1_vk_close(struct iw4x32_fsr1_vk* fsr)
{
  VkDevice device = fsr->dev.device;

  if (!device || !fsr->fn.DestroyPipeline)
  {
    memset(fsr, 0, sizeof(*fsr));
    return;
  }
  fsr1_drop_mid(fsr);
  if (fsr->dsPool)
  {
    fsr->fn.DestroyDescriptorPool(device, fsr->dsPool, NULL); // frees both sets
  }
  if (fsr->easu)
  {
    fsr->fn.DestroyPipeline(device, fsr->easu, NULL);
  }
  if (fsr->rcas)
  {
    fsr->fn.DestroyPipeline(device, fsr->rcas, NULL);
  }
  if (fsr->layout)
  {
    fsr->fn.DestroyPipelineLayout(device, fsr->layout, NULL);
  }
  if (fsr->dsLayout)
  {
    fsr->fn.DestroyDescriptorSetLayout(device, fsr->dsLayout, NULL);
  }
  if (fsr->samplerLinear)
  {
    fsr->fn.DestroySampler(device, fsr->samplerLinear, NULL);
  }
  if (fsr->samplerPoint)
  {
    fsr->fn.DestroySampler(device, fsr->samplerPoint, NULL);
  }
  memset(fsr, 0, sizeof(*fsr));
}
