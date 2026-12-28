// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap's Vulkan half - see bloom_vk.h.
//
//
// One set layout for every pass (0..2 sampled, 3 storage - the scenefx module's shape with one
// spare sampled slot), six pipelines (prefilter, downsample, upsample, and the tonemap's three
// variants), five mips at half the frame and below, four accumulation images beside them, and one
// full-size composite. The chain: prefilter the frame through a soft-knee threshold into mip 0,
// 13-tap down four times, 9-tap tent back up four times - each up reads the level below's
// accumulation and this level's light and writes THIS level's accumulation, so no image is ever
// read and written in the same dispatch - then the composite reads the frame and the top
// accumulation and writes frame + bloom*intensity through the selected curve. Every barrier of the
// module's own images is recorded here; the caller's frame colour goes in SHADER_READ_ONLY_OPTIMAL
// and `out` comes back in GENERAL.
//
// Vulkan entry points come from the backend's vkGetInstanceProcAddr, exactly as the scenefx module
// does it: which Vulkan loader the run really used stays visible to the checks.

#include "bloom_vk.h"
#include "bloom_tonemap_spv.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// Same helper shape as the scenefx module's: resolve or fail the step with the entry point's name.
static void* bloom_sym(struct iw4x32_bloom* fx, const char* name)
{
  PFN_vkVoidFunction fn = VK_NULL_HANDLE;

  if (fx->dev.gipa)
  {
    fn = fx->dev.gipa(fx->dev.instance, name);
    if (!fn)
    {
      fn = fx->dev.gipa(VK_NULL_HANDLE, name);
    }
  }
  return (void*)fn;
}

#define BLOOM_FN(type, name)                                                                                  \
  type name = (type)bloom_sym(fx, #name);                                                                   \
  if (!name)                                                                                                \
  {                                                                                                         \
    bloom_err(fx, err, errSize, "%s is not exported by %s", #name, fx->dev.gipa ? "the loader" : "?");     \
    return 0;                                                                                               \
  }

// Formats and writes an error message, the scenefx module's shape: it answers 0, the failure the
// callers return it with.
static int bloom_err(struct iw4x32_bloom* fx, char* err, size_t errSize, const char* fmt, ...)
{
  (void)fx;
  if (!err || !errSize)
  {
    return 0;
  }
  err[0] = '\0';
  if (!fmt)
  {
    return 0;
  }
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(err, errSize, fmt, ap);
  va_end(ap);
  return 0;
}

static int bloom_resolve(struct iw4x32_bloom* fx, char* err, size_t errSize)
{
  BLOOM_FN(PFN_vkGetPhysicalDeviceFormatProperties, GetPhysicalDeviceFormatProperties);
  BLOOM_FN(PFN_vkGetPhysicalDeviceMemoryProperties, GetPhysicalDeviceMemoryProperties);
  BLOOM_FN(PFN_vkCreateShaderModule, CreateShaderModule);
  BLOOM_FN(PFN_vkDestroyShaderModule, DestroyShaderModule);
  BLOOM_FN(PFN_vkCreateSampler, CreateSampler);
  BLOOM_FN(PFN_vkDestroySampler, DestroySampler);
  BLOOM_FN(PFN_vkCreateDescriptorSetLayout, CreateDescriptorSetLayout);
  BLOOM_FN(PFN_vkDestroyDescriptorSetLayout, DestroyDescriptorSetLayout);
  BLOOM_FN(PFN_vkCreatePipelineLayout, CreatePipelineLayout);
  BLOOM_FN(PFN_vkDestroyPipelineLayout, DestroyPipelineLayout);
  BLOOM_FN(PFN_vkCreateComputePipelines, CreateComputePipelines);
  BLOOM_FN(PFN_vkDestroyPipeline, DestroyPipeline);
  BLOOM_FN(PFN_vkCreateDescriptorPool, CreateDescriptorPool);
  BLOOM_FN(PFN_vkDestroyDescriptorPool, DestroyDescriptorPool);
  BLOOM_FN(PFN_vkAllocateDescriptorSets, AllocateDescriptorSets);
  BLOOM_FN(PFN_vkUpdateDescriptorSets, UpdateDescriptorSets);
  BLOOM_FN(PFN_vkCreateImage, CreateImage);
  BLOOM_FN(PFN_vkDestroyImage, DestroyImage);
  BLOOM_FN(PFN_vkGetImageMemoryRequirements, GetImageMemoryRequirements);
  BLOOM_FN(PFN_vkAllocateMemory, AllocateMemory);
  BLOOM_FN(PFN_vkFreeMemory, FreeMemory);
  BLOOM_FN(PFN_vkBindImageMemory, BindImageMemory);
  BLOOM_FN(PFN_vkCreateImageView, CreateImageView);
  BLOOM_FN(PFN_vkDestroyImageView, DestroyImageView);
  BLOOM_FN(PFN_vkCmdPipelineBarrier, CmdPipelineBarrier);
  BLOOM_FN(PFN_vkCmdBindPipeline, CmdBindPipeline);
  BLOOM_FN(PFN_vkCmdBindDescriptorSets, CmdBindDescriptorSets);
  BLOOM_FN(PFN_vkCmdPushConstants, CmdPushConstants);
  BLOOM_FN(PFN_vkCmdDispatch, CmdDispatch);
  return 1;
}

// The one format both the mips and the composite are made of, asked of the device like the
// scenefx module asks its two.
static int bloom_format(struct iw4x32_bloom* fx, VkFormat format, const char* what, char* err, size_t errSize)
{
  VkFormatProperties p;

  fx->fn.GetPhysicalDeviceFormatProperties(fx->dev.physical, format, &p);
  if (!(p.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ||
      !(p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
  {
    return bloom_err(fx, err, errSize, "the device has no %s with storage and sampling", what);
  }
  return 1;
}

// One compute pipeline from a SPIR-V array.
static int bloom_pipeline(struct iw4x32_bloom* fx, const unsigned int* spv, unsigned int words, VkPipeline* out,
                          char* err, size_t errSize)
{
  VkShaderModuleCreateInfo mi;
  VkShaderModule module = VK_NULL_HANDLE;
  VkComputePipelineCreateInfo pi;
  VkPipelineStageFlags stage = VK_SHADER_STAGE_COMPUTE_BIT;
  int ok;

  memset(&mi, 0, sizeof(mi));
  mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  mi.codeSize = words * sizeof(unsigned int);
  mi.pCode = spv;
  if (fx->fn.CreateShaderModule(fx->dev.device, &mi, NULL, &module) != VK_SUCCESS)
  {
    return bloom_err(fx, err, errSize, "the device refused the shader module");
  }
  memset(&pi, 0, sizeof(pi));
  pi.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
  pi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  pi.stage.stage = stage;
  pi.stage.module = module;
  pi.stage.pName = "main";
  pi.layout = fx->layout;
  ok = fx->fn.CreateComputePipelines(fx->dev.device, VK_NULL_HANDLE, 1, &pi, NULL, out) == VK_SUCCESS;
  fx->fn.DestroyShaderModule(fx->dev.device, module, NULL);
  if (!ok)
  {
    return bloom_err(fx, err, errSize, "the device refused a compute pipeline");
  }
  return 1;
}

// The module's own constants live in bloom_vk.h (IW4X32_BLOOM_THRESHOLD & co): the caller builds
// the policy from them, and no player-facing dvar touches them.

// The chain's weight for one level, normalised over the five levels: 1/(1+level) over their sum.
float iw4x32_bloom_weight(int level)
{
  float sum = 0.0f;
  int i;

  if (level < 0 || level >= IW4X32_BLOOM_LEVELS)
  {
    return 0.0f;
  }
  for (i = 0; i < IW4X32_BLOOM_LEVELS; i++)
  {
    sum += kIW4X32_BloomWeightRaw[i];
  }
  return kIW4X32_BloomWeightRaw[level] / sum;
}

// Initializes the module: the format question, the sampler, the set layout, the pool, the layout
// and the six pipelines. Nothing is sized here - _size does that when the frame's size is known.
int iw4x32_bloom_init(struct iw4x32_bloom* fx, const struct iw4x32_bloom_device* dev, char* err, size_t errSize)
{
  VkSamplerCreateInfo si;
  VkDescriptorSetLayoutBinding b[IW4X32_BLOOM_BINDINGS];
  VkDescriptorSetLayoutCreateInfo li;
  VkPushConstantRange push;
  VkPipelineLayoutCreateInfo pi;
  VkDescriptorPoolSize sizes[2];
  VkDescriptorPoolCreateInfo poolInfo;
  VkDescriptorSetAllocateInfo ai;
  int i;

  memset(fx, 0, sizeof(*fx));
  if (!dev || !dev->gipa || !dev->instance || !dev->physical || !dev->device)
  {
    return bloom_err(fx, err, errSize, "no device to build on");
  }
  fx->dev = *dev;
  if (!bloom_resolve(fx, err, errSize) ||
      !bloom_format(fx, VK_FORMAT_R16G16B16A16_SFLOAT, "R16G16B16A16 float", err, errSize) ||
      !bloom_format(fx, VK_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8", err, errSize))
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
  for (i = 0; i < IW4X32_BLOOM_BINDINGS; ++i)
  {
    b[i].binding = (uint32_t)i;
    b[i].descriptorType = i < IW4X32_BLOOM_BINDINGS - 1 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                        : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[i].descriptorCount = 1;
    b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  }
  memset(&li, 0, sizeof(li));
  li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  li.bindingCount = IW4X32_BLOOM_BINDINGS;
  li.pBindings = b;
  memset(sizes, 0, sizeof(sizes));
  sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  sizes[0].descriptorCount = (IW4X32_BLOOM_BINDINGS - 1) * IW4X32_BLOOM_SETS;
  sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
  sizes[1].descriptorCount = IW4X32_BLOOM_SETS;
  memset(&poolInfo, 0, sizeof(poolInfo));
  poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  poolInfo.maxSets = IW4X32_BLOOM_SETS;
  poolInfo.poolSizeCount = 2;
  poolInfo.pPoolSizes = sizes;
  if (fx->fn.CreateSampler(fx->dev.device, &si, NULL, &fx->sampler) != VK_SUCCESS ||
      fx->fn.CreateDescriptorSetLayout(fx->dev.device, &li, NULL, &fx->setLayout) != VK_SUCCESS ||
      fx->fn.CreateDescriptorPool(fx->dev.device, &poolInfo, NULL, &fx->pool) != VK_SUCCESS)
  {
    iw4x32_bloom_close(fx);
    return bloom_err(fx, err, errSize, "the device refused a sampler, a set layout or a pool");
  }

  memset(&push, 0, sizeof(push));
  push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
  push.size = 48; // ivec4 + vec4 + vec4, the shape every pass's push block has
  memset(&pi, 0, sizeof(pi));
  pi.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pi.setLayoutCount = 1;
  pi.pSetLayouts = &fx->setLayout;
  pi.pushConstantRangeCount = 1;
  pi.pPushConstantRanges = &push;
  if (fx->fn.CreatePipelineLayout(fx->dev.device, &pi, NULL, &fx->layout) != VK_SUCCESS)
  {
    iw4x32_bloom_close(fx);
    return bloom_err(fx, err, errSize, "the device refused the pipeline layout");
  }

  // Twelve sets: one prefilter, four downs, four ups, three tonemaps. The enum names the six
  // PIPELINES; the sets are indexed by use (IW4X32_BLOOM_SET_* in the header), and _size points
  // them at the images.
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  ai.descriptorPool = fx->pool;
  ai.descriptorSetCount = IW4X32_BLOOM_SETS;
  ai.pSetLayouts = &fx->setLayout;
  if (fx->fn.AllocateDescriptorSets(fx->dev.device, &ai, fx->set) != VK_SUCCESS)
  {
    iw4x32_bloom_close(fx);
    return bloom_err(fx, err, errSize, "the device refused the descriptor sets");
  }
  if (!bloom_pipeline(fx, iw4x32_spv_bloom_prefilter, IW4X32_SPV_BLOOM_PREFILTER_WORDS,
                      &fx->pipe[IW4X32_BLOOM_PREFILTER], err, errSize) ||
      !bloom_pipeline(fx, iw4x32_spv_bloom_downsample, IW4X32_SPV_BLOOM_DOWNSAMPLE_WORDS,
                      &fx->pipe[IW4X32_BLOOM_DOWN], err, errSize) ||
      !bloom_pipeline(fx, iw4x32_spv_bloom_upsample, IW4X32_SPV_BLOOM_UPSAMPLE_WORDS,
                      &fx->pipe[IW4X32_BLOOM_UP], err, errSize) ||
      !bloom_pipeline(fx, iw4x32_spv_tonemap_gamma, IW4X32_SPV_TONEMAP_GAMMA_WORDS,
                      &fx->pipe[IW4X32_BLOOM_TONEMAP_GAMMA], err, errSize) ||
      !bloom_pipeline(fx, iw4x32_spv_tonemap_aces, IW4X32_SPV_TONEMAP_ACES_WORDS,
                      &fx->pipe[IW4X32_BLOOM_TONEMAP_ACES], err, errSize) ||
      !bloom_pipeline(fx, iw4x32_spv_tonemap_agx, IW4X32_SPV_TONEMAP_AGX_WORDS,
                      &fx->pipe[IW4X32_BLOOM_TONEMAP_AGX], err, errSize))
  {
    iw4x32_bloom_close(fx);
    return 0;
  }
  fx->ready = 1;
  return 1;
}

// Drops one image, the scenefx module's shape.
static void bloom_image_drop(struct iw4x32_bloom* fx, struct iw4x32_bloom_image* im)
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

// Creates one image, the scenefx module's shape: storage + sampled + transfer, optimal tiling,
// device-local memory where there is any.
static int bloom_image_make(struct iw4x32_bloom* fx, struct iw4x32_bloom_image* im, VkFormat format, unsigned int w,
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
    return 1; // already there at this size
  }
  bloom_image_drop(fx, im);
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
    return bloom_err(fx, err, errSize, "vkCreateImage failed for %ux%u", w, h);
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
    bloom_image_drop(fx, im);
    return bloom_err(fx, err, errSize, "no memory for a %ux%u image", w, h);
  }
  im->w = w;
  im->h = h;
  return 1;
}

// A set's four inputs and its output, every one written: an unwritten descriptor a pipeline names
// is undefined behaviour even when the shader does not read it (the scenefx module's rule). The
// two spare sampled slots carry `in1` too - written, never read, and never the image being
// written (a sampled slot pointing at the output image would be a feedback loop even unwritten).
static void bloom_bind(struct iw4x32_bloom* fx, int set, VkImageView in0, VkImageView in1, VkImageView out)
{
  VkDescriptorImageInfo info[IW4X32_BLOOM_BINDINGS];
  VkWriteDescriptorSet w[IW4X32_BLOOM_BINDINGS];
  uint32_t i;

  memset(info, 0, sizeof(info));
  memset(w, 0, sizeof(w));
  for (i = 0; i < IW4X32_BLOOM_BINDINGS; ++i)
  {
    info[i].imageView = i < 2u ? (i == 0u ? in0 : in1) : (i == 2u ? in1 : out);
    info[i].sampler = i < IW4X32_BLOOM_BINDINGS - 1u ? fx->sampler : VK_NULL_HANDLE;
    info[i].imageLayout = i < IW4X32_BLOOM_BINDINGS - 1u ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                                         : VK_IMAGE_LAYOUT_GENERAL;
    w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[i].dstSet = fx->set[set];
    w[i].dstBinding = i;
    w[i].descriptorCount = 1;
    w[i].descriptorType = i < IW4X32_BLOOM_BINDINGS - 1u ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                                         : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    w[i].pImageInfo = &info[i];
  }
  fx->fn.UpdateDescriptorSets(fx->dev.device, IW4X32_BLOOM_BINDINGS, w, 0, NULL);
}

// The level below's accumulation, for the up passes: level k+1's own image, or - at the chain's
// smallest level - the light chain's last mip, which IS that level's accumulation.
static VkImageView bloom_below(struct iw4x32_bloom* fx, int level)
{
  return level < IW4X32_BLOOM_LEVELS - 1 ? fx->acc[level].view : fx->mips[level].view;
}

// The mips (half the frame and below, never under a texel), the accumulation images beside them,
// the full-size composite, and every set pointed at them. The queue must be idle. `color` is the
// frame's colour at its render size.
int iw4x32_bloom_size(struct iw4x32_bloom* fx, VkImageView color, unsigned int w, unsigned int h, char* err,
                      size_t errSize)
{
  unsigned int mw = w > 1 ? w / 2 : 1, mh = h > 1 ? h / 2 : 1; // mip 0 is HALF the frame
  int k;

  if (!fx->ready || !color || !w || !h)
  {
    return bloom_err(fx, err, errSize, "nothing to size the images for");
  }
  for (k = 0; k < IW4X32_BLOOM_LEVELS; ++k)
  {
    if (!bloom_image_make(fx, &fx->mips[k], VK_FORMAT_R16G16B16A16_SFLOAT, mw, mh, err, errSize))
    {
      return 0;
    }
    if (k < IW4X32_BLOOM_LEVELS - 1 &&
        !bloom_image_make(fx, &fx->acc[k], VK_FORMAT_R16G16B16A16_SFLOAT, mw, mh, err, errSize))
    {
      return 0;
    }
    mw = mw > 1 ? mw / 2 : 1;
    mh = mh > 1 ? mh / 2 : 1;
  }
  if (!bloom_image_make(fx, &fx->out, VK_FORMAT_R8G8B8A8_UNORM, w, h, err, errSize))
  {
    return 0;
  }

  // The prefilter reads the frame and writes mip 0; the spare slots carry the frame too (written,
  // never read, and never the image being written).
  bloom_bind(fx, 0, color, color, fx->mips[0].view);
  for (k = 0; k < IW4X32_BLOOM_LEVELS - 1; ++k)
  {
    // down k: the light chain's mip k into mip k+1
    bloom_bind(fx, IW4X32_BLOOM_SET_DOWN(k), fx->mips[k].view, fx->mips[k].view, fx->mips[k + 1].view);
    // up k: the level below's accumulation (mips[L-1] at the smallest) spread into THIS level's
    // accumulation, added to this level's light. Never reads or writes one image twice.
    bloom_bind(fx, IW4X32_BLOOM_SET_UP(k), bloom_below(fx, k + 1), fx->mips[k].view, fx->acc[k].view);
  }
  for (k = 0; k < 3; ++k)
  {
    // tonemap k: the frame plus the chain's top accumulation, into the composite
    bloom_bind(fx, IW4X32_BLOOM_SET_TONEMAP(k), color, fx->acc[0].view, fx->out.view);
  }
  return 1;
}

// One dispatch of one pass: the output's barrier, the pipeline, the set, the push, the dispatch.
// The output image is the module's own, so its barrier is recorded here (the scenefx module's rule).
static void bloom_run_pass(struct iw4x32_bloom* fx, VkCommandBuffer cmd, int pipe, int set,
                           const struct iw4x32_bloom_image* out, const void* push)
{
  VkImageMemoryBarrier b;

  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = 0;
  b.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
  b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
  b.image = out->image;
  b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  b.subresourceRange.levelCount = 1;
  b.subresourceRange.layerCount = 1;
  fx->fn.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
  fx->fn.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fx->pipe[pipe]);
  fx->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fx->layout, 0, 1, &fx->set[set], 0, NULL);
  fx->fn.CmdPushConstants(cmd, fx->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 48, push);
  fx->fn.CmdDispatch(cmd, (out->w + 7u) / 8u, (out->h + 7u) / 8u, 1);
}

// An image the module made goes from the layout it was last in to SHADER_READ_ONLY_OPTIMAL, the
// layout its sampled descriptor names: the chain writes its images in GENERAL and reads them back
// as sampled, and an image sampled in a layout its descriptor does not name is undefined. The
// caller's frame is not here - it arrives SHADER_READ_ONLY_OPTIMAL by the call's contract.
static void bloom_to_readonly(struct iw4x32_bloom* fx, VkCommandBuffer cmd, VkImage image,
                              VkImageLayout from)
{
  VkImageMemoryBarrier b;

  if (from == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
  {
    return; // already where it needs to be
  }
  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : VK_ACCESS_SHADER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
  b.oldLayout = from;
  b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  b.image = image;
  b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  b.subresourceRange.levelCount = 1;
  b.subresourceRange.layerCount = 1;
  fx->fn.CmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// The whole chain plus the composite, in one call. color must be SHADER_READ_ONLY_OPTIMAL (the
// caller barriers it); `out` ends in GENERAL holding the result, and the caller copies it back.
// quality 0 with tonemap 0 never gets here (the caller does not call); tonemap 0 with quality 0
// still composites the frame through the identity curve when the caller asks for the tonemap alone.
int iw4x32_bloom_run(struct iw4x32_bloom* fx, VkCommandBuffer cmd, VkImageView color,
                     const struct iw4x32_bloom_policy* policy)
{
  struct
  {
    int32_t size[4];
    float a[4];
    float b[4];
  } push;
  int pipe, set, k;

  if (!fx->ready || !cmd || !policy || !fx->out.view)
  {
    return 0;
  }

  // The chain, when the quality asks for it.
  if (policy->quality)
  {
    memset(&push, 0, sizeof(push));
    push.size[0] = (int32_t)fx->mips[0].w;
    push.size[1] = (int32_t)fx->mips[0].h;
    push.a[0] = policy->threshold;
    push.a[1] = policy->knee;
    push.a[2] = 1.0f; // the frame's units are its own: the threshold IS the frame's luma scale
    push.a[3] = 0.0f;
    bloom_run_pass(fx, cmd, IW4X32_BLOOM_PREFILTER, 0, &fx->mips[0], &push);

    for (k = 0; k < IW4X32_BLOOM_LEVELS - 1; ++k)
    {
      // The mip being carried down was written in GENERAL; it is sampled now.
      bloom_to_readonly(fx, cmd, fx->mips[k].image, VK_IMAGE_LAYOUT_GENERAL);
      memset(&push, 0, sizeof(push));
      push.size[0] = (int32_t)fx->mips[k + 1].w;
      push.size[1] = (int32_t)fx->mips[k + 1].h;
      push.a[0] = 0.0f;
      push.a[1] = 0.0f;
      push.a[2] = 0.0f;
      push.a[3] = 0.0f;
      push.b[0] = (float)fx->mips[k].w;
      push.b[1] = (float)fx->mips[k].h;
      bloom_run_pass(fx, cmd, IW4X32_BLOOM_DOWN, IW4X32_BLOOM_SET_DOWN(k), &fx->mips[k + 1], &push);
    }
    for (k = IW4X32_BLOOM_LEVELS - 2; k >= 0; --k)
    {
      // The level below's accumulation and this level's light were both written in GENERAL; both
      // are sampled now. (At the smallest level the "accumulation" is the light chain's last mip.)
      bloom_to_readonly(fx, cmd, k + 1 < IW4X32_BLOOM_LEVELS - 1 ? fx->acc[k + 1].image
                                                                  : fx->mips[IW4X32_BLOOM_LEVELS - 1].image,
                        VK_IMAGE_LAYOUT_GENERAL);
      bloom_to_readonly(fx, cmd, fx->mips[k].image, VK_IMAGE_LAYOUT_GENERAL);
      memset(&push, 0, sizeof(push));
      push.size[0] = (int32_t)fx->acc[k].w;
      push.size[1] = (int32_t)fx->acc[k].h;
      push.a[0] = iw4x32_bloom_weight(k + 1); // the light being spread is level k+1's share
      push.a[1] = 0.0f;
      push.a[2] = 0.0f;
      push.a[3] = 0.0f;
      bloom_run_pass(fx, cmd, IW4X32_BLOOM_UP, IW4X32_BLOOM_SET_UP(k), &fx->acc[k], &push);
    }
  }

  // The composite: the frame (plus the chain's light when it ran) through the selected curve. The
  // top accumulation was written in GENERAL by the last up pass - or was never written at all when
  // the quality asked for no chain, and then it goes from UNDEFINED to read-only like any fresh
  // image (the shader still samples it; the intensity is 0, but a sample of an image in a layout
  // its descriptor does not name is undefined either way).
  bloom_to_readonly(fx, cmd, fx->acc[0].image,
                    policy->quality ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED);
  pipe = policy->tonemap == 1 ? IW4X32_BLOOM_TONEMAP_ACES : (policy->tonemap == 2 ? IW4X32_BLOOM_TONEMAP_AGX
                                                                                   : IW4X32_BLOOM_TONEMAP_GAMMA);
  set = IW4X32_BLOOM_SET_TONEMAP(policy->tonemap == 1 ? 1 : (policy->tonemap == 2 ? 2 : 0));
  memset(&push, 0, sizeof(push));
  push.size[0] = (int32_t)fx->out.w;
  push.size[1] = (int32_t)fx->out.h;
  push.a[0] = policy->quality ? policy->intensity : 0.0f; // no chain, no light added
  push.a[1] = policy->exposure;
  push.a[2] = 0.0f;
  push.a[3] = 0.0f;
  bloom_run_pass(fx, cmd, pipe, set, &fx->out, &push);
  (void)color; // the set already carries it; the argument stays for the call's shape
  return 1;
}

// The images; the queue must be idle.
void iw4x32_bloom_drop(struct iw4x32_bloom* fx)
{
  int k;

  if (!fx->dev.device || !fx->fn.DestroyImage)
  {
    return;
  }
  for (k = 0; k < IW4X32_BLOOM_LEVELS; ++k)
  {
    bloom_image_drop(fx, &fx->mips[k]);
    if (k < IW4X32_BLOOM_LEVELS - 1)
    {
      bloom_image_drop(fx, &fx->acc[k]);
    }
  }
  bloom_image_drop(fx, &fx->out);
}

// Everything the module owns.
void iw4x32_bloom_close(struct iw4x32_bloom* fx)
{
  VkDevice device = fx->dev.device;
  uint32_t i;

  if (device && fx->fn.CmdDispatch)
  {
    iw4x32_bloom_drop(fx);
    for (i = 0; i < IW4X32_BLOOM_PASSES; ++i)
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
