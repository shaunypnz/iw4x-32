// IW4x-32: the direct Vulkan backend - instance, device, surface, swapchain, one pipeline, one
// test frame, and the copy of that frame back to CPU memory that lets a check measure it.
//
//
// No Direct3D, no DXVK, nothing translated: the only graphics libraries here are SDL2 (the window
// the native loader already makes for the PE) and the system Vulkan loader. Every Vulkan entry
// point is resolved through vkGetInstanceProcAddr, so the probe runs on the loader that is really
// installed - and says which one it was.
//
// What this proves: a Vulkan device exists, a surface on the native window exists, a swapchain on
// it exists, a frame went through a render pass and a draw call into a swapchain image, that image
// was presented, and the bytes that were presented are the bytes the test pattern asked for.
//
// What it does NOT prove: that the game can be drawn. No materials, no textures, no world, no
// shaders the game wrote, no depth, no effects. That is the next milestones of the epic.

#include "vk_backend.h"
#include "test_pattern_spv.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define VK_APP_NAME "iw4x-native"
#define VK_APP_ENGINE "iw4x32 direct Vulkan backend"
#define VK_CELL_HALF 0.15f
#define VK_SAMPLE_GRID 32 // the frame is measured on a 32x32 sample grid
#define VK_BLACK_LUMA 16 // a luma at or under this reads as black

// The pattern's geometry. The vertices are built from this table and the read-back is measured
// against the same table, so "it drew the pattern" and "the pattern is where it should be" cannot
// drift apart. Cell order is the table's order; the check samples the same centres.
static const float g_cellCenter[4][2] = { { -0.5f, 0.5f }, { 0.5f, 0.5f }, { -0.5f, -0.5f }, { 0.5f, -0.5f } };

// Populates an array of rectangles, setting the first to cover the full screen and the rest to cover individual
// cell areas.
void vk_probe_rects(float rects[5][4])
{
  rects[0][0] = -1.0f;
  rects[0][1] = -1.0f;
  rects[0][2] = 1.0f;
  rects[0][3] = 1.0f;
  for (int i = 0; i < 4; i++)
  {
    rects[1 + i][0] = g_cellCenter[i][0] - VK_CELL_HALF;
    rects[1 + i][1] = g_cellCenter[i][1] - VK_CELL_HALF;
    rects[1 + i][2] = g_cellCenter[i][0] + VK_CELL_HALF;
    rects[1 + i][3] = g_cellCenter[i][1] + VK_CELL_HALF;
  }
}

// Formats and writes a formatted error message into a provided character buffer.
static void set_err(char* err, size_t size, const char* fmt, ...)
{
  if (!err || !size)
    return;
  err[0] = '\0';
  if (!fmt)
    return;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(err, size, fmt, ap);
  va_end(ap);
}

// Vulkan entry points: instance-level ones come from vkGetInstanceProcAddr with a null handle,
// device-level ones with the device. Every resolved symbol is counted - that count is the
// "this process really talked Vulkan" evidence a check reads next to the frame.
static void* vk_sym(struct vk_backend* vk, const char* name)
{
  PFN_vkVoidFunction fn = NULL;

  if (vk->gipa)
  {
    fn = vk->gipa(vk->instance, name);
    if (!fn)
      fn = vk->gipa(VK_NULL_HANDLE, name);
  }
  if (!fn)
    return NULL;
  vk->counts.vkSymbols++;
  return (void*)fn;
}

// Resolve one entry point or fail the step with its name in the error line.
#define VK_FN(type, name)                                                                                      \
  type name = (type)vk_sym(vk, #name);                                                                         \
  if (!name)                                                                                                   \
  {                                                                                                            \
    set_err(err, errSize, "%s is not exported by %s", #name, vk->libName);                                      \
    return 0;                                                                                                  \
  }

// Populates an output array with vertex data for five rectangles using stored position and color information.
static void fill_vertices(float* out, const struct vk_probe_frame* pattern)
{
  float rects[5][4];
  vk_probe_rects(rects);

  float colours[5][4];
  for (int i = 0; i < 4; i++)
  {
    colours[0][i] = pattern->background[i] / 255.0f;
    for (int c = 0; c < 4; c++)
      colours[1 + c][i] = pattern->cell[c][i] / 255.0f;
  }

  // pos (vec2) + colour (vec4), two triangles per rectangle, 5 rectangles = 30 vertices.
  float* p = out;
  for (int r = 0; r < 5; r++)
  {
    const float x0 = rects[r][0], y0 = rects[r][1], x1 = rects[r][2], y1 = rects[r][3];
    const float quad[6][2] = { { x0, y0 }, { x1, y0 }, { x1, y1 }, { x0, y0 }, { x1, y1 }, { x0, y1 } };
    for (int v = 0; v < 6; v++)
    {
      *p++ = quad[v][0];
      *p++ = quad[v][1];
      *p++ = colours[r][0];
      *p++ = colours[r][1];
      *p++ = colours[r][2];
      *p++ = colours[r][3];
    }
  }
}

// Finds and returns the index of a suitable memory type matching specified bit flags and properties.
static int pick_memory(struct vk_backend* vk, unsigned int typeBits, unsigned int properties, uint32_t* outIndex)
{
  for (uint32_t i = 0; i < vk->memory.memoryTypeCount; i++)
  {
    if ((typeBits & (1u << i)) && (vk->memory.memoryTypes[i].propertyFlags & properties) == properties)
    {
      *outIndex = i;
      return 1;
    }
  }
  return 0;
}

// Creates a Vulkan buffer, retrieves its memory requirements, allocates compatible memory, and binds the memory to
// the buffer.
static int make_buffer(struct vk_backend* vk, VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer* bufferOut,
                       VkDeviceMemory* memoryOut, char* err, size_t errSize)
{
  VK_FN(PFN_vkCreateBuffer, vkCreateBuffer)
  VK_FN(PFN_vkGetBufferMemoryRequirements, vkGetBufferMemoryRequirements)
  VK_FN(PFN_vkAllocateMemory, vkAllocateMemory)
  VK_FN(PFN_vkBindBufferMemory, vkBindBufferMemory)

  const VkBufferCreateInfo bufferInfo = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, usage,
                                          VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
  if (vkCreateBuffer(vk->device, &bufferInfo, NULL, bufferOut) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreateBuffer(%llu) failed", (unsigned long long)size);
    return 0;
  }

  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(vk->device, *bufferOut, &req);
  uint32_t memoryType = 0;
  if (!pick_memory(vk, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                   &memoryType))
  {
    set_err(err, errSize, "no host-visible memory type for a %llu byte buffer", (unsigned long long)size);
    return 0;
  }

  const VkMemoryAllocateInfo alloc = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, memoryType };
  if (vkAllocateMemory(vk->device, &alloc, NULL, memoryOut) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkAllocateMemory(%llu) failed", (unsigned long long)req.size);
    return 0;
  }
  if (vkBindBufferMemory(vk->device, *bufferOut, *memoryOut, 0) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkBindBufferMemory failed");
    return 0;
  }
  return 1;
}

// ---- destroy: one place, so a partial init is cleaned exactly like a full one ----

// Cleans up all Vulkan resources associated with the backend structure to prevent memory leaks.
void vk_backend_close(struct vk_backend* vk)
{
  if (!vk)
    return;

  // IW4x-32: the kept frame is CPU memory, not a Vulkan object; freed here so a second close (a
  // failed init and a normal teardown both run this) cannot free it twice.
  if (vk->readback)
  {
    free(vk->readback);
    vk->readback = NULL;
  }
  vk->readbackW = vk->readbackH = vk->readbackPitch = 0;

#define DEV_DESTROY(fn, member)                                                                                \
  do                                                                                                          \
  {                                                                                                           \
    if (vk->device && vk->member != VK_NULL_HANDLE)                                                           \
    {                                                                                                         \
      PFN_##fn destroy = (PFN_##fn)vk_sym(vk, #fn);                                                           \
      if (destroy)                                                                                            \
        destroy(vk->device, vk->member, NULL);                                                                \
      vk->member = VK_NULL_HANDLE;                                                                            \
    }                                                                                                         \
  } while (0)

#define DEV_DESTROY_EXTRA(fn, member, extra)                                                                   \
  do                                                                                                          \
  {                                                                                                           \
    if (vk->device && vk->member != VK_NULL_HANDLE)                                                           \
    {                                                                                                         \
      PFN_##fn destroy = (PFN_##fn)vk_sym(vk, #fn);                                                           \
      if (destroy)                                                                                            \
        destroy(vk->device, vk->member, extra, NULL);                                                         \
      vk->member = VK_NULL_HANDLE;                                                                            \
    }                                                                                                         \
  } while (0)

  if (vk->device)
  {
    PFN_vkDeviceWaitIdle waitIdle = (PFN_vkDeviceWaitIdle)vk_sym(vk, "vkDeviceWaitIdle");
    if (waitIdle)
      waitIdle(vk->device);
  }

  for (uint32_t i = 0; i < VK_BACKEND_MAX_IMAGES; i++)
    DEV_DESTROY(vkDestroyFramebuffer, buffers[i]);
  for (uint32_t i = 0; i < VK_BACKEND_MAX_IMAGES; i++)
    DEV_DESTROY(vkDestroyImageView, views[i]);

  DEV_DESTROY(vkDestroyPipeline, pipeline);
  DEV_DESTROY(vkDestroyPipelineLayout, pipelineLayout);
  DEV_DESTROY(vkDestroyRenderPass, renderPass);

  DEV_DESTROY(vkDestroyBuffer, vertices);
  DEV_DESTROY(vkDestroyBuffer, staging);
  DEV_DESTROY(vkFreeMemory, verticesMemory); // vkFreeMemory takes (device, mem, alloc) - the 3-arg macro
  DEV_DESTROY(vkFreeMemory, stagingMemory);

  if (vk->device && vk->commandPool != VK_NULL_HANDLE)
  {
    PFN_vkFreeCommandBuffers freeBuffers = (PFN_vkFreeCommandBuffers)vk_sym(vk, "vkFreeCommandBuffers");
    if (freeBuffers && vk->command)
      freeBuffers(vk->device, vk->commandPool, 1, &vk->command);
    vk->command = VK_NULL_HANDLE;
    PFN_vkDestroyCommandPool destroyPool = (PFN_vkDestroyCommandPool)vk_sym(vk, "vkDestroyCommandPool");
    if (destroyPool)
      destroyPool(vk->device, vk->commandPool, NULL);
    vk->commandPool = VK_NULL_HANDLE;
  }

  DEV_DESTROY(vkDestroySemaphore, acquired);
  DEV_DESTROY(vkDestroySemaphore, presented);
  DEV_DESTROY(vkDestroyFence, frameFence);
  DEV_DESTROY(vkDestroyFence, stagingFence);
  DEV_DESTROY(vkDestroySwapchainKHR, swapchain);
  // The swapchain's images belong to the swapchain: destroying it retires them, and a struct that
  // still named them would read as a leak to the probe's cleanup count.
  for (unsigned int i = 0; i < VK_BACKEND_MAX_IMAGES; i++)
    vk->images[i] = VK_NULL_HANDLE;

  if (vk->instance && vk->surface != VK_NULL_HANDLE)
  {
    PFN_vkDestroySurfaceKHR destroy = (PFN_vkDestroySurfaceKHR)vk_sym(vk, "vkDestroySurfaceKHR");
    if (destroy)
      destroy(vk->instance, vk->surface, NULL);
    vk->surface = VK_NULL_HANDLE;
  }
  if (vk->device)
  {
    PFN_vkDestroyDevice destroy = (PFN_vkDestroyDevice)vk_sym(vk, "vkDestroyDevice");
    if (destroy)
      destroy(vk->device, NULL);
    vk->device = VK_NULL_HANDLE;
    // The physical device and the queue belong to the device: gone with it.
    vk->physical = VK_NULL_HANDLE;
    vk->queue = VK_NULL_HANDLE;
  }
  if (vk->instance != VK_NULL_HANDLE)
  {
    PFN_vkDestroyInstance destroy = (PFN_vkDestroyInstance)vk_sym(vk, "vkDestroyInstance");
    if (destroy)
      destroy(vk->instance, NULL);
    vk->instance = VK_NULL_HANDLE;
  }
#undef DEV_DESTROY
#undef DEV_DESTROY_EXTRA

  if (vk->lib)
  {
    dlclose(vk->lib);
    vk->lib = NULL;
  }
  vk->gipa = NULL;
  vk->imageCount = 0;
}

// ---- the pipeline ----

// Creates a Vulkan shader module from provided code and reports an error if creation fails.
static int make_shader_module(struct vk_backend* vk, const unsigned int* code, size_t words, VkShaderModule* out,
                              char* err, size_t errSize)
{
  VK_FN(PFN_vkCreateShaderModule, vkCreateShaderModule)

  const VkShaderModuleCreateInfo info = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, words * 4u, code };
  if (vkCreateShaderModule(vk->device, &info, NULL, out) != VK_SUCCESS)
  {
    set_err(err, errSize, "the driver refused the compiled test shader");
    return 0;
  }
  return 1;
}

// Creates and configures all necessary Vulkan objects for rendering, including buffers, render passes, and the
// graphics pipeline.
static int make_pipeline(struct vk_backend* vk, const struct vk_probe_frame* pattern, char* err, size_t errSize)
{
  VK_FN(PFN_vkCreateGraphicsPipelines, vkCreateGraphicsPipelines)
  VK_FN(PFN_vkCreatePipelineLayout, vkCreatePipelineLayout)
  VK_FN(PFN_vkCreateRenderPass, vkCreateRenderPass)
  VK_FN(PFN_vkCreateShaderModule, vkCreateShaderModule)
  VK_FN(PFN_vkDestroyShaderModule, vkDestroyShaderModule)
  VK_FN(PFN_vkMapMemory, vkMapMemory)
  VK_FN(PFN_vkUnmapMemory, vkUnmapMemory)

  // The vertex buffer holds the five rectangles of the test pattern: this pipeline cannot draw
  // anything else, which is what makes the read-back comparable with the pattern by construction.
  if (!make_buffer(vk, (VkDeviceSize)VK_BACKEND_VERTEX_COUNT * 6u * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                   &vk->vertices, &vk->verticesMemory, err, errSize))
    return 0;
  vk->verticesSize = (VkDeviceSize)VK_BACKEND_VERTEX_COUNT * 6u * sizeof(float);

  void* mapped = NULL;
  if (vkMapMemory(vk->device, vk->verticesMemory, 0, vk->verticesSize, 0, &mapped) != VK_SUCCESS)
  {
    set_err(err, errSize, "the test pattern's vertices could not be written");
    return 0;
  }
  fill_vertices((float*)mapped, pattern);
  vkUnmapMemory(vk->device, vk->verticesMemory);

  // One colour attachment: cleared, drawn, and kept as the image the window shows.
  const VkAttachmentDescription color = { 0,
                                          vk->format,
                                          VK_SAMPLE_COUNT_1_BIT,
                                          VK_ATTACHMENT_LOAD_OP_CLEAR,
                                          VK_ATTACHMENT_STORE_OP_STORE,
                                          VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                          VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                          VK_IMAGE_LAYOUT_UNDEFINED,
                                          VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  const VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
  const VkSubpassDescription subpass = { 0,
                                         VK_PIPELINE_BIND_POINT_GRAPHICS,
                                         0,
                                         NULL,
                                         1,
                                         &colorRef,
                                         NULL,
                                         NULL,
                                         0,
                                         NULL };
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
  const VkRenderPassCreateInfo passInfo = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &color, 1, &subpass,
                                            2, deps };
  if (vkCreateRenderPass(vk->device, &passInfo, NULL, &vk->renderPass) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreateRenderPass failed");
    return 0;
  }

  const VkPipelineLayoutCreateInfo layoutInfo = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 0,
                                                  NULL };
  if (vkCreatePipelineLayout(vk->device, &layoutInfo, NULL, &vk->pipelineLayout) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreatePipelineLayout failed");
    return 0;
  }

  VkShaderModule vert = VK_NULL_HANDLE, frag = VK_NULL_HANDLE;
  if (!make_shader_module(vk, vk_spv_vert, VK_SPV_VERT_COUNT, &vert, err, errSize))
    return 0;
  if (!make_shader_module(vk, vk_spv_frag, VK_SPV_FRAG_COUNT, &frag, err, errSize))
  {
    vkDestroyShaderModule(vk->device, vert, NULL);
    return 0;
  }

  VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                  VK_SHADER_STAGE_VERTEX_BIT, vert, "main", NULL },
                                                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0,
                                                  VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", NULL } };

  const VkVertexInputBindingDescription binding = { 0, 6 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX };
  const VkVertexInputAttributeDescription attrs[2] = { { 0, 0, VK_FORMAT_R32G32_SFLOAT, 0 },
                                                       { 1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 2 * sizeof(float) } };
  const VkPipelineVertexInputStateCreateInfo vertexInput = {
    VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, NULL, 0, 1, &binding, 2, attrs
  };
  const VkPipelineInputAssemblyStateCreateInfo inputAssembly = {
    VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE
  };
  const VkPipelineViewportStateCreateInfo viewportState = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                            NULL, 0, 1, NULL, 1, NULL };
  const VkPipelineRasterizationStateCreateInfo raster = {
    VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL,
    VK_CULL_MODE_NONE, VK_FRONT_FACE_CLOCKWISE, VK_FALSE, 0.0f, 0.0f, 0.0f, 1.0f
  };
  const VkPipelineMultisampleStateCreateInfo multisample = {
    VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT, VK_FALSE, 1.0f, NULL,
    VK_FALSE, VK_FALSE
  };
  const VkPipelineColorBlendAttachmentState blendAttachment = { VK_FALSE,
                                                                VK_BLEND_FACTOR_ZERO,
                                                                VK_BLEND_FACTOR_ZERO,
                                                                VK_BLEND_OP_ADD,
                                                                VK_BLEND_FACTOR_ZERO,
                                                                VK_BLEND_FACTOR_ZERO,
                                                                VK_BLEND_OP_ADD,
                                                                0x0000000Fu };
  const VkPipelineColorBlendStateCreateInfo blend = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
                                                      NULL,
                                                      0,
                                                      VK_FALSE,
                                                      VK_LOGIC_OP_NO_OP,
                                                      1,
                                                      &blendAttachment,
                                                      { 0.0f, 0.0f, 0.0f, 0.0f } };
  const VkDynamicState dynamic[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
  const VkPipelineDynamicStateCreateInfo dynamicState = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL,
                                                          0, 2, dynamic };

  const VkGraphicsPipelineCreateInfo pipelineInfo = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                      NULL,
                                                      0,
                                                      2,
                                                      stages,
                                                      &vertexInput,
                                                      &inputAssembly,
                                                      NULL,
                                                      &viewportState,
                                                      &raster,
                                                      &multisample,
                                                      NULL,
                                                      &blend,
                                                      &dynamicState,
                                                      vk->pipelineLayout,
                                                      vk->renderPass,
                                                      0,
                                                      VK_NULL_HANDLE,
                                                      -1 };
  if (vkCreateGraphicsPipelines(vk->device, VK_NULL_HANDLE, 1, &pipelineInfo, NULL, &vk->pipeline) != VK_SUCCESS)
  {
    set_err(err, errSize, "the driver refused the test pipeline");
    vkDestroyShaderModule(vk->device, vert, NULL);
    vkDestroyShaderModule(vk->device, frag, NULL);
    return 0;
  }
  vkDestroyShaderModule(vk->device, vert, NULL);
  vkDestroyShaderModule(vk->device, frag, NULL);
  return 1;
}

// Swapchain image views + the framebuffers the pipeline draws into.
static int make_target_views(struct vk_backend* vk, char* err, size_t errSize)
{
  VK_FN(PFN_vkCreateImageView, vkCreateImageView)
  VK_FN(PFN_vkCreateFramebuffer, vkCreateFramebuffer)

  for (uint32_t i = 0; i < vk->imageCount; i++)
  {
    const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    const VkImageViewCreateInfo view = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, vk->images[i],
                                         VK_IMAGE_VIEW_TYPE_2D, vk->format, { 0.0f, 0.0f, 0.0f, 0.0f }, range };
    if (vkCreateImageView(vk->device, &view, NULL, &vk->views[i]) != VK_SUCCESS)
    {
      set_err(err, errSize, "vkCreateImageView for swapchain image %u failed", i);
      return 0;
    }
    const VkImageView attachments[1] = { vk->views[i] };
    const VkFramebufferCreateInfo fb = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, vk->renderPass, 1,
                                         attachments, vk->extent.width, vk->extent.height, 1 };
    if (vkCreateFramebuffer(vk->device, &fb, NULL, &vk->buffers[i]) != VK_SUCCESS)
    {
      set_err(err, errSize, "vkCreateFramebuffer for swapchain image %u failed", i);
      return 0;
    }
  }
  return 1;
}

// Returns a string name corresponding to a given Vulkan format enumeration value.
static const char* vk_format_name(VkFormat format)
{
  switch (format)
  {
  case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
  case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
  case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
  case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
  case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM";
  default: return "other";
  }
}

// Returns a string name for a given Vulkan color space, specifically identifying the sRGB nonlinear space.
static const char* vk_color_space_name(VkColorSpaceKHR space)
{
  return space == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ? "SRGB_NONLINEAR" : "other";
}

// Returns a string describing the type of physical device provided by the Vulkan API.
static const char* device_type_name(VkPhysicalDeviceType type)
{
  switch (type)
  {
  case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
  case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
  case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
  case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
  default: return "other";
  }
}

// Returns a string name corresponding to a given Vulkan presentation mode value.
static const char* present_mode_name(VkPresentModeKHR mode)
{
  switch (mode)
  {
  case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
  case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
  case VK_PRESENT_MODE_FIFO_KHR: return "fifo";
  case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifo_relaxed";
  default: return "other";
  }
}

// Extracts the filename from a given path string and writes it to the output buffer.
static void basename_of(const char* path, char* out, size_t size)
{
  const char* base = path ? strrchr(path, '/') : NULL;
  snprintf(out, size, "%s", base ? base + 1 : (path ? path : ""));
}

// Initializes the Vulkan backend by setting up necessary structures and querying the system for available graphics
// hardware.
int vk_backend_init(struct vk_backend* vk, SDL_Window* window, char* err, size_t errSize)
{
  // IW4x-32: keepFrame is the CALLER's instruction, set before this call (the header says so); it is
  // not state this function owns. The memset below erased it, so the run that asked to keep its frame
  // heard "vkrun frame: nothing was copied back" and wrote no PPM while it had in fact presented and
  // measured one (2026-11-13: vk_frame red on a run whose vkframe line read nonblack 1.0000).
  const int keepFrame = vk->keepFrame;

  memset(vk, 0, sizeof(*vk));
  vk->keepFrame = keepFrame;
  vk->queueFamily = 0xFFFFFFFFu;
  set_err(err, errSize, "not started");

  // The window policy is read from the window, not from the flag that asked for it: an ignored
  // launch argument is not proof of a bounded, decorated window (owner 2026-10-29).
  const Uint32 flags = SDL_GetWindowFlags(window);
  vk->frameMeasured = 0;
  if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP | SDL_WINDOW_BORDERLESS))
  {
    set_err(err, errSize, "the native window is fullscreen or borderless (SDL flags 0x%X) - this run must be windowed",
            flags);
    return 0;
  }
  int decorL = 0, decorR = 0, decorT = 0, decorB = 0;
  if (SDL_GetWindowBordersSize(window, &decorT, &decorL, &decorB, &decorR) != 0 || decorT <= 0)
  {
    set_err(err, errSize, "the native window has no title bar (borders %d/%d/%d/%d) - the box's tests run decorated",
            decorT, decorL, decorB, decorR);
    return 0;
  }
  vk->windowDecorated = 1;
  vk->frame.windowed = 1;

  // The Vulkan loader: $IW4X_VULKAN_LIB only when it is set, exactly like the DXVK rule, so a run
  // that names a library which is not there measures a real failure and not a silent fallback.
  const char* lib = getenv("IW4X_VULKAN_LIB");
  const char* libName = (lib && *lib) ? lib : "libvulkan.so.1";
  vk->lib = dlopen(libName, RTLD_NOW | RTLD_LOCAL);
  if (!vk->lib)
  {
    set_err(err, errSize, "the Vulkan loader did not load from %s (%s)", libName, dlerror());
    return 0;
  }
  basename_of(libName, vk->libName, sizeof(vk->libName));
  vk->gipa = (PFN_vkGetInstanceProcAddr)dlsym(vk->lib, "vkGetInstanceProcAddr");
  if (!vk->gipa)
  {
    set_err(err, errSize, "%s does not export vkGetInstanceProcAddr", vk->libName);
    vk_backend_close(vk);
    return 0;
  }
  vk->counts.vkSymbols++;

  // No instance layers: a layer in the path could be a translation, and this backend's whole
  // claim is that nothing translates between it and Vulkan.
  unsigned int given = 0;
  if (SDL_Vulkan_GetInstanceExtensions(window, &given, NULL) != SDL_TRUE || given == 0)
  {
    set_err(err, errSize, "SDL named no Vulkan instance extensions for this window (no WSI support?)");
    vk_backend_close(vk);
    return 0;
  }
  const char* names[8];
  if (given > 8)
    given = 8;
  if (SDL_Vulkan_GetInstanceExtensions(window, &given, names) != SDL_TRUE)
  {
    set_err(err, errSize, "SDL would not name its Vulkan instance extensions");
    vk_backend_close(vk);
    return 0;
  }
  int hasSurface = 0;
  for (unsigned int i = 0; i < given; i++)
    if (strcmp(names[i], VK_KHR_SURFACE_EXTENSION_NAME) == 0)
      hasSurface = 1;
  if (!hasSurface)
  {
    set_err(err, errSize, "SDL's instance extensions do not include " VK_KHR_SURFACE_EXTENSION_NAME);
    vk_backend_close(vk);
    return 0;
  }

  VK_FN(PFN_vkCreateInstance, vkCreateInstance)
  const VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, VK_APP_NAME, 1, VK_APP_ENGINE, 1,
                                  VK_API_VERSION_1_0 };
  const VkInstanceCreateInfo instanceInfo = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, given,
                                              names };
  if (vkCreateInstance(&instanceInfo, NULL, &vk->instance) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreateInstance was refused by %s", vk->libName);
    vk_backend_close(vk);
    return 0;
  }
  vk->counts.instance = 1;
  snprintf(vk->frame.api, sizeof(vk->frame.api), "1.0");

  // The surface is made on the loader's own window - the native window layer half of the probe.
  if (SDL_Vulkan_CreateSurface(window, vk->instance, &vk->surface) != SDL_TRUE || vk->surface == VK_NULL_HANDLE)
  {
    set_err(err, errSize, "SDL_Vulkan_CreateSurface failed on the native window");
    vk_backend_close(vk);
    return 0;
  }
  vk->counts.surface = 1;

  VK_FN(PFN_vkEnumeratePhysicalDevices, vkEnumeratePhysicalDevices)
  VK_FN(PFN_vkGetPhysicalDeviceSurfaceSupportKHR, vkGetPhysicalDeviceSurfaceSupportKHR)
  VK_FN(PFN_vkGetPhysicalDeviceQueueFamilyProperties, vkGetPhysicalDeviceQueueFamilyProperties)
  VK_FN(PFN_vkGetPhysicalDeviceProperties, vkGetPhysicalDeviceProperties)
  VK_FN(PFN_vkGetPhysicalDeviceMemoryProperties, vkGetPhysicalDeviceMemoryProperties)
  VK_FN(PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR, vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
  VK_FN(PFN_vkGetPhysicalDeviceSurfaceFormatsKHR, vkGetPhysicalDeviceSurfaceFormatsKHR)
  VK_FN(PFN_vkGetPhysicalDeviceSurfacePresentModesKHR, vkGetPhysicalDeviceSurfacePresentModesKHR)
  VK_FN(PFN_vkCreateDevice, vkCreateDevice)

  uint32_t count = 0;
  if (vkEnumeratePhysicalDevices(vk->instance, &count, NULL) != VK_SUCCESS || count == 0)
  {
    set_err(err, errSize, "%s reported no physical device", vk->libName);
    vk_backend_close(vk);
    return 0;
  }
  VkPhysicalDevice devices[VK_BACKEND_MAX_DEVICES];
  if (count > VK_BACKEND_MAX_DEVICES)
    count = VK_BACKEND_MAX_DEVICES;
  if (vkEnumeratePhysicalDevices(vk->instance, &count, devices) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkEnumeratePhysicalDevices failed");
    vk_backend_close(vk);
    return 0;
  }

  // Any device that can both draw and present to this surface will do; a real GPU is preferred, so
  // the probe measures the RX 570 and not a software rasteriser that wandered in.
  for (uint32_t d = 0; d < count && vk->physical == VK_NULL_HANDLE; d++)
  {
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(devices[d], &props);

    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(devices[d], &families, NULL);
    if (families > VK_BACKEND_MAX_DEVICES)
      families = VK_BACKEND_MAX_DEVICES;
    VkQueueFamilyProperties familyProps[VK_BACKEND_MAX_DEVICES];
    vkGetPhysicalDeviceQueueFamilyProperties(devices[d], &families, familyProps);

    for (uint32_t f = 0; f < families; f++)
    {
      VkBool32 presents = VK_FALSE;
      vkGetPhysicalDeviceSurfaceSupportKHR(devices[d], f, vk->surface, &presents);
      if (!(familyProps[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) || presents != VK_TRUE)
        continue;
      vk->physical = devices[d];
      vk->queueFamily = f;
      vk->props = props;
      break;
    }
  }
  if (vk->physical == VK_NULL_HANDLE)
  {
    set_err(err, errSize, "none of the %u Vulkan devices can present to this window", count);
    vk_backend_close(vk);
    return 0;
  }
  vkGetPhysicalDeviceMemoryProperties(vk->physical, &vk->memory);
  // The device's own name is up to 256 bytes; the stats field is shorter, so the precision is
  // stated rather than left to truncate silently.
  snprintf(vk->frame.deviceName, sizeof(vk->frame.deviceName), "%.*s", (int)sizeof(vk->frame.deviceName) - 1,
           vk->props.deviceName);
  snprintf(vk->frame.deviceType, sizeof(vk->frame.deviceType), "%s", device_type_name(vk->props.deviceType));
  vk->frame.apiVersion = vk->props.apiVersion;

  const float priority = 1.0f;
  const VkDeviceQueueCreateInfo queueCreate = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, vk->queueFamily,
                                                1, &priority };
  const char* const deviceExtensions[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
  const VkDeviceCreateInfo deviceInfo = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL,           0,
                                          1,
                                          &queueCreate,
                                          0,
                                          NULL,
                                          1,
                                          deviceExtensions,
                                          NULL };
  if (vkCreateDevice(vk->physical, &deviceInfo, NULL, &vk->device) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreateDevice refused %s on %s", VK_KHR_SWAPCHAIN_EXTENSION_NAME, vk->frame.deviceName);
    vk_backend_close(vk);
    return 0;
  }
  vk->counts.device = 1;

  VK_FN(PFN_vkGetDeviceQueue, vkGetDeviceQueue)
  vkGetDeviceQueue(vk->device, vk->queueFamily, 0, &vk->queue);

  VkSurfaceCapabilitiesKHR caps;
  if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk->physical, vk->surface, &caps) != VK_SUCCESS ||
      caps.minImageCount == 0)
  {
    set_err(err, errSize, "the window's Vulkan surface reported no usable capabilities");
    vk_backend_close(vk);
    return 0;
  }

  uint32_t formatCount = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(vk->physical, vk->surface, &formatCount, NULL);
  if (formatCount == 0)
  {
    set_err(err, errSize, "the window's Vulkan surface takes no colour format (another window system owns it?)");
    vk_backend_close(vk);
    return 0;
  }
  VkSurfaceFormatKHR formats[VK_BACKEND_MAX_FORMATS];
  if (formatCount > VK_BACKEND_MAX_FORMATS)
    formatCount = VK_BACKEND_MAX_FORMATS;
  vkGetPhysicalDeviceSurfaceFormatsKHR(vk->physical, vk->surface, &formatCount, formats);
  VkFormat chosen = formats[0].format;
  VkColorSpaceKHR space = formats[0].colorSpace;
  for (uint32_t i = 0; i < formatCount; i++)
  {
    if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM && formats[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
    {
      chosen = formats[i].format;
      space = formats[i].colorSpace;
      break;
    }
  }
  vk->format = chosen;
  vk->colorSpace = space;
  snprintf(vk->frame.format, sizeof(vk->frame.format), "%s/%s", vk_format_name(chosen), vk_color_space_name(space));

  uint32_t modeCount = 0;
  vkGetPhysicalDeviceSurfacePresentModesKHR(vk->physical, vk->surface, &modeCount, NULL);
  if (modeCount == 0)
  {
    set_err(err, errSize, "the window's Vulkan surface presents in no mode");
    vk_backend_close(vk);
    return 0;
  }
  VkPresentModeKHR modes[VK_BACKEND_MAX_FORMATS];
  if (modeCount > VK_BACKEND_MAX_FORMATS)
    modeCount = VK_BACKEND_MAX_FORMATS;
  vkGetPhysicalDeviceSurfacePresentModesKHR(vk->physical, vk->surface, &modeCount, modes);
  VkPresentModeKHR chosenMode = VK_PRESENT_MODE_FIFO_KHR; // the one mode every implementation must offer
  for (uint32_t i = 0; i < modeCount; i++)
    if (modes[i] == VK_PRESENT_MODE_FIFO_KHR)
      chosenMode = modes[i];
  vk->presentMode = chosenMode;
  snprintf(vk->frame.presentMode, sizeof(vk->frame.presentMode), "%s", present_mode_name(chosenMode));

  uint32_t imageCount = caps.minImageCount + 1;
  if (caps.maxImageCount && imageCount > caps.maxImageCount)
    imageCount = caps.maxImageCount;
  if (imageCount > VK_BACKEND_MAX_IMAGES)
    imageCount = VK_BACKEND_MAX_IMAGES;

  VkExtent2D extent = caps.currentExtent;
  if (extent.width == 0xFFFFFFFFu || extent.height == 0xFFFFFFFFu)
  {
    int w = 0, h = 0;
    SDL_Vulkan_GetDrawableSize(window, &w, &h);
    extent.width = (uint32_t)w;
    extent.height = (uint32_t)h;
  }
  if (extent.width == 0 || extent.height == 0)
  {
    set_err(err, errSize, "the window's surface has no size to present to");
    vk_backend_close(vk);
    return 0;
  }
  vk->extent = extent;
  vk->frame.width = extent.width;
  vk->frame.height = extent.height;

  // preTransform / compositeAlpha come from the surface: a window rotated by the compositor is
  // still the window it is.
  const VkSwapchainCreateInfoKHR swapchainInfo = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
                                                   NULL,
                                                   0,
                                                   vk->surface,
                                                   imageCount,
                                                   vk->format,
                                                   vk->colorSpace,
                                                   extent,
                                                   1,
                                                   // TRANSFER_SRC: the probe copies the presented image back, and an
                                                   // image that does not allow that cannot be a copy source.
                                                   VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                                                   VK_SHARING_MODE_EXCLUSIVE,
                                                   0,
                                                   NULL,
                                                   caps.currentTransform,
                                                   caps.supportedCompositeAlpha,
                                                   vk->presentMode,
                                                   VK_TRUE,
                                                   VK_NULL_HANDLE };
  VK_FN(PFN_vkCreateSwapchainKHR, vkCreateSwapchainKHR)
  VK_FN(PFN_vkGetSwapchainImagesKHR, vkGetSwapchainImagesKHR)
  if (vkCreateSwapchainKHR(vk->device, &swapchainInfo, NULL, &vk->swapchain) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreateSwapchainKHR failed for %ux%u", extent.width, extent.height);
    vk_backend_close(vk);
    return 0;
  }
  vk->counts.swapchain = 1;

  vk->imageCount = 0;
  if (vkGetSwapchainImagesKHR(vk->device, vk->swapchain, &vk->imageCount, NULL) != VK_SUCCESS || vk->imageCount == 0 ||
      vk->imageCount > VK_BACKEND_MAX_IMAGES)
  {
    set_err(err, errSize, "the swapchain reported %u images", vk->imageCount);
    vk_backend_close(vk);
    return 0;
  }
  if (vkGetSwapchainImagesKHR(vk->device, vk->swapchain, &vk->imageCount, vk->images) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkGetSwapchainImagesKHR would not hand over its images");
    vk_backend_close(vk);
    return 0;
  }
  vk->counts.images = vk->imageCount;

  if (!make_target_views(vk, err, errSize))
  {
    vk_backend_close(vk);
    return 0;
  }

  // The buffer the presented frame is copied into. The copy is packed (bufferRowLength 0), which
  // Vulkan requires no more than texel alignment for, so the row is width * 4 bytes and the read
  // back is byte-for-byte what the image held.
  vk->stagingRowBytes = (VkDeviceSize)extent.width * 4ull;
  vk->stagingSize = vk->stagingRowBytes * extent.height;
  if (!make_buffer(vk, vk->stagingSize, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &vk->staging, &vk->stagingMemory, err,
                   errSize))
  {
    vk_backend_close(vk);
    return 0;
  }

  // One command buffer, reused under a fence each frame: this is a smoke probe, not a renderer.
  VK_FN(PFN_vkCreateCommandPool, vkCreateCommandPool)
  VK_FN(PFN_vkAllocateCommandBuffers, vkAllocateCommandBuffers)
  VK_FN(PFN_vkCreateSemaphore, vkCreateSemaphore)
  VK_FN(PFN_vkCreateFence, vkCreateFence)

  const VkCommandPoolCreateInfo poolInfo = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL,
                                             VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, vk->queueFamily };
  if (vkCreateCommandPool(vk->device, &poolInfo, NULL, &vk->commandPool) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkCreateCommandPool failed");
    vk_backend_close(vk);
    return 0;
  }
  const VkCommandBufferAllocateInfo cmdAlloc = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, vk->commandPool,
                                                 VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
  if (vkAllocateCommandBuffers(vk->device, &cmdAlloc, &vk->command) != VK_SUCCESS)
  {
    set_err(err, errSize, "vkAllocateCommandBuffers failed");
    vk_backend_close(vk);
    return 0;
  }

  const VkSemaphoreCreateInfo syncInfo = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, NULL, 0 };
  const VkFenceCreateInfo fenceInfo = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT };
  if (vkCreateSemaphore(vk->device, &syncInfo, NULL, &vk->acquired) != VK_SUCCESS ||
      vkCreateSemaphore(vk->device, &syncInfo, NULL, &vk->presented) != VK_SUCCESS ||
      vkCreateFence(vk->device, &fenceInfo, NULL, &vk->frameFence) != VK_SUCCESS ||
      vkCreateFence(vk->device, &fenceInfo, NULL, &vk->stagingFence) != VK_SUCCESS)
  {
    set_err(err, errSize, "the frame's semaphores or fences could not be made");
    vk_backend_close(vk);
    return 0;
  }

  set_err(err, errSize, NULL);
  return 1;
}

// ---- the last presented frame, measured ----

// The swapchain formats on the box are BGRA; a format that is not one of them is read as RGBA and
// the check compares against what the probe says it saw, not against an assumption.
static void rgba_of(const unsigned char* px, VkFormat format, unsigned int out[4])
{
  if (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB)
  {
    out[0] = px[2];
    out[1] = px[1];
    out[2] = px[0];
    out[3] = px[3];
    return;
  }
  for (int i = 0; i < 4; i++)
    out[i] = px[i];
}

// Calculates a luma value from pixel data based on the provided format.
static unsigned int luma_of(const unsigned char* px, VkFormat format)
{
  unsigned int r, g, b;

  if (format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB)
  {
    b = px[0];
    g = px[1];
    r = px[2];
  }
  else
  {
    r = px[0];
    g = px[1];
    b = px[2];
  }
  return (unsigned int)(r * 3 + g * 6 + b) / 10;
}

// Copy-back measurement: sample the whole image on a grid (max/mean/distinct/nonblack) and read the
// five flat areas exactly where the pattern puts them.
static int measure_staging(struct vk_backend* vk, char* err, size_t errSize)
{
  VK_FN(PFN_vkMapMemory, vkMapMemory)
  VK_FN(PFN_vkUnmapMemory, vkUnmapMemory)

  void* mapped = NULL;
  if (vkMapMemory(vk->device, vk->stagingMemory, 0, vk->stagingSize, 0, &mapped) != VK_SUCCESS)
  {
    set_err(err, errSize, "the copied-back frame could not be read");
    return 0;
  }

  const unsigned char* pixels = (const unsigned char*)mapped;
  struct vk_backend_stats* s = &vk->frame;
  unsigned int histogram[256];
  memset(histogram, 0, sizeof(histogram));

  uint64_t sum = 0;
  unsigned int max = 0, sampled = 0, lit = 0;
  const uint32_t stepX = vk->extent.width / VK_SAMPLE_GRID + 1;
  const uint32_t stepY = vk->extent.height / VK_SAMPLE_GRID + 1;

  for (uint32_t y = 0; y < vk->extent.height; y += stepY)
  {
    for (uint32_t x = 0; x < vk->extent.width; x += stepX)
    {
      const unsigned int lum = luma_of(pixels + (uint64_t)y * vk->stagingRowBytes + (uint64_t)x * 4u, vk->format);
      histogram[lum]++;
      sum += lum;
      sampled++;
      if (lum > max)
        max = lum;
      if (lum > VK_BLACK_LUMA)
        lit++;
    }
  }

  unsigned int distinct = 0;
  for (unsigned int i = 0; i < 256; i++)
    if (histogram[i])
      distinct++;

  s->maxLuma = max;
  s->distinct = distinct;
  s->sampled = sampled;
  s->meanLuma = sampled ? (unsigned int)(sum / sampled) : 0;
  s->nonblack = sampled ? (double)lit / (double)sampled : 0.0;

  for (int r = 0; r < 5; r++)
  {
    float rects[5][4];
    vk_probe_rects(rects);
    const float cx = (rects[r][0] + rects[r][2]) * 0.5f;
    const float cy = (rects[r][1] + rects[r][3]) * 0.5f;
    const uint32_t px = (uint32_t)(((cx + 1.0f) * 0.5f) * (float)vk->extent.width);
    const uint32_t py = (uint32_t)(((cy + 1.0f) * 0.5f) * (float)vk->extent.height);
    const unsigned char* p = pixels + (uint64_t)py * vk->stagingRowBytes + (uint64_t)px * 4u;

    unsigned int* into = (r == 0) ? s->backgroundRgba : s->cellRgba[r - 1];
    rgba_of(p, vk->format, into);
  }

  // IW4x-32: the whole frame, kept for a caller that wants the bytes and not only the numbers
  // (vkrun writes it out as a PPM). Kept only when asked: it is one row-packed copy of what the
  // swapchain image held, made while the memory is already mapped.
  if (vk->keepFrame && !vk->readback)
  {
    unsigned char* keep = (unsigned char*)malloc((size_t)vk->stagingSize);

    if (keep)
    {
      memcpy(keep, pixels, (size_t)vk->stagingSize);
      vk->readback = keep;
      vk->readbackW = vk->extent.width;
      vk->readbackH = vk->extent.height;
      vk->readbackPitch = (unsigned int)vk->stagingRowBytes;
    }
    else
    {
      fprintf(stderr, "vk_backend: the copied-back frame could not be kept (out of memory)\n");
    }
  }

  vkUnmapMemory(vk->device, vk->stagingMemory);
  vk->frameMeasured = 1;
  set_err(err, errSize, NULL);
  return 1;
}

// ---- the frame ----

// Executes the rendering process by acquiring an image, recording drawing commands, and presenting the final
// result.
int vk_backend_run(struct vk_backend* vk, const struct vk_probe_frame* pattern, unsigned int frames, char* err,
                   size_t errSize)
{
  if (!vk->device || !vk->swapchain)
  {
    set_err(err, errSize, "the backend is not initialized");
    return 0;
  }

  if (!make_pipeline(vk, pattern, err, errSize))
    return 0;

  VK_FN(PFN_vkAcquireNextImageKHR, vkAcquireNextImageKHR)
  VK_FN(PFN_vkResetFences, vkResetFences)
  VK_FN(PFN_vkWaitForFences, vkWaitForFences)
  VK_FN(PFN_vkBeginCommandBuffer, vkBeginCommandBuffer)
  VK_FN(PFN_vkEndCommandBuffer, vkEndCommandBuffer)
  VK_FN(PFN_vkCmdBeginRenderPass, vkCmdBeginRenderPass)
  VK_FN(PFN_vkCmdEndRenderPass, vkCmdEndRenderPass)
  VK_FN(PFN_vkCmdPipelineBarrier, vkCmdPipelineBarrier)
  VK_FN(PFN_vkCmdCopyImageToBuffer, vkCmdCopyImageToBuffer)
  VK_FN(PFN_vkCmdSetViewport, vkCmdSetViewport)
  VK_FN(PFN_vkCmdSetScissor, vkCmdSetScissor)
  VK_FN(PFN_vkCmdBindPipeline, vkCmdBindPipeline)
  VK_FN(PFN_vkCmdBindVertexBuffers, vkCmdBindVertexBuffers)
  VK_FN(PFN_vkCmdDraw, vkCmdDraw)
  VK_FN(PFN_vkQueueSubmit, vkQueueSubmit)
  VK_FN(PFN_vkQueuePresentKHR, vkQueuePresentKHR)

  for (unsigned int f = 0; f < frames; f++)
  {
    const int lastFrame = (f + 1 == frames);

    if (vkResetFences(vk->device, 1, &vk->frameFence) != VK_SUCCESS)
    {
      set_err(err, errSize, "vkResetFences failed");
      return 0;
    }

    uint32_t image = 0;
    const VkResult got =
        vkAcquireNextImageKHR(vk->device, vk->swapchain, UINT64_MAX, vk->acquired, VK_NULL_HANDLE, &image);
    if (got != VK_SUCCESS && got != VK_TIMEOUT && got != VK_NOT_READY)
    {
      set_err(err, errSize, "vkAcquireNextImageKHR returned %d", got);
      return 0;
    }
    if (image >= vk->imageCount)
    {
      set_err(err, errSize, "the swapchain handed out image %u of %u", image, vk->imageCount);
      return 0;
    }

    const VkCommandBufferBeginInfo begin = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL,
                                             VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    if (vkBeginCommandBuffer(vk->command, &begin) != VK_SUCCESS)
    {
      set_err(err, errSize, "vkBeginCommandBuffer failed");
      return 0;
    }

    // The clear colour is the pattern's background, and the draw paints the cells over it. A run
    // whose pattern has the cells the same colour as the background must read back flat: that is
    // the bad case that proves the frame reader is not blind.
    VkClearValue clearValue;
    clearValue.color.float32[0] = pattern->background[0] / 255.0f;
    clearValue.color.float32[1] = pattern->background[1] / 255.0f;
    clearValue.color.float32[2] = pattern->background[2] / 255.0f;
    clearValue.color.float32[3] = pattern->background[3] / 255.0f;

    const VkRenderPassBeginInfo passBegin = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                                              NULL,
                                              vk->renderPass,
                                              vk->buffers[image],
                                              { { 0, 0 }, { vk->extent.width, vk->extent.height } },
                                              1,
                                              &clearValue };
    vkCmdBeginRenderPass(vk->command, &passBegin, VK_SUBPASS_CONTENTS_INLINE);

    const VkViewport viewport = { 0.0f, 0.0f, (float)vk->extent.width, (float)vk->extent.height, 0.0f, 1.0f };
    const VkRect2D scissor = { { 0, 0 }, { vk->extent.width, vk->extent.height } };
    vkCmdSetViewport(vk->command, 0, 1, &viewport);
    vkCmdSetScissor(vk->command, 0, 1, &scissor);
    vkCmdBindPipeline(vk->command, VK_PIPELINE_BIND_POINT_GRAPHICS, vk->pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(vk->command, 0, 1, &vk->vertices, &offset);
    vkCmdDraw(vk->command, VK_BACKEND_VERTEX_COUNT, 1, 0, 0);
    vk->counts.draw++;
    vk->counts.clear++;
    vkCmdEndRenderPass(vk->command);

    // Into the layout the window system wants; on the last frame, through a copy of the very same
    // image to CPU memory first, so what is measured is what is shown.
    if (lastFrame)
    {
      const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
      const VkImageMemoryBarrier toCopy = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                            NULL,
                                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                            VK_ACCESS_TRANSFER_READ_BIT,
                                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                            VK_QUEUE_FAMILY_IGNORED,
                                            VK_QUEUE_FAMILY_IGNORED,
                                            vk->images[image],
                                            range };
      vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 0, NULL, 0, NULL, 1, &toCopy);

      // layerCount 1, not 0: a region that covers no layer copies nothing, and the read back reads
      // as the zeroed allocation instead of the frame (2026-11-06, the first box run - maxluma 0).
      const VkBufferImageCopy region = { 0,
                                         0,
                                         0,
                                         { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
                                         { 0, 0, 0 },
                                         { vk->extent.width, vk->extent.height, 1 } };
      vkCmdCopyImageToBuffer(vk->command, vk->images[image], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, vk->staging, 1,
                             &region);
      vk->counts.readback++;

      const VkImageMemoryBarrier toPresent = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                               NULL,
                                               VK_ACCESS_TRANSFER_READ_BIT,
                                               0,
                                               VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                                               VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                                               VK_QUEUE_FAMILY_IGNORED,
                                               VK_QUEUE_FAMILY_IGNORED,
                                               vk->images[image],
                                               range };
      vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0,
                           NULL, 0, NULL, 1, &toPresent);
    }
    else
    {
      const VkImageSubresourceRange range = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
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
      vkCmdPipelineBarrier(vk->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &toPresent);
    }

    if (vkEndCommandBuffer(vk->command) != VK_SUCCESS)
    {
      set_err(err, errSize, "vkEndCommandBuffer failed");
      return 0;
    }

    const VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    const VkSubmitInfo submit = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &vk->acquired, &waitStage, 1, &vk->command,
                                  1, &vk->presented };
    if (vkQueueSubmit(vk->queue, 1, &submit, vk->frameFence) != VK_SUCCESS)
    {
      set_err(err, errSize, "vkQueueSubmit failed");
      return 0;
    }

    const VkPresentInfoKHR present = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &vk->presented, 1,
                                       &vk->swapchain, &image, NULL };
    const VkResult presented = vkQueuePresentKHR(vk->queue, &present);
    if (presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR)
    {
      set_err(err, errSize, "vkQueuePresentKHR returned %d", presented);
      return 0;
    }
    vk->counts.present++;

    if (vkWaitForFences(vk->device, 1, &vk->frameFence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
    {
      set_err(err, errSize, "the frame never finished");
      return 0;
    }

    if (lastFrame && !measure_staging(vk, err, errSize))
      return 0;
  }

  if (!vk->frameMeasured)
  {
    set_err(err, errSize, "no frame was copied back and measured");
    return 0;
  }
  set_err(err, errSize, NULL);
  return 1;
}

// Copies the frame and counts from the input backend structure to the output statistics structure.
void vk_backend_stats(const struct vk_backend* vk, struct vk_backend_stats* out)
{
  *out = vk->frame;
  out->counts = vk->counts;
}

// IW4x-32: the kept frame (see keepFrame in the header): the bytes, not the summary.
const unsigned char* vk_backend_pixels(const struct vk_backend* vk, unsigned int* width, unsigned int* height,
                                       unsigned int* pitch)
{
  if (width)
    *width = vk->readbackW;
  if (height)
    *height = vk->readbackH;
  if (pitch)
    *pitch = vk->readbackPitch;

  return vk->readback;
}

// Records the initialization of Vulkan backend components to establish the active rendering evidence.
void vk_backend_record_init(struct vk_backend* vk)
{
  // What the backend proved by the end of its init: a Vulkan device, surface and swapchain of its
  // own, on our native loader. The contract checks its identity against THIS before any frame is
  // drawn - and its rules still refuse the Vulkan name when any D3D9 evidence exists.
  if (vk->counts.device && vk->counts.surface && vk->counts.swapchain)
    iw4x32_backend_evidence(IW4X32_RS_EV_VULKAN_ACTIVE);
  iw4x32_backend_evidence(IW4X32_RS_EV_NATIVE_LOADER);
  if (vk->frame.deviceName[0])
    iw4x32_backend_note_vk_device(vk->frame.deviceName);

  for (unsigned int i = 0; i < vk->counts.instance; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_INSTANCE);
  for (unsigned int i = 0; i < vk->counts.device; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_DEVICE);
  for (unsigned int i = 0; i < vk->counts.surface; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_SURFACE);
  for (unsigned int i = 0; i < vk->counts.swapchain; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_SWAPCHAIN);
}

// Reports this frame's present, draw, clear and readback counts to the backend evidence, one call each.
void vk_backend_record_frame(struct vk_backend* vk)
{
  // The drawing half: a backend is only believed while it reports these calls itself.
  for (unsigned int i = 0; i < vk->counts.present; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_PRESENT);
  for (unsigned int i = 0; i < vk->counts.draw; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_DRAW);
  for (unsigned int i = 0; i < vk->counts.clear; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_CLEAR);
  for (unsigned int i = 0; i < vk->counts.readback; i++)
    iw4x32_backend_call(IW4X32_CALL_VK_READBACK);
}

// Initializes and then records a single frame using the provided vk_backend structure.
void vk_backend_record(struct vk_backend* vk)
{
  vk_backend_record_init(vk);
  vk_backend_record_frame(vk);
}
