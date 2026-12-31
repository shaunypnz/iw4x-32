// IW4x-32: the Vulkan half of the phase-g graphics pass - see post_vk.h.
//
//
// Two pipelines, one offscreen image, one full-screen resolve. The pattern pipeline draws the known
// test frame (a ground checker of a stated pixel size plus flat colour cells) into an image this pass
// owns; the resolve pipeline samples that image once and writes the swapchain image with tonemap,
// SMAA-lite and CAS gated by push constants. That is the whole claim of this file, and it is the claim
// tests/graphics_toggles.sh measures one effect at a time on the test host's GPU.
//
// Vulkan entry points come from the backend's vkGetInstanceProcAddr, exactly as the backend does it:
// the only Vulkan symbol this file needs at link time is none at all, so which Vulkan loader the run
// really used stays visible to the checks.

#include "post_vk.h"
#include "post_spv.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// Same helper shape as the backend's: resolve or fail the step with the entry point's name in it.
static void* post_sym(struct iw4x32_post_vk* post, const char* name)
{
  PFN_vkVoidFunction fn = NULL;

  if (post->vk && post->vk->gipa)
  {
    fn = post->vk->gipa(post->vk->instance, name);
    if (!fn)
    {
      fn = post->vk->gipa(VK_NULL_HANDLE, name);
    }
  }
  return (void*)fn;
}

#define POST_FN(type, name)                                                                                    \
  type name = (type)post_sym(post, #name);                                                                     \
  if (!name)                                                                                                   \
  {                                                                                                            \
    post_err(post, err, errSize, "%s is not exported by %s", #name, post->vk ? post->vk->libName : "?");       \
    return 0;                                                                                                  \
  }

// Formats and writes an error message to the provided buffer if the error string and format are valid.
static void post_err(struct iw4x32_post_vk* post, char* err, size_t errSize, const char* fmt, ...)
{
  (void)post;
  if (!err || !errSize)
  {
    return;
  }
  err[0] = '\0';
  if (!fmt)
  {
    return;
  }
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(err, errSize, fmt, ap);
  va_end(ap);
}

// The pattern's rectangles: the ground (marker -1), the ramp bands (marker -2), and the flat cells
// (marker >= 0). Position + the two colours + the marker, interleaved, two triangles per rectangle.
//
// Vulkan's framebuffer origin is the TOP LEFT, so NDC y = -1 is the first row of the image: a v
// measured from the top maps straight onto y = v * 2 - 1, with no flip. The CHECK samples the captured
// frame from the top too, so the pattern, the image and the capture share one convention - and the
// geometry gate is what proves that, rather than a comment about it.
static void fill_pattern_vertices(float* out, const struct iw4x32_post_pattern* pattern, unsigned int* countOut)
{
  float* p = out;
  unsigned int n = 0;

  const float ground[6][2] = { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f },
                               { -1.0f, -1.0f }, { 1.0f, 1.0f },  { -1.0f, 1.0f } };
  for (int v = 0; v < 6; v++)
  {
    *p++ = ground[v][0];
    *p++ = ground[v][1];
    *p++ = pattern->background[0];
    *p++ = pattern->background[1];
    *p++ = pattern->background[2];
    *p++ = pattern->background[3];
    *p++ = pattern->background[0];
    *p++ = pattern->background[1];
    *p++ = pattern->background[2];
    *p++ = 1.0f;
    *p++ = (float)-1; // the marker: -1 = the ground (the fragment shader draws the checker)
    n++;
  }

  for (unsigned int r = 0; r < pattern->rampCount && r < IW4X32_POST_MAX_RAMPS; r++)
  {
    const struct iw4x32_post_cell* ramp = &pattern->ramp[r];
    const float x0 = ramp->u0 * 2.0f - 1.0f, x1 = ramp->u1 * 2.0f - 1.0f;
    const float y0 = ramp->v0 * 2.0f - 1.0f, y1 = ramp->v1 * 2.0f - 1.0f;
    const float quad[6][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y0 }, { x1, y1 }, { x0, y1 } };

    for (int v = 0; v < 6; v++)
    {
      *p++ = quad[v][0];
      *p++ = quad[v][1];
      *p++ = ramp->from[0];
      *p++ = ramp->from[1];
      *p++ = ramp->from[2];
      *p++ = ramp->from[3];
      *p++ = ramp->to[0];
      *p++ = ramp->to[1];
      *p++ = ramp->to[2];
      *p++ = ramp->to[3];
      *p++ = (float)-2; // the marker: a smooth ramp
      n++;
    }
  }

  for (unsigned int c = 0; c < pattern->cellCount && c < IW4X32_POST_MAX_CELLS; c++)
  {
    const struct iw4x32_post_cell* cell = &pattern->cell[c];
    const float x0 = cell->u0 * 2.0f - 1.0f, x1 = cell->u1 * 2.0f - 1.0f;
    const float y0 = cell->v0 * 2.0f - 1.0f, y1 = cell->v1 * 2.0f - 1.0f;
    const float quad[6][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y0 }, { x1, y1 }, { x0, y1 } };

    for (int v = 0; v < 6; v++)
    {
      *p++ = quad[v][0];
      *p++ = quad[v][1];
      *p++ = cell->from[0];
      *p++ = cell->from[1];
      *p++ = cell->from[2];
      *p++ = cell->from[3];
      *p++ = cell->to[0];
      *p++ = cell->to[1];
      *p++ = cell->to[2];
      *p++ = cell->to[3];
      *p++ = (float)c; // the marker: a flat cell, colour passed through
      n++;
    }
  }
  *countOut = n;
}

// The state every pipeline shares: the rasterizer of a full-screen pass, no blending, dynamic
// viewport and scissor. Written once per pipeline because Vulkan wants the structs, not a summary.
static void fill_common_pipeline(VkPipelineMultisampleStateCreateInfo* multisample,
                                 VkPipelineDepthStencilStateCreateInfo* depth,
                                 VkPipelineColorBlendAttachmentState* blendAttachment,
                                 VkPipelineColorBlendStateCreateInfo* blend, VkPipelineRasterizationStateCreateInfo* raster,
                                 VkPipelineViewportStateCreateInfo* viewport,
                                 VkPipelineInputAssemblyStateCreateInfo* assembly,
                                 VkPipelineDynamicStateCreateInfo* dynamic, const VkDynamicState* states,
                                 unsigned int stateCount)
{
  memset(multisample, 0, sizeof(*multisample));
  multisample->sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  multisample->rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  memset(depth, 0, sizeof(*depth));
  depth->sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  memset(blendAttachment, 0, sizeof(*blendAttachment));
  blendAttachment->colorWriteMask = 0x0000000Fu;
  memset(blend, 0, sizeof(*blend));
  blend->sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  blend->attachmentCount = 1;
  blend->pAttachments = blendAttachment;
  memset(raster, 0, sizeof(*raster));
  raster->sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  raster->polygonMode = VK_POLYGON_MODE_FILL;
  raster->cullMode = VK_CULL_MODE_NONE;
  raster->frontFace = VK_FRONT_FACE_CLOCKWISE;
  raster->lineWidth = 1.0f;
  memset(viewport, 0, sizeof(*viewport));
  viewport->sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  viewport->viewportCount = 1;
  viewport->scissorCount = 1;
  memset(assembly, 0, sizeof(*assembly));
  assembly->sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  assembly->topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  memset(dynamic, 0, sizeof(*dynamic));
  dynamic->sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dynamic->dynamicStateCount = stateCount;
  dynamic->pDynamicStates = states;
}

// One colour attachment, cleared or not, stored for the next step to read. The pass that draws the
// pattern and the pass that resolves it differ only in whether the attachment is cleared and in what
// the image was before it, so they are built here once.
static int make_pass(struct iw4x32_post_vk* post, VkFormat format, int clearFirst, VkImageLayout initial,
                     VkRenderPass* out, char* err, size_t errSize)
{
  POST_FN(PFN_vkCreateRenderPass, vkCreateRenderPass)

  const VkAttachmentDescription color = { 0,
                                          format,
                                          VK_SAMPLE_COUNT_1_BIT,
                                          clearFirst ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          VK_ATTACHMENT_STORE_OP_STORE,
                                          VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          initial,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  const VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  const VkSubpassDescription subpass = { 0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &colorRef, NULL, NULL, 0, NULL };
  const VkSubpassDependency deps[2] = { { VK_SUBPASS_EXTERNAL,
                                          0,
                                          0,
                                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                          0,
                                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                          0 },
                                        { 0,
                                          VK_SUBPASS_EXTERNAL,
                                          VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                                          VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                          VK_ACCESS_MEMORY_READ_BIT,
                                          0 } };
  const VkRenderPassCreateInfo info = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &color, 1, &subpass, 2,
                                        deps };
  if (vkCreateRenderPass(post->vk->device, &info, NULL, out) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "vkCreateRenderPass failed");
    return 0;
  }
  return 1;
}

// Creates a Vulkan shader module from provided code, returning failure if the creation fails.
static int make_shader_module(struct iw4x32_post_vk* post, const unsigned int* code, unsigned int words,
                              VkShaderModule* out, char* err, size_t errSize)
{
  POST_FN(PFN_vkCreateShaderModule, vkCreateShaderModule)

  const VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, words * 4u, code };
  if (vkCreateShaderModule(post->vk->device, &info, NULL, out) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the driver refused one of the compiled pass shaders");
    return 0;
  }
  return 1;
}

// Creates and initializes an offscreen image, its view, and a sampler for rendering purposes.
static int make_offscreen(struct iw4x32_post_vk* post, char* err, size_t errSize)
{
  POST_FN(PFN_vkCreateImage, vkCreateImage)
  POST_FN(PFN_vkGetImageMemoryRequirements, vkGetImageMemoryRequirements)
  POST_FN(PFN_vkAllocateMemory, vkAllocateMemory)
  POST_FN(PFN_vkBindImageMemory, vkBindImageMemory)
  POST_FN(PFN_vkCreateImageView, vkCreateImageView)
  POST_FN(PFN_vkCreateSampler, vkCreateSampler)

  const VkImageCreateInfo image = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                    NULL,
                                    0,
                                    VK_IMAGE_TYPE_2D,
                                    post->vk->format,
                                    { post->width, post->height, 1 },
                                    1,
                                    1,
                                    VK_SAMPLE_COUNT_1_BIT,
                                    VK_IMAGE_TILING_OPTIMAL,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                                        VK_IMAGE_USAGE_SAMPLED_BIT,
                                    VK_SHARING_MODE_EXCLUSIVE,
                                    0,
                                    NULL,
                                    VK_IMAGE_LAYOUT_UNDEFINED };
  if (vkCreateImage(post->vk->device, &image, NULL, &post->image) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve target could not be made (%ux%u)", post->width, post->height);
    return 0;
  }

  VkMemoryRequirements req;
  vkGetImageMemoryRequirements(post->vk->device, post->image, &req);
  uint32_t memoryType = 0;
  int found = 0;

  for (uint32_t i = 0; i < post->vk->memory.memoryTypeCount; i++)
  {
    if ((req.memoryTypeBits & (1u << i)) &&
        (post->vk->memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ==
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
    {
      memoryType = i;
      found = 1;
      break;
    }
  }
  if (!found)
  {
    for (uint32_t i = 0; i < post->vk->memory.memoryTypeCount; i++)
    {
      if (req.memoryTypeBits & (1u << i))
      {
        memoryType = i;
        found = 1;
        break;
      }
    }
  }
  if (!found)
  {
    post_err(post, err, errSize, "no memory type for the resolve target");
    return 0;
  }
  const VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, memoryType };
  if (vkAllocateMemory(post->vk->device, &alloc, NULL, &post->imageMemory) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve target's memory could not be allocated");
    return 0;
  }
  if (vkBindImageMemory(post->vk->device, post->image, post->imageMemory, 0) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve target's memory could not be bound");
    return 0;
  }

  const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
  const VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                       NULL,
                                       0,
                                       post->image,
                                       VK_IMAGE_VIEW_TYPE_2D,
                                       post->vk->format,
                                       { 0.0f, 0.0f, 0.0f, 0.0f },
                                       range };
  if (vkCreateImageView(post->vk->device, &view, NULL, &post->view) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve target's view could not be made");
    return 0;
  }

  // Nearest, no filtering, no mip: the pass samples the image at its own resolution, and a filtered
  // tap would make the sharpening's result depend on the sampler instead of on the effect.
  const VkSamplerCreateInfo sampler = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                        NULL,
                                        0,
                                        VK_FILTER_NEAREST,      // magFilter
                                        VK_FILTER_NEAREST,      // minFilter
                                        VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, // addressModeU
                                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, // addressModeV
                                        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, // addressModeW
                                        0.0f,                   // mipLodBias
                                        VK_FALSE,               // anisotropyEnable
                                        1.0f,                   // maxAnisotropy
                                        VK_FALSE,               // compareEnable
                                        VK_COMPARE_OP_NEVER,
                                        0.0f,                   // minLod
                                        1.0f,                   // maxLod
                                        VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK,
                                        VK_FALSE };             // unnormalizedCoordinates
  if (vkCreateSampler(post->vk->device, &sampler, NULL, &post->sampler) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve target's sampler could not be made");
    return 0;
  }
  return 1;
}

// Creates, allocates, and updates descriptor sets for the resolve pass using Vulkan API calls.
static int make_descriptors(struct iw4x32_post_vk* post, char* err, size_t errSize)
{
  POST_FN(PFN_vkCreateDescriptorSetLayout, vkCreateDescriptorSetLayout)
  POST_FN(PFN_vkCreateDescriptorPool, vkCreateDescriptorPool)
  POST_FN(PFN_vkAllocateDescriptorSets, vkAllocateDescriptorSets)
  POST_FN(PFN_vkUpdateDescriptorSets, vkUpdateDescriptorSets)

  const VkDescriptorSetLayoutBinding binding = { 0,
                                                 VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                                 1,
                                                 VK_SHADER_STAGE_FRAGMENT_BIT,
                                                 NULL };
  const VkDescriptorSetLayoutCreateInfo layout = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1,
                                                   &binding };
  if (vkCreateDescriptorSetLayout(post->vk->device, &layout, NULL, &post->dsLayout) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve pass's descriptor layout could not be made");
    return 0;
  }
  const VkDescriptorPoolSize size = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 };
  const VkDescriptorPoolCreateInfo pool = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &size };
  if (vkCreateDescriptorPool(post->vk->device, &pool, NULL, &post->dsPool) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve pass's descriptor pool could not be made");
    return 0;
  }
  const VkDescriptorSetAllocateInfo alloc = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, post->dsPool, 1,
                                              &post->dsLayout };
  if (vkAllocateDescriptorSets(post->vk->device, &alloc, &post->ds) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve pass's descriptor set could not be made");
    return 0;
  }
  const VkDescriptorImageInfo imageInfo = { post->sampler, post->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
  const VkWriteDescriptorSet write = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                                       NULL,
                                       post->ds,
                                       0,
                                       0,
                                       1,
                                       VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                       &imageInfo,
                                       NULL,
                                       NULL };
  vkUpdateDescriptorSets(post->vk->device, 1, &write, 0, NULL);
  return 1;
}

// Creates and initializes the graphics pipeline for the pattern rendering by setting up vertex and fragment stages.
static int make_pipelines(struct iw4x32_post_vk* post, const struct iw4x32_post_pattern* pattern,
                          const float* vertices, unsigned int vertexCount, char* err, size_t errSize)
{
  POST_FN(PFN_vkCreateGraphicsPipelines, vkCreateGraphicsPipelines)
  POST_FN(PFN_vkCreatePipelineLayout, vkCreatePipelineLayout)
  POST_FN(PFN_vkCreateBuffer, vkCreateBuffer)
  POST_FN(PFN_vkGetBufferMemoryRequirements, vkGetBufferMemoryRequirements)
  POST_FN(PFN_vkAllocateMemory, vkAllocateMemory)
  POST_FN(PFN_vkBindBufferMemory, vkBindBufferMemory)
  POST_FN(PFN_vkMapMemory, vkMapMemory)
  POST_FN(PFN_vkUnmapMemory, vkUnmapMemory)
  POST_FN(PFN_vkCreateFramebuffer, vkCreateFramebuffer)
  POST_FN(PFN_vkDestroyShaderModule, vkDestroyShaderModule)

  const VkDynamicState states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
  VkPipelineMultisampleStateCreateInfo multisample;
  VkPipelineDepthStencilStateCreateInfo depth;
  VkPipelineColorBlendAttachmentState blendAttachment;
  VkPipelineColorBlendStateCreateInfo blend;
  VkPipelineRasterizationStateCreateInfo raster;
  VkPipelineViewportStateCreateInfo viewport;
  VkPipelineInputAssemblyStateCreateInfo assembly;
  VkPipelineDynamicStateCreateInfo dynamic;
  fill_common_pipeline(&multisample, &depth, &blendAttachment, &blend, &raster, &viewport, &assembly, &dynamic,
                       states, 2);

  // the pattern's vertices, in a host-visible buffer the pattern pipeline binds
  post->verticesSize = (VkDeviceSize)vertexCount * IW4X32_POST_VERTEX_FLOATS * sizeof(float);
  const VkBufferCreateInfo bufferInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                          NULL,
                                          0,
                                          post->verticesSize,
                                          VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                                          VK_SHARING_MODE_EXCLUSIVE,
                                          0,
                                          NULL };
  if (vkCreateBuffer(post->vk->device, &bufferInfo, NULL, &post->vertices) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the pattern's vertex buffer could not be made");
    return 0;
  }
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(post->vk->device, post->vertices, &req);
  uint32_t memoryType = 0;
  int found = 0;

  for (uint32_t i = 0; i < post->vk->memory.memoryTypeCount && !found; i++)
  {
    if ((req.memoryTypeBits & (1u << i)) &&
        (post->vk->memory.memoryTypes[i].propertyFlags &
         (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) ==
            (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT))
    {
      memoryType = i;
      found = 1;
    }
  }
  if (!found)
  {
    post_err(post, err, errSize, "no host-visible memory for the pattern's vertices");
    return 0;
  }
  const VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, memoryType };
  if (vkAllocateMemory(post->vk->device, &alloc, NULL, &post->verticesMemory) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the pattern's vertex memory could not be allocated");
    return 0;
  }
  if (vkBindBufferMemory(post->vk->device, post->vertices, post->verticesMemory, 0) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the pattern's vertex memory could not be bound");
    return 0;
  }
  void* mapped = NULL;
  if (vkMapMemory(post->vk->device, post->verticesMemory, 0, post->verticesSize, 0, &mapped) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the pattern's vertices could not be written");
    return 0;
  }
  memcpy(mapped, vertices, (size_t)post->verticesSize);
  vkUnmapMemory(post->vk->device, post->verticesMemory);

  // --- the pattern pipeline: vertex input, and the checker's size and colours as push constants
  const VkPushConstantRange patternPush = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, IW4X32_POST_PATTERN_PUSH_FLOATS * 4u };
  const VkPipelineLayoutCreateInfo patternLayoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0,
                                                         NULL, 1, &patternPush };
  if (vkCreatePipelineLayout(post->vk->device, &patternLayoutInfo, NULL, &post->patternLayout) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the pattern pipeline's layout could not be made");
    return 0;
  }

  VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;

  if (!make_shader_module(post, iw4x32_spv_pattern_vert, IW4X32_SPV_PATTERN_VERT_WORDS, &vert, err, errSize))
  {
    return 0;
  }
  if (!make_shader_module(post, iw4x32_spv_pattern_frag, IW4X32_SPV_PATTERN_FRAG_WORDS, &frag, err, errSize))
  {
    vkDestroyShaderModule(post->vk->device, vert, NULL);
    return 0;
  }
  VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                  VK_SHADER_STAGE_VERTEX_BIT, vert, "main", NULL },
                                                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                  VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", NULL } };

  const VkVertexInputBindingDescription binding = { 0, IW4X32_POST_VERTEX_FLOATS * sizeof(float),
                                                    VK_VERTEX_INPUT_RATE_VERTEX };
  // The marker travels as a FLOAT: fill_pattern_vertices() writes (float)-1 / (float)-2 / (float)cell into
  // the buffer, so asking Vulkan for an integer there reads the bit pattern of -2.0f (-1073741824) and the
  // fragment shader takes the ground branch for a ramp - which is how the ramp band silently disappeared
  // from every capture until 2026-11-13, and with it the distinct-level floor the frame gate counts.
  const VkVertexInputAttributeDescription attrs[4] = { { 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 },
                                                       { 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 2 * sizeof(float) },
                                                       { 2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 6 * sizeof(float) },
                                                       { 3, 0, VK_FORMAT_R32_SFLOAT, 10 * sizeof(float) } };
  const VkPipelineVertexInputStateCreateInfo vertexInput = {
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1, &binding, 4, attrs
  };
  const VkGraphicsPipelineCreateInfo patternInfo = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                     NULL,
                                                     0,
                                                     2,
                                                     stages,
                                                     &vertexInput,
                                                     &assembly,
                                                     NULL,
                                                     &viewport,
                                                     &raster,
                                                     &multisample,
                                                     &depth,
                                                     &blend,
                                                     &dynamic,
                                                     post->patternLayout,
                                                     post->patternPass,
                                                     0,
                                                     VK_NULL_HANDLE,
                                                     -1 };
  if (vkCreateGraphicsPipelines(post->vk->device, VK_NULL_HANDLE, 1, &patternInfo, NULL, &post->patternPipeline) !=
      VK_SUCCESS)
  {
    post_err(post, err, errSize, "the driver refused the pattern pipeline");
    vkDestroyShaderModule(post->vk->device, vert, NULL);
    vkDestroyShaderModule(post->vk->device, frag, NULL);
    return 0;
  }
  vkDestroyShaderModule(post->vk->device, vert, NULL);
  vkDestroyShaderModule(post->vk->device, frag, NULL);

  // --- the resolve pipeline: one full-screen triangle, the offscreen image, and the effect switches
  const VkPushConstantRange postPush = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32 };
  const VkPipelineLayoutCreateInfo postLayoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1,
                                                      &post->dsLayout, 1, &postPush };
  if (vkCreatePipelineLayout(post->vk->device, &postLayoutInfo, NULL, &post->postLayout) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve pipeline's layout could not be made");
    return 0;
  }
  vert = VK_NULL_HANDLE;
  frag = VK_NULL_HANDLE;
  if (!make_shader_module(post, iw4x32_spv_post_vert, IW4X32_SPV_POST_VERT_WORDS, &vert, err, errSize))
  {
    return 0;
  }
  if (!make_shader_module(post, iw4x32_spv_post_frag, IW4X32_SPV_POST_FRAG_WORDS, &frag, err, errSize))
  {
    vkDestroyShaderModule(post->vk->device, vert, NULL);
    return 0;
  }
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vert;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = frag;

  const VkPipelineVertexInputStateCreateInfo noVertices = {
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 0, NULL, 0, NULL
  };
  const VkGraphicsPipelineCreateInfo postInfo = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                  NULL,
                                                  0,
                                                  2,
                                                  stages,
                                                  &noVertices,
                                                  &assembly,
                                                  NULL,
                                                  &viewport,
                                                  &raster,
                                                  &multisample,
                                                  &depth,
                                                  &blend,
                                                  &dynamic,
                                                  post->postLayout,
                                                  post->postPass,
                                                  0,
                                                  VK_NULL_HANDLE,
                                                  -1 };
  if (vkCreateGraphicsPipelines(post->vk->device, VK_NULL_HANDLE, 1, &postInfo, NULL, &post->postPipeline) !=
      VK_SUCCESS)
  {
    post_err(post, err, errSize, "the driver refused the resolve pipeline");
    vkDestroyShaderModule(post->vk->device, vert, NULL);
    vkDestroyShaderModule(post->vk->device, frag, NULL);
    return 0;
  }
  vkDestroyShaderModule(post->vk->device, vert, NULL);
  vkDestroyShaderModule(post->vk->device, frag, NULL);

  // the framebuffers: one for the offscreen target, one per swapchain image
  const VkImageView attach = post->view;
  const VkFramebufferCreateInfo fb = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, post->patternPass, 1,
                                       &attach, post->width, post->height, 1 };
  if (vkCreateFramebuffer(post->vk->device, &fb, NULL, &post->patternFramebuffer) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the resolve target's framebuffer could not be made");
    return 0;
  }
  for (uint32_t i = 0; i < post->vk->imageCount && i < IW4X32_POST_MAX_TARGETS; i++)
  {
    const VkImageView swapAttach = post->vk->views[i];
    const VkFramebufferCreateInfo swapFb = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                                             NULL,
                                             0,
                                             post->postPass,
                                             1,
                                             &swapAttach,
                                             post->width,
                                             post->height,
                                             1 };
    if (vkCreateFramebuffer(post->vk->device, &swapFb, NULL, &post->postFramebuffers[i]) != VK_SUCCESS)
    {
      post_err(post, err, errSize, "the resolve pass's framebuffer %u could not be made", i);
      return 0;
    }
  }
  return 1;
}

// Initializes the post-processing pass by setting up Vulkan resources and checking for necessary backend
// components.
int iw4x32_post_vk_init(struct iw4x32_post_vk* post, struct vk_backend* vk, const struct iw4x32_post_pattern* pattern,
                        char* err, size_t errSize)
{
  float vertices[IW4X32_POST_VERTEX_COUNT * IW4X32_POST_VERTEX_FLOATS];
  unsigned int vertexCount = 0;

  if (err && errSize)
  {
    err[0] = '\0';
  }
  memset(post, 0, sizeof(*post));
  post->vk = vk;
  if (!vk || !vk->device || !vk->swapchain)
  {
    post_err(post, err, errSize, "the Vulkan backend is not initialized, so the pass has nothing to draw with");
    return 0;
  }
  post->width = vk->extent.width;
  post->height = vk->extent.height;
  if (post->width == 0 || post->height == 0 || vk->imageCount == 0 || vk->imageCount > IW4X32_POST_MAX_TARGETS)
  {
    post_err(post, err, errSize, "the swapchain (%ux%u, %u images) is not something this pass can render into",
             post->width, post->height, vk->imageCount);
    return 0;
  }
  fill_pattern_vertices(vertices, pattern, &vertexCount);
  post->vertexCount = vertexCount;
  if (vertexCount == 0)
  {
    post_err(post, err, errSize, "the test pattern has no geometry");
    return 0;
  }

  if (!make_offscreen(post, err, errSize) || !make_pass(post, vk->format, 1, VK_IMAGE_LAYOUT_UNDEFINED,
                                                        &post->patternPass, err, errSize) ||
      !make_pass(post, vk->format, 0, VK_IMAGE_LAYOUT_UNDEFINED, &post->postPass, err, errSize) ||
      !make_descriptors(post, err, errSize) ||
      !make_pipelines(post, pattern, vertices, vertexCount, err, errSize))
  {
    iw4x32_post_vk_close(post);
    return 0;
  }
  post->ready = 1;
  return 1;
}

// The pass's push constants: which stage's maths runs this frame, and how hard it runs.
//
// The shader's stageOn.x / .y / .z ARE the json's stage order (tonemap, SMAA, CAS) - the generated
// table's IW4X32_GFX_STAGE_* indexes name the same positions, and the static asserts below are what
// keep the shader and the json from drifting apart silently. A SABOTAGED stage keeps its place in the
// plan (the run still reports it as an effect that is on) while its maths is switched off here: that is
// the case the CHECK's blindness control measures, and the only way to show a gain gate is measuring
// its effect rather than the resolve pass that runs either way.
static void fill_push(const struct iw4x32_gfx_plan* plan, float stageOn[4], float params[4])
{
  // The strengths, mild per GRAPHICS.md ("default on, mild"); the CHECK measures what they do on the
  // test host instead of trusting these numbers.
  static const float lift = 0.055f; // the tonemap's shadow lift
  static const float roll = 0.30f;  // its highlight shoulder
  // SMAA-lite's coverage blend: the pull ACROSS a boundary, applied to both of its sides. Mild (0.12)
  // on purpose - the CHECK grades the whole shipped set as still sharper than r_post 0, and a stronger
  // AA takes detail out that the sharpening is then asked to put back.
  static const float smaaStrength = 0.12f;
  // CAS-lite's amount. 0.55, not 0.35: the CHECK grades the SHIPPED default set as sharper than
  // r_post 0, and at 0.35 the antialiasing and the grade take more high-frequency energy out of the
  // frame than the sharpening puts back (measured on the test host: defaults 72.4 vs 91.8, -21%).
  // Both numbers are the test host's, measured, not a wish.
  static const float casStrength = 0.55f;

  _Static_assert(IW4X32_GFX_STAGE_TONEMAP == 0 && IW4X32_GFX_STAGE_SMAA == 1 && IW4X32_GFX_STAGE_CAS == 2,
                 "the resolve shader's stageOn.x/y/z must be the json's stage order");

  stageOn[0] = stageOn[1] = stageOn[2] = 0.0f;
  stageOn[3] = 0.0f;
  params[0] = lift;
  params[1] = roll;
  params[2] = smaaStrength;
  params[3] = casStrength;
  for (unsigned int k = 0; k < IW4X32_GFX_STAGE_COUNT && k < 3u; k++)
  {
    const int id = (int)iw4x32_gfx_stage_ids[k];
    const struct iw4x32_gfx_option* o = &iw4x32_gfx_option_table[id];

    stageOn[k] = plan->stage[id] && !iw4x32_post_sabotaged(o->key) ? 1.0f : 0.0f;
  }
}

// Executes the post-processing rendering steps using Vulkan commands to draw patterns and apply effects.
int iw4x32_post_vk_frame(struct iw4x32_post_vk* post, const struct iw4x32_gfx_settings* settings,
                         const struct iw4x32_gfx_plan* plan, const struct iw4x32_post_pattern* pattern,
                         unsigned int frame, unsigned int frames, struct iw4x32_post_stats* stats,
                         int copyBack, char* err, size_t errSize)
{
  POST_FN(PFN_vkResetFences, vkResetFences)
  POST_FN(PFN_vkAcquireNextImageKHR, vkAcquireNextImageKHR)
  POST_FN(PFN_vkBeginCommandBuffer, vkBeginCommandBuffer)
  POST_FN(PFN_vkEndCommandBuffer, vkEndCommandBuffer)
  POST_FN(PFN_vkCmdBeginRenderPass, vkCmdBeginRenderPass)
  POST_FN(PFN_vkCmdEndRenderPass, vkCmdEndRenderPass)
  POST_FN(PFN_vkCmdPipelineBarrier, vkCmdPipelineBarrier)
  POST_FN(PFN_vkCmdSetViewport, vkCmdSetViewport)
  POST_FN(PFN_vkCmdSetScissor, vkCmdSetScissor)
  POST_FN(PFN_vkCmdBindPipeline, vkCmdBindPipeline)
  POST_FN(PFN_vkCmdBindVertexBuffers, vkCmdBindVertexBuffers)
  POST_FN(PFN_vkCmdBindDescriptorSets, vkCmdBindDescriptorSets)
  POST_FN(PFN_vkCmdPushConstants, vkCmdPushConstants)
  POST_FN(PFN_vkCmdDraw, vkCmdDraw)
  POST_FN(PFN_vkCmdCopyImageToBuffer, vkCmdCopyImageToBuffer)
  POST_FN(PFN_vkQueueSubmit, vkQueueSubmit)
  POST_FN(PFN_vkQueuePresentKHR, vkQueuePresentKHR)
  POST_FN(PFN_vkWaitForFences, vkWaitForFences)

  struct vk_backend* vk = post->vk;

  if (err && errSize)
  {
    err[0] = '\0';
  }
  if (!post->ready || !vk || !vk->command)
  {
    post_err(post, err, errSize, "the pass is not initialized");
    return 0;
  }

  const double t0 = iw4x32_time_ms();
  if (vkResetFences(vk->device, 1, &vk->frameFence) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "vkResetFences failed");
    return 0;
  }

  uint32_t image = 0;
  const VkResult got = vkAcquireNextImageKHR(vk->device, vk->swapchain, UINT64_MAX, vk->acquired, VK_NULL_HANDLE, &image);
  if (got != VK_SUCCESS && got != VK_TIMEOUT && got != VK_NOT_READY)
  {
    post_err(post, err, errSize, "vkAcquireNextImageKHR returned %d", got);
    return 0;
  }
  if (image >= vk->imageCount || image >= IW4X32_POST_MAX_TARGETS || post->postFramebuffers[image] == VK_NULL_HANDLE)
  {
    post_err(post, err, errSize, "the swapchain handed out image %u of %u", image, vk->imageCount);
    return 0;
  }

  const VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                           VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
  if (vkBeginCommandBuffer(vk->command, &begin) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "vkBeginCommandBuffer failed");
    return 0;
  }
  const VkViewport viewport = { 0.0f, 0.0f, (float)post->width, (float)post->height, 0.0f, 1.0f };
  const VkRect2D scissor = { { 0, 0 }, { post->width, post->height } };
  vkCmdSetViewport(vk->command, 0, 1, &viewport);
  vkCmdSetScissor(vk->command, 0, 1, &scissor);

  // the pattern's push constants: the checker's colours and size, and the ramp band's rectangle and
  // colours. The C pattern table is the only place those numbers exist - the shader takes them, so the
  // frame the probe drew and the frame the gate samples cannot disagree about a cell size.
  float patternPush[IW4X32_POST_PATTERN_PUSH_FLOATS];

  memcpy(&patternPush[0], pattern->checker[0], 4 * sizeof(float)); // even
  memcpy(&patternPush[4], pattern->checker[1], 4 * sizeof(float)); // odd
  patternPush[8] = pattern->checkerSize;
  patternPush[9] = pattern->checkerSize;
  patternPush[10] = (float)post->width;
  patternPush[11] = (float)post->height;
  if (pattern->rampCount)
  {
    const struct iw4x32_post_cell* ramp = &pattern->ramp[0];

    patternPush[12] = ramp->u0 * (float)post->width;
    patternPush[13] = ramp->u1 * (float)post->width;
    patternPush[14] = ramp->v0 * (float)post->height;
    patternPush[15] = ramp->v1 * (float)post->height;
    memcpy(&patternPush[16], ramp->from, 4 * sizeof(float));
    memcpy(&patternPush[20], ramp->to, 4 * sizeof(float));
  }
  else
  {
    memset(&patternPush[12], 0, 12 * sizeof(float));
  }

  // ---- step 1: the frame, drawn. With the pass on that is into the image this pass owns; with
  // r_post 0 it goes straight into the swapchain image, and no resolve is counted for it.
  const int resolve = plan->post ? 1 : 0;
  VkClearValue clear;
  clear.color.float32[0] = pattern->background[0];
  clear.color.float32[1] = pattern->background[1];
  clear.color.float32[2] = pattern->background[2];
  clear.color.float32[3] = pattern->background[3];
  const VkRenderPassBeginInfo drawPass = {
    VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, resolve ? post->patternPass : post->postPass,
    resolve ? post->patternFramebuffer : post->postFramebuffers[image],
    { { 0, 0 }, { post->width, post->height } }, 1, &clear
  };
  vkCmdBeginRenderPass(vk->command, &drawPass, VK_SUBPASS_CONTENTS_INLINE);
  vkCmdBindPipeline(vk->command, VK_PIPELINE_BIND_POINT_GRAPHICS, post->patternPipeline);
  vkCmdPushConstants(vk->command, post->patternLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                     IW4X32_POST_PATTERN_PUSH_FLOATS * 4u, patternPush);
  const VkDeviceSize offset = 0;
  vkCmdBindVertexBuffers(vk->command, 0, 1, &post->vertices, &offset);
  vkCmdDraw(vk->command, post->vertexCount, 1, 0, 0);
  stats->draws++;
  vkCmdEndRenderPass(vk->command);

  // ---- step 2: the resolve. One full-screen triangle, one sampler, the effects the plan says run.
  if (resolve)
  {
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    const VkImageMemoryBarrier toRead = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                          NULL,
                                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                          VK_ACCESS_SHADER_READ_BIT,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                          VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                          VK_QUEUE_FAMILY_IGNORED,
                                          VK_QUEUE_FAMILY_IGNORED,
                                          post->image,
                                          range };
    vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         0, 0, NULL, 0, NULL, 1, &toRead);

    const VkRenderPassBeginInfo postBegin = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                              NULL,
                                              post->postPass,
                                              post->postFramebuffers[image],
                                              { { 0, 0 }, { post->width, post->height } },
                                              0,
                                              NULL };
    vkCmdBeginRenderPass(vk->command, &postBegin, VK_SUBPASS_CONTENTS_INLINE);
    float stageOn[4], params[4];
    fill_push(plan, stageOn, params);
    float push[8] = { stageOn[0], stageOn[1], stageOn[2], stageOn[3], params[0], params[1], params[2], params[3] };

    vkCmdBindPipeline(vk->command, VK_PIPELINE_BIND_POINT_GRAPHICS, post->postPipeline);
    vkCmdBindDescriptorSets(vk->command, VK_PIPELINE_BIND_POINT_GRAPHICS, post->postLayout, 0, 1, &post->ds, 0, NULL);
    vkCmdPushConstants(vk->command, post->postLayout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
    vkCmdDraw(vk->command, 3, 1, 0, 0); // the full-screen triangle: no vertex buffer, no attributes
    stats->resolve++;
    vkCmdEndRenderPass(vk->command);
  }

  const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
  VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

  // The copy-back: the presented image, into the backend's host-visible staging buffer, so what the
  // check measures is the bytes that went to the window and not what this file says it drew.
  if (copyBack)
  {
    const VkImageMemoryBarrier toCopy = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                          NULL,
                                          VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                          VK_ACCESS_TRANSFER_READ_BIT,
                                          layout,
                                          VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                          VK_QUEUE_FAMILY_IGNORED,
                                          VK_QUEUE_FAMILY_IGNORED,
                                          vk->images[image],
                                          range };
    vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0,
                         NULL, 0, NULL, 1, &toCopy);
    // layerCount 1, not 0: a region over no layer copies nothing, and the read-back then reads as the
    // zeroed allocation (the backend hit exactly this on its first box run).
    const VkBufferImageCopy region = { 0,
                                       0,
                                       0,
                                       { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                       { 0, 0, 0 },
                                       { post->width, post->height, 1 } };
    vkCmdCopyImageToBuffer(vk->command, vk->images[image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk->staging, 1,
                           &region);
    const VkImageMemoryBarrier backToColor = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                               NULL,
                                               VK_ACCESS_TRANSFER_READ_BIT,
                                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                               VK_QUEUE_FAMILY_IGNORED,
                                               VK_QUEUE_FAMILY_IGNORED,
                                               vk->images[image],
                                               range };
    vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0,
                         NULL, 0, NULL, 1, &backToColor);
    vk->counts.readback++;
  }

  const VkImageMemoryBarrier toPresent = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                           NULL,
                                           VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                           0,
                                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                           VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                           VK_QUEUE_FAMILY_IGNORED,
                                           VK_QUEUE_FAMILY_IGNORED,
                                           vk->images[image],
                                           range };
  vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                       0, 0, NULL, 0, NULL, 1, &toPresent);

  if (vkEndCommandBuffer(vk->command) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "vkEndCommandBuffer failed");
    return 0;
  }

  const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  const VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &vk->acquired, &waitStage, 1, &vk->command, 1,
                                &vk->presented };
  if (vkQueueSubmit(vk->queue, 1, &submit, vk->frameFence) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "vkQueueSubmit failed");
    return 0;
  }
  const VkPresentInfoKHR present = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &vk->presented, 1, &vk->swapchain,
                                     &image, NULL };
  const VkResult presented = vkQueuePresentKHR(vk->queue, &present);
  if (presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR)
  {
    post_err(post, err, errSize, "vkQueuePresentKHR returned %d", presented);
    return 0;
  }
  stats->present++;
  vk->counts.present++;
  vk->counts.draw += resolve ? 2 : 1;
  vk->counts.clear += resolve ? 2 : 1;
  if (vkWaitForFences(vk->device, 1, &vk->frameFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
  {
    post_err(post, err, errSize, "the frame never finished");
    return 0;
  }

  // the frame time the look-gain claim carries next to it (GRAPHICS.md's screenshot plan)
  const double ms = iw4x32_time_ms() - t0;

  stats->msLast = ms;
  if (ms > stats->msMax)
  {
    stats->msMax = ms;
  }
  stats->msMean = stats->present > 1 ? (stats->msMean * (double)(stats->present - 1) + ms) / (double)stats->present : ms;
  (void)settings; // the settings are the plan's input; the frame works from the plan, never from both
  (void)frames;
  (void)frame;
  return 1;
}

// Cleans up and releases all Vulkan resources held by the structure.
void iw4x32_post_vk_close(struct iw4x32_post_vk* post)
{
  struct vk_backend* vk;

  if (!post)
  {
    return;
  }
  vk = post->vk;
  post->ready = 0;
  if (!vk || !vk->device)
  {
    memset(post, 0, sizeof(*post));
    return;
  }

#define POST_DESTROY(fn, member)                                                                               \
  do                                                                                                          \
  {                                                                                                           \
    if (post->member != VK_NULL_HANDLE)                                                                       \
    {                                                                                                         \
      PFN_##fn destroy = (PFN_##fn)post_sym(post, #fn);                                                       \
      if (destroy)                                                                                            \
        destroy(vk->device, post->member, NULL);                                                              \
      post->member = VK_NULL_HANDLE;                                                                          \
    }                                                                                                         \
  } while (0)

  for (uint32_t i = 0; i < IW4X32_POST_MAX_TARGETS; i++)
  {
    if (post->postFramebuffers[i] != VK_NULL_HANDLE)
    {
      PFN_vkDestroyFramebuffer destroy = (PFN_vkDestroyFramebuffer)post_sym(post, "vkDestroyFramebuffer");
      if (destroy)
      {
        destroy(vk->device, post->postFramebuffers[i], NULL);
      }
      post->postFramebuffers[i] = VK_NULL_HANDLE;
    }
  }
  POST_DESTROY(vkDestroyFramebuffer, patternFramebuffer);
  POST_DESTROY(vkDestroyPipeline, postPipeline);
  POST_DESTROY(vkDestroyPipelineLayout, postLayout);
  POST_DESTROY(vkDestroyRenderPass, postPass);
  POST_DESTROY(vkDestroyPipeline, patternPipeline);
  POST_DESTROY(vkDestroyPipelineLayout, patternLayout);
  POST_DESTROY(vkDestroyRenderPass, patternPass);
  POST_DESTROY(vkDestroyBuffer, vertices);
  POST_DESTROY(vkFreeMemory, verticesMemory);
  POST_DESTROY(vkDestroyDescriptorPool, dsPool);
  POST_DESTROY(vkDestroyDescriptorSetLayout, dsLayout);
  POST_DESTROY(vkDestroySampler, sampler);
  POST_DESTROY(vkDestroyImageView, view);
  POST_DESTROY(vkDestroyImage, image);
  POST_DESTROY(vkFreeMemory, imageMemory);
#undef POST_DESTROY
}
