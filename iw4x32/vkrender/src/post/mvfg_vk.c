// IW4x-32: mvfg_vk.c - MVFG frame generation as Vulkan compute passes. See mvfg_vk.h.
//
// Ported from larp's crates/larp-gpu/src/mvfg.rs (GPL-3.0-or-later).

#include "mvfg_vk.h"
#include "mvfg_spv.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef char iw4x32_mvfg_push_is_64_bytes[sizeof(struct iw4x32_mvfg_push) == IW4X32_MVFG_PUSH_BYTES ? 1 : -1];
typedef char iw4x32_mvfg_passes_match[IW4X32_SPV_MVFG_PASSES == IW4X32_MVFG_PASSES ? 1 : -1];

// IW4x-32 (mvfg p3): the init sequence writes one short line to stdout before each stage. The
// RX 570 box's first mvfg run hung before the console could say where; a flushed breadcrumb per
// stage says it now - the last line in the log names the stage the machine is inside of. It costs
// a dozen lines once, on a path that runs at CreateDevice, not per frame.
static void mvfg_stage(const char* what)
{
  printf("mvfg init: %s\n", what);
  fflush(stdout);
}

// Formats and writes a formatted error message into a provided character buffer if the buffer and size are
// non-null.
static int mvfg_err(char* err, size_t errSize, const char* fmt, ...)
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

// Retrieves function pointers for various Vulkan API calls, which is needed to use the functions.
static int mvfg_resolve(struct iw4x32_mvfg_vk* m, char* err, size_t errSize)
{
  PFN_vkGetInstanceProcAddr gipa = m->dev.gipa;

#define MVFG_FN(name)                                                                                          \
  m->fn.name = (PFN_vk##name)gipa(m->dev.instance, "vk" #name);                                              \
  if (!m->fn.name)                                                                                             \
  {                                                                                                            \
    return mvfg_err(err, errSize, "mvfg: vk%s is not exported", #name);                                        \
  }
  MVFG_FN(GetPhysicalDeviceFormatProperties)
  MVFG_FN(GetPhysicalDeviceMemoryProperties)
  MVFG_FN(CreateShaderModule)
  MVFG_FN(DestroyShaderModule)
  MVFG_FN(CreateSampler)
  MVFG_FN(DestroySampler)
  MVFG_FN(CreateDescriptorSetLayout)
  MVFG_FN(DestroyDescriptorSetLayout)
  MVFG_FN(CreatePipelineLayout)
  MVFG_FN(DestroyPipelineLayout)
  MVFG_FN(CreateComputePipelines)
  MVFG_FN(DestroyPipeline)
  MVFG_FN(CreateDescriptorPool)
  MVFG_FN(DestroyDescriptorPool)
  MVFG_FN(AllocateDescriptorSets)
  MVFG_FN(UpdateDescriptorSets)
  MVFG_FN(CreateImage)
  MVFG_FN(DestroyImage)
  MVFG_FN(GetImageMemoryRequirements)
  MVFG_FN(CreateBuffer)
  MVFG_FN(DestroyBuffer)
  MVFG_FN(GetBufferMemoryRequirements)
  MVFG_FN(BindBufferMemory)
  MVFG_FN(AllocateMemory)
  MVFG_FN(FreeMemory)
  MVFG_FN(BindImageMemory)
  MVFG_FN(CreateImageView)
  MVFG_FN(DestroyImageView)
  MVFG_FN(CmdPipelineBarrier)
  MVFG_FN(CmdBindPipeline)
  MVFG_FN(CmdBindDescriptorSets)
  MVFG_FN(CmdPushConstants)
  MVFG_FN(CmdDispatch)
#undef MVFG_FN
  return 1;
}

// Finds and allocates device local memory matching specified requirements for the module.
static int mvfg_memory(struct iw4x32_mvfg_vk* m, VkMemoryRequirements req, VkDeviceMemory* out, const char* what,
                       char* err, size_t errSize)
{
  VkPhysicalDeviceMemoryProperties mem;
  VkMemoryAllocateInfo alloc;
  uint32_t type = UINT32_MAX, i;

  m->fn.GetPhysicalDeviceMemoryProperties(m->dev.physical, &mem);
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
      type = i;
    }
  }
  if (type == UINT32_MAX)
  {
    return mvfg_err(err, errSize, "mvfg: no memory type for %s", what);
  }
  memset(&alloc, 0, sizeof(alloc));
  alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  alloc.allocationSize = req.size;
  alloc.memoryTypeIndex = type;
  if (m->fn.AllocateMemory(m->dev.device, &alloc, NULL, out) != VK_SUCCESS)
  {
    *out = VK_NULL_HANDLE;
    return mvfg_err(err, errSize, "mvfg: vkAllocateMemory failed for %s (%llu bytes)", what,
                    (unsigned long long)req.size);
  }
  return 1;
}

// Creates, allocates memory for, and creates a view for a 2D storage image.
static int mvfg_work(struct iw4x32_mvfg_vk* m, struct iw4x32_mvfg_work* w, unsigned int width, unsigned int height,
                     const char* what, char* err, size_t errSize)
{
  VkImageCreateInfo info;
  VkImageViewCreateInfo viewInfo;
  VkMemoryRequirements req;

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = IW4X32_MVFG_WORK_FORMAT;
  info.extent.width = width;
  info.extent.height = height;
  info.extent.depth = 1;
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = VK_IMAGE_USAGE_STORAGE_BIT;
  info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (m->fn.CreateImage(m->dev.device, &info, NULL, &w->image) != VK_SUCCESS)
  {
    return mvfg_err(err, errSize, "mvfg: vkCreateImage failed for %s (%ux%u)", what, width, height);
  }
  m->fn.GetImageMemoryRequirements(m->dev.device, w->image, &req);
  if (!mvfg_memory(m, req, &w->memory, what, err, errSize))
  {
    return 0;
  }
  if (m->fn.BindImageMemory(m->dev.device, w->image, w->memory, 0) != VK_SUCCESS)
  {
    return mvfg_err(err, errSize, "mvfg: vkBindImageMemory failed for %s", what);
  }
  memset(&viewInfo, 0, sizeof(viewInfo));
  viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  viewInfo.image = w->image;
  viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
  viewInfo.format = IW4X32_MVFG_WORK_FORMAT;
  viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  viewInfo.subresourceRange.levelCount = 1;
  viewInfo.subresourceRange.layerCount = 1;
  if (m->fn.CreateImageView(m->dev.device, &viewInfo, NULL, &w->view) != VK_SUCCESS)
  {
    return mvfg_err(err, errSize, "mvfg: vkCreateImageView failed for %s", what);
  }
  w->w = width;
  w->h = height;
  return 1;
}

// Destroys associated view, image, and memory resources held by the work structure.
static void mvfg_drop_work(struct iw4x32_mvfg_vk* m, struct iw4x32_mvfg_work* w)
{
  if (w->view)
  {
    m->fn.DestroyImageView(m->dev.device, w->view, NULL);
  }
  if (w->image)
  {
    m->fn.DestroyImage(m->dev.device, w->image, NULL);
  }
  if (w->memory)
  {
    m->fn.FreeMemory(m->dev.device, w->memory, NULL);
  }
  memset(w, 0, sizeof(*w));
}

// Makes a descriptor set layout for a compute shader from a list of descriptor types.
static int mvfg_set_layout(struct iw4x32_mvfg_vk* m, const VkDescriptorType* types, uint32_t count,
                           VkDescriptorSetLayout* out, char* err, size_t errSize)
{
  VkDescriptorSetLayoutBinding bindings[9];
  VkDescriptorSetLayoutCreateInfo info;
  uint32_t i;

  memset(bindings, 0, sizeof(bindings));
  for (i = 0; i < count; ++i)
  {
    bindings[i].binding = i;
    bindings[i].descriptorType = types[i];
    bindings[i].descriptorCount = 1;
    bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  }
  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  info.bindingCount = count;
  info.pBindings = bindings;
  if (m->fn.CreateDescriptorSetLayout(m->dev.device, &info, NULL, out) != VK_SUCCESS)
  {
    return mvfg_err(err, errSize, "mvfg: vkCreateDescriptorSetLayout failed");
  }
  return 1;
}

// Updates a descriptor set to bind a storage image view to a specified binding.
static void mvfg_write_storage(struct iw4x32_mvfg_vk* m, VkDescriptorSet set, uint32_t binding, VkImageView view)
{
  VkDescriptorImageInfo image;
  VkWriteDescriptorSet write;

  memset(&image, 0, sizeof(image));
  image.imageView = view;
  image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
  memset(&write, 0, sizeof(write));
  write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  write.dstSet = set;
  write.dstBinding = binding;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  write.pImageInfo = &image;
  m->fn.UpdateDescriptorSets(m->dev.device, 1, &write, 0, NULL);
}

// Initializes all necessary Vulkan resources like samplers, layouts, pipelines, and image/buffer memory for the
// mod.
int iw4x32_mvfg_vk_init(struct iw4x32_mvfg_vk* m, const struct iw4x32_mvfg_vk_device* dev, unsigned int outW,
                        unsigned int outH, unsigned int renderW, unsigned int renderH, char* err, size_t errSize)
{
  static const VkDescriptorType set0[9] = {
      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
      VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
  };
  static const VkDescriptorType set1[2] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
  static const VkDescriptorType set2[1] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
  VkFormatProperties props;
  VkSamplerCreateInfo samplerInfo;
  VkPushConstantRange push;
  VkPipelineLayoutCreateInfo layoutInfo;
  VkDescriptorPoolSize sizes[3];
  VkDescriptorPoolCreateInfo poolInfo;
  VkDescriptorSetLayout layouts[IW4X32_MVFG_SLOTS + IW4X32_MVFG_LEVELS + IW4X32_MVFG_MOST];
  VkDescriptorSet sets[IW4X32_MVFG_SLOTS + IW4X32_MVFG_LEVELS + IW4X32_MVFG_MOST];
  VkDescriptorSetAllocateInfo allocInfo;
  VkBufferCreateInfo bufInfo;
  VkMemoryRequirements req;
  unsigned int i, w, h;

  memset(m, 0, sizeof(*m));
  if (!dev || !dev->gipa || !dev->instance || !dev->physical || !dev->device)
  {
    return mvfg_err(err, errSize, "mvfg: no device to build on");
  }
  if (!outW || !outH || !renderW || !renderH)
  {
    return mvfg_err(err, errSize, "mvfg: init needs four non-zero sizes");
  }
  m->dev = *dev;
  mvfg_stage("begin");
  if (!mvfg_resolve(m, err, errSize))
  {
    return 0;
  }
  m->fn.GetPhysicalDeviceFormatProperties(m->dev.physical, IW4X32_MVFG_WORK_FORMAT, &props);
  if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
  {
    return mvfg_err(err, errSize, "mvfg: R16G16B16A16_SFLOAT is not a storage format here");
  }
  m->fn.GetPhysicalDeviceFormatProperties(m->dev.physical, IW4X32_MVFG_OUTPUT_FORMAT, &props);
  if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT))
  {
    return mvfg_err(err, errSize, "mvfg: R8G8B8A8_UNORM is not a storage format here");
  }
  m->outW = outW;
  m->outH = outH;
  m->renderW = renderW;
  m->renderH = renderH;

  mvfg_stage("sampler and layouts");
  memset(&samplerInfo, 0, sizeof(samplerInfo));
  samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  samplerInfo.magFilter = VK_FILTER_LINEAR;
  samplerInfo.minFilter = VK_FILTER_LINEAR;
  samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (m->fn.CreateSampler(m->dev.device, &samplerInfo, NULL, &m->sampler) != VK_SUCCESS)
  {
    iw4x32_mvfg_vk_close(m);
    return mvfg_err(err, errSize, "mvfg: vkCreateSampler failed");
  }

  if (!mvfg_set_layout(m, set0, 9, &m->setLayout[0], err, errSize) ||
      !mvfg_set_layout(m, set1, 2, &m->setLayout[1], err, errSize) ||
      !mvfg_set_layout(m, set2, 1, &m->setLayout[2], err, errSize))
  {
    iw4x32_mvfg_vk_close(m);
    return 0;
  }
  memset(&push, 0, sizeof(push));
  push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  push.size = IW4X32_MVFG_PUSH_BYTES;
  memset(&layoutInfo, 0, sizeof(layoutInfo));
  layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  layoutInfo.setLayoutCount = 3;
  layoutInfo.pSetLayouts = m->setLayout;
  layoutInfo.pushConstantRangeCount = 1;
  layoutInfo.pPushConstantRanges = &push;
  if (m->fn.CreatePipelineLayout(m->dev.device, &layoutInfo, NULL, &m->layout) != VK_SUCCESS)
  {
    iw4x32_mvfg_vk_close(m);
    return mvfg_err(err, errSize, "mvfg: vkCreatePipelineLayout failed");
  }

  mvfg_stage("7 compute pipelines");
  for (i = 0; i < IW4X32_MVFG_PASSES; ++i)
  {
    VkShaderModuleCreateInfo moduleInfo;
    VkComputePipelineCreateInfo info;
    VkShaderModule module = VK_NULL_HANDLE;
    VkResult res;

    memset(&moduleInfo, 0, sizeof(moduleInfo));
    moduleInfo.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    moduleInfo.codeSize = iw4x32_spv_mvfg_words[i] * sizeof(unsigned int);
    moduleInfo.pCode = (const uint32_t*)iw4x32_spv_mvfg[i];
    if (m->fn.CreateShaderModule(m->dev.device, &moduleInfo, NULL, &module) != VK_SUCCESS)
    {
      iw4x32_mvfg_vk_close(m);
      return mvfg_err(err, errSize, "mvfg: vkCreateShaderModule failed for pass %u", i);
    }
    memset(&info, 0, sizeof(info));
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "main";
    info.layout = m->layout;
    res = m->fn.CreateComputePipelines(m->dev.device, VK_NULL_HANDLE, 1, &info, NULL, &m->pipeline[i]);
    m->fn.DestroyShaderModule(m->dev.device, module, NULL);
    if (res != VK_SUCCESS)
    {
      m->pipeline[i] = VK_NULL_HANDLE;
      iw4x32_mvfg_vk_close(m);
      return mvfg_err(err, errSize, "mvfg: vkCreateComputePipelines failed for pass %u (%d)", i, (int)res);
    }
  }

  // The work: the dilated motion at render size, and the pyramid (larp: each level half the one before, rounded up).
  mvfg_stage("work images");
  if (!mvfg_work(m, &m->dilated, renderW, renderH, "the dilated motion", err, errSize))
  {
    iw4x32_mvfg_vk_close(m);
    return 0;
  }
  w = renderW;
  h = renderH;
  for (i = 0; i <= IW4X32_MVFG_LEVELS; ++i)
  {
    if (i > 0)
    {
      w = (w + 1u) / 2u;
      h = (h + 1u) / 2u;
      w = w ? w : 1u;
      h = h ? h : 1u;
    }
    if (!mvfg_work(m, &m->level[i], w, h, "a motion level", err, errSize))
    {
      iw4x32_mvfg_vk_close(m);
      return 0;
    }
  }
  mvfg_stage("scatter keys buffer");
  memset(&bufInfo, 0, sizeof(bufInfo));
  bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bufInfo.size = (VkDeviceSize)renderW * renderH * 4u;
  bufInfo.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
  if (m->fn.CreateBuffer(m->dev.device, &bufInfo, NULL, &m->keys) != VK_SUCCESS)
  {
    iw4x32_mvfg_vk_close(m);
    return mvfg_err(err, errSize, "mvfg: vkCreateBuffer failed for the scatter keys");
  }
  m->fn.GetBufferMemoryRequirements(m->dev.device, m->keys, &req);
  if (!mvfg_memory(m, req, &m->keysMemory, "the scatter keys", err, errSize) ||
      m->fn.BindBufferMemory(m->dev.device, m->keys, m->keysMemory, 0) != VK_SUCCESS)
  {
    iw4x32_mvfg_vk_close(m);
    return mvfg_err(err, errSize, "mvfg: the scatter keys' memory");
  }

  mvfg_stage("descriptor pool and sets");
  memset(sizes, 0, sizeof(sizes));
  sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sizes[0].descriptorCount = 6u * IW4X32_MVFG_SLOTS;
  sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  sizes[1].descriptorCount = 2u * IW4X32_MVFG_SLOTS + 2u * IW4X32_MVFG_LEVELS + IW4X32_MVFG_MOST;
  sizes[2].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  sizes[2].descriptorCount = IW4X32_MVFG_SLOTS;
  memset(&poolInfo, 0, sizeof(poolInfo));
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.maxSets = IW4X32_MVFG_SLOTS + IW4X32_MVFG_LEVELS + IW4X32_MVFG_MOST;
  poolInfo.poolSizeCount = 3;
  poolInfo.pPoolSizes = sizes;
  if (m->fn.CreateDescriptorPool(m->dev.device, &poolInfo, NULL, &m->pool) != VK_SUCCESS)
  {
    iw4x32_mvfg_vk_close(m);
    return mvfg_err(err, errSize, "mvfg: vkCreateDescriptorPool failed");
  }
  for (i = 0; i < IW4X32_MVFG_SLOTS; ++i)
  {
    layouts[i] = m->setLayout[0];
  }
  for (i = 0; i < IW4X32_MVFG_LEVELS; ++i)
  {
    layouts[IW4X32_MVFG_SLOTS + i] = m->setLayout[1];
  }
  for (i = 0; i < IW4X32_MVFG_MOST; ++i)
  {
    layouts[IW4X32_MVFG_SLOTS + IW4X32_MVFG_LEVELS + i] = m->setLayout[2];
  }
  memset(&allocInfo, 0, sizeof(allocInfo));
  allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  allocInfo.descriptorPool = m->pool;
  allocInfo.descriptorSetCount = poolInfo.maxSets;
  allocInfo.pSetLayouts = layouts;
  if (m->fn.AllocateDescriptorSets(m->dev.device, &allocInfo, sets) != VK_SUCCESS)
  {
    iw4x32_mvfg_vk_close(m);
    return mvfg_err(err, errSize, "mvfg: vkAllocateDescriptorSets failed");
  }
  memcpy(m->inputs, sets, sizeof(m->inputs));
  memcpy(m->pairs, sets + IW4X32_MVFG_SLOTS, sizeof(m->pairs));
  memcpy(m->outputs, sets + IW4X32_MVFG_SLOTS + IW4X32_MVFG_LEVELS, sizeof(m->outputs));
  for (i = 0; i < IW4X32_MVFG_LEVELS; ++i)
  {
    mvfg_write_storage(m, m->pairs[i], 0, m->level[i].view);
    mvfg_write_storage(m, m->pairs[i], 1, m->level[i + 1].view);
  }
  m->fresh = 1;
  m->ready = 1;
  mvfg_stage("ready");
  return 1;
}

// Checks if the provided side structure contains valid and appropriately sized data relative to the main structure.
static int mvfg_side_ok(const struct iw4x32_mvfg_vk* m, const struct iw4x32_mvfg_side* s)
{
  return s && s->picture && s->depth && s->vectors && s->renderW && s->renderH && s->renderW <= m->renderW &&
         s->renderH <= m->renderH;
}

// Updates descriptor sets with image and buffer information for the mod's inputs.
int iw4x32_mvfg_vk_inputs(struct iw4x32_mvfg_vk* m, unsigned int slot, const struct iw4x32_mvfg_side* a,
                          const struct iw4x32_mvfg_side* b, char* err, size_t errSize)
{
  VkDescriptorImageInfo images[9];
  VkDescriptorBufferInfo keys;
  VkWriteDescriptorSet writes[9];
  VkImageView sampled[6];
  unsigned int i;

  if (!m->ready)
  {
    return mvfg_err(err, errSize, "mvfg: inputs before a successful init");
  }
  if (slot >= IW4X32_MVFG_SLOTS)
  {
    return mvfg_err(err, errSize, "mvfg: slot %u of %u", slot, IW4X32_MVFG_SLOTS);
  }
  if (!mvfg_side_ok(m, a) || !mvfg_side_ok(m, b))
  {
    return mvfg_err(err, errSize, "mvfg: a side without its three views, or rendered larger than %ux%u", m->renderW,
                    m->renderH);
  }
  sampled[0] = a->picture;
  sampled[1] = b->picture;
  sampled[2] = b->depth;
  sampled[3] = b->vectors;
  sampled[4] = a->depth;
  sampled[5] = a->vectors;

  memset(images, 0, sizeof(images));
  memset(writes, 0, sizeof(writes));
  for (i = 0; i < 9; ++i)
  {
    writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[i].dstSet = m->inputs[slot];
    writes[i].dstBinding = i;
    writes[i].descriptorCount = 1;
    if (i < 6)
    {
      images[i].sampler = m->sampler;
      images[i].imageView = sampled[i];
      images[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[i].pImageInfo = &images[i];
    }
    else if (i == 7)
    {
      keys.buffer = m->keys;
      keys.offset = 0;
      keys.range = VK_WHOLE_SIZE;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[i].pBufferInfo = &keys;
    }
    else
    {
      images[i].imageView = i == 6 ? m->dilated.view : m->level[0].view;
      images[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      writes[i].pImageInfo = &images[i];
    }
  }
  m->fn.UpdateDescriptorSets(m->dev.device, 9, writes, 0, NULL);
  m->a[slot] = *a;
  m->b[slot] = *b;
  m->slotReady[slot] = 1;
  return 1;
}

// Sets the image that a generated frame is written to.
int iw4x32_mvfg_vk_output(struct iw4x32_mvfg_vk* m, unsigned int index, VkImageView view, char* err, size_t errSize)
{
  if (!m->ready)
  {
    return mvfg_err(err, errSize, "mvfg: output before a successful init");
  }
  if (index >= IW4X32_MVFG_MOST || !view)
  {
    return mvfg_err(err, errSize, "mvfg: output %u of %u, or no view", index, IW4X32_MVFG_MOST);
  }
  mvfg_write_storage(m, m->outputs[index], 0, view);
  m->outputReady[index] = 1;
  return 1;
}

// Populates an output structure with rendering parameters based on input slot data and provided configuration
// settings.
void iw4x32_mvfg_vk_push(const struct iw4x32_mvfg_vk* m, unsigned int slot, unsigned int k, unsigned int count,
                         const struct iw4x32_mvfg_params* params, struct iw4x32_mvfg_push* out)
{
  const struct iw4x32_mvfg_side* a = &m->a[slot % IW4X32_MVFG_SLOTS];
  const struct iw4x32_mvfg_side* b = &m->b[slot % IW4X32_MVFG_SLOTS];

  memset(out, 0, sizeof(*out));
  out->rsz[0] = b->renderW;
  out->rsz[1] = b->renderH;
  // larp: with no frame before, A's size and scale are B's
  out->rszA[0] = params->noHistory ? b->renderW : a->renderW;
  out->rszA[1] = params->noHistory ? b->renderH : a->renderH;
  out->osz[0] = m->outW;
  out->osz[1] = m->outH;
  out->vscale[0] = b->vectorScale[0];
  out->vscale[1] = b->vectorScale[1];
  out->vscaleA[0] = params->noHistory ? b->vectorScale[0] : a->vectorScale[0];
  out->vscaleA[1] = params->noHistory ? b->vectorScale[1] : a->vectorScale[1];
  out->t = (float)(k + 1u) / (float)(count + 1u);
  out->flags = params->rulesOff & IW4X32_MVFG_RULES;
  if (params->depthInverted)
  {
    out->flags |= IW4X32_MVFG_F_DEPTH_INVERTED;
  }
  if (params->noHistory)
  {
    out->flags |= IW4X32_MVFG_F_SHOW_B;
  }
  out->nearp = params->nearPlane;
  out->farp = params->farPlane;
}

// Inserts a memory barrier to synchronize shader writes with subsequent shader reads and writes.
static void mvfg_barrier(struct iw4x32_mvfg_vk* m, VkCommandBuffer cmd)
{
  VkMemoryBarrier barrier;

  memset(&barrier, 0, sizeof(barrier));
  barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  m->fn.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1,
                           &barrier, 0, NULL, 0, NULL);
}

// Inserts image memory barriers to transition image layouts for subsequent compute shader reads and writes.
static void mvfg_first_use(struct iw4x32_mvfg_vk* m, VkCommandBuffer cmd)
{
  VkImageMemoryBarrier barriers[IW4X32_MVFG_LEVELS + 2];
  unsigned int i, n = 0;

  memset(barriers, 0, sizeof(barriers));
  for (i = 0; i <= IW4X32_MVFG_LEVELS + 1u; ++i)
  {
    VkImageMemoryBarrier* b = &barriers[n++];
    b->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b->dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    b->oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b->newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b->image = i == 0 ? m->dilated.image : m->level[i - 1].image;
    b->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b->subresourceRange.levelCount = 1;
    b->subresourceRange.layerCount = 1;
  }
  m->fn.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0,
                           NULL, n, barriers);
  m->fresh = 0;
}

// Binds the pipeline, descriptor sets, and push constants, then dispatches a compute shader pass, followed by a
// barrier.
static void mvfg_dispatch(struct iw4x32_mvfg_vk* m, VkCommandBuffer cmd, unsigned int pass,
                          const struct iw4x32_mvfg_push* push, VkDescriptorSet pair, unsigned int w, unsigned int h)
{
  m->fn.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m->pipeline[pass]);
  m->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m->layout, 1, 1, &pair, 0, NULL);
  m->fn.CmdPushConstants(cmd, m->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, IW4X32_MVFG_PUSH_BYTES, push);
  m->fn.CmdDispatch(cmd, (w + IW4X32_MVFG_GROUP - 1u) / IW4X32_MVFG_GROUP, (h + IW4X32_MVFG_GROUP - 1u) / IW4X32_MVFG_GROUP,
                    1);
  mvfg_barrier(m, cmd);
}

// Records the sequence of compute dispatches needed to process multiple image slots for a multi-view frame
// generation pass.
int iw4x32_mvfg_vk_record(struct iw4x32_mvfg_vk* m, VkCommandBuffer cmd, unsigned int slot, unsigned int count,
                          const struct iw4x32_mvfg_params* params)
{
  struct iw4x32_mvfg_push push;
  unsigned int k, l, rw, rh;
  int showB;

  if (!m->ready || !cmd || !params || slot >= IW4X32_MVFG_SLOTS || !m->slotReady[slot] || count == 0 ||
      count > IW4X32_MVFG_MOST)
  {
    return 0;
  }
  for (k = 0; k < count; ++k)
  {
    if (!m->outputReady[k])
    {
      return 0;
    }
  }
  showB = params->noHistory != 0;
  rw = m->b[slot].renderW;
  rh = m->b[slot].renderH;

  if (m->fresh)
  {
    mvfg_first_use(m, cmd);
  }
  mvfg_barrier(m, cmd); // after whatever this queue ran before: the work images are about to be written again
  m->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m->layout, 0, 1, &m->inputs[slot], 0, NULL);
  m->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m->layout, 2, 1, &m->outputs[0], 0, NULL);

  iw4x32_mvfg_vk_push(m, slot, 0, count, params, &push);
  if (!showB)
  {
    mvfg_dispatch(m, cmd, IW4X32_MVFG_PREP, &push, m->pairs[0], rw, rh);
  }
  for (k = 0; k < count; ++k)
  {
    iw4x32_mvfg_vk_push(m, slot, k, count, params, &push);
    m->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m->layout, 2, 1, &m->outputs[k], 0, NULL);
    if (!showB)
    {
      mvfg_dispatch(m, cmd, IW4X32_MVFG_CLEAR, &push, m->pairs[0], rw, rh);
      mvfg_dispatch(m, cmd, IW4X32_MVFG_KEYS, &push, m->pairs[0], rw, rh);
      mvfg_dispatch(m, cmd, IW4X32_MVFG_SCATTER, &push, m->pairs[0], rw, rh);
      for (l = 0; l < IW4X32_MVFG_LEVELS; ++l)
      {
        push.level = l;
        mvfg_dispatch(m, cmd, IW4X32_MVFG_DOWN, &push, m->pairs[l], m->level[l + 1].w, m->level[l + 1].h);
      }
      for (l = IW4X32_MVFG_LEVELS; l-- > 0;)
      {
        push.level = l;
        mvfg_dispatch(m, cmd, IW4X32_MVFG_UP, &push, m->pairs[l], m->level[l].w, m->level[l].h);
      }
      push.level = 0;
    }
    mvfg_dispatch(m, cmd, IW4X32_MVFG_RESOLVE, &push, m->pairs[0], m->outW, m->outH);
    m->generated++;
  }
  return 1;
}

// Cleans up all allocated Vulkan resources associated with the structure.
void iw4x32_mvfg_vk_close(struct iw4x32_mvfg_vk* m)
{
  VkDevice device = m->dev.device;
  unsigned int i;

  if (!device || !m->fn.DestroyPipeline)
  {
    memset(m, 0, sizeof(*m));
    return;
  }
  if (m->pool)
  {
    m->fn.DestroyDescriptorPool(device, m->pool, NULL);
  }
  for (i = 0; i < IW4X32_MVFG_PASSES; ++i)
  {
    if (m->pipeline[i])
    {
      m->fn.DestroyPipeline(device, m->pipeline[i], NULL);
    }
  }
  if (m->layout)
  {
    m->fn.DestroyPipelineLayout(device, m->layout, NULL);
  }
  for (i = 0; i < 3; ++i)
  {
    if (m->setLayout[i])
    {
      m->fn.DestroyDescriptorSetLayout(device, m->setLayout[i], NULL);
    }
  }
  if (m->sampler)
  {
    m->fn.DestroySampler(device, m->sampler, NULL);
  }
  mvfg_drop_work(m, &m->dilated);
  for (i = 0; i <= IW4X32_MVFG_LEVELS; ++i)
  {
    mvfg_drop_work(m, &m->level[i]);
  }
  if (m->keys)
  {
    m->fn.DestroyBuffer(device, m->keys, NULL);
  }
  if (m->keysMemory)
  {
    m->fn.FreeMemory(device, m->keysMemory, NULL);
  }
  memset(m, 0, sizeof(*m));
}
