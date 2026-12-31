// IW4x-32: wounds_vk.c - bullet wounds on the bodies, as one small Vulkan pass. See wounds_vk.h.

#include "wounds_vk.h"
#include "wounds_spv.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// Says why something could not be made, and answers 0.
static int wounds_err(char* err, size_t errSize, const char* fmt, ...)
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

// Tells if a shader can read this depth format.
int iw4x32_wounds_depth_ok(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical,
                           VkFormat depth)
{
  PFN_vkGetPhysicalDeviceFormatProperties ask;
  VkFormatProperties p;

  ask = gipa ? (PFN_vkGetPhysicalDeviceFormatProperties)gipa(instance, "vkGetPhysicalDeviceFormatProperties") : NULL;
  if (!ask || !physical)
  {
    return 0;
  }
  memset(&p, 0, sizeof(p));
  ask(physical, depth, &p);
  return (p.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

// Every entry point up front, so a missing one fails init by name instead of a frame later.
static int wounds_resolve(struct iw4x32_wounds* fx, char* err, size_t errSize)
{
#define W_FN(name)                                                                                             \
  fx->fn.name = (PFN_vk##name)fx->dev.gipa(fx->dev.instance, "vk" #name);                                      \
  if (!fx->fn.name)                                                                                            \
  {                                                                                                            \
    return wounds_err(err, errSize, "vk%s is not exported", #name);                                            \
  }
  W_FN(CreateShaderModule)
  W_FN(DestroyShaderModule)
  W_FN(CreateSampler)
  W_FN(DestroySampler)
  W_FN(CreateDescriptorSetLayout)
  W_FN(DestroyDescriptorSetLayout)
  W_FN(CreatePipelineLayout)
  W_FN(DestroyPipelineLayout)
  W_FN(CreateRenderPass)
  W_FN(DestroyRenderPass)
  W_FN(CreateGraphicsPipelines)
  W_FN(DestroyPipeline)
  W_FN(CreateDescriptorPool)
  W_FN(DestroyDescriptorPool)
  W_FN(AllocateDescriptorSets)
  W_FN(UpdateDescriptorSets)
  W_FN(CreateImageView)
  W_FN(DestroyImageView)
  W_FN(CreateFramebuffer)
  W_FN(DestroyFramebuffer)
  W_FN(CmdBeginRenderPass)
  W_FN(CmdEndRenderPass)
  W_FN(CmdBindPipeline)
  W_FN(CmdBindDescriptorSets)
  W_FN(CmdPushConstants)
  W_FN(CmdSetViewport)
  W_FN(CmdSetScissor)
  W_FN(CmdDraw)
#undef W_FN
  return 1;
}

// Takes back what a failed init had made.
static void wounds_undo(struct iw4x32_wounds* fx)
{
  VkDevice d = fx->dev.device;

  if (fx->pipe) fx->fn.DestroyPipeline(d, fx->pipe, NULL);
  if (fx->pass) fx->fn.DestroyRenderPass(d, fx->pass, NULL);
  if (fx->layout) fx->fn.DestroyPipelineLayout(d, fx->layout, NULL);
  if (fx->pool) fx->fn.DestroyDescriptorPool(d, fx->pool, NULL);
  if (fx->setLayout) fx->fn.DestroyDescriptorSetLayout(d, fx->setLayout, NULL);
  if (fx->sampler) fx->fn.DestroySampler(d, fx->sampler, NULL);
  memset(fx, 0, sizeof(*fx));
}

// One shader module out of the generated words.
static VkShaderModule wounds_module(struct iw4x32_wounds* fx, const unsigned int* words, size_t count)
{
  VkShaderModuleCreateInfo mi;
  VkShaderModule m = VK_NULL_HANDLE;

  memset(&mi, 0, sizeof(mi));
  mi.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  mi.codeSize = count * sizeof(unsigned int);
  mi.pCode = (const uint32_t*)words;
  return fx->fn.CreateShaderModule(fx->dev.device, &mi, NULL, &m) == VK_SUCCESS ? m : VK_NULL_HANDLE;
}

// The pipeline: a strip of four without vertices, no depth test, and a blend that only multiplies the picture.
static int wounds_pipeline(struct iw4x32_wounds* fx)
{
  static const VkDynamicState dynamic[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineShaderStageCreateInfo stage[2];
  VkPipelineVertexInputStateCreateInfo vi;
  VkPipelineInputAssemblyStateCreateInfo ia;
  VkPipelineViewportStateCreateInfo vs;
  VkPipelineRasterizationStateCreateInfo rs;
  VkPipelineMultisampleStateCreateInfo ms;
  VkPipelineColorBlendAttachmentState ba;
  VkPipelineColorBlendStateCreateInfo cb;
  VkPipelineDynamicStateCreateInfo dy;
  VkGraphicsPipelineCreateInfo info;
  VkResult r = VK_ERROR_INITIALIZATION_FAILED;

  memset(stage, 0, sizeof(stage));
  stage[0].sType = stage[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stage[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stage[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stage[0].module = wounds_module(fx, iw4x32_spv_wound_vert, IW4X32_SPV_WOUND_VERT_WORDS);
  stage[1].module = wounds_module(fx, iw4x32_spv_wound_frag, IW4X32_SPV_WOUND_FRAG_WORDS);
  stage[0].pName = stage[1].pName = "main";
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  memset(&ia, 0, sizeof(ia));
  ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  memset(&vs, 0, sizeof(vs));
  vs.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  vs.viewportCount = vs.scissorCount = 1;
  memset(&rs, 0, sizeof(rs));
  rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  rs.lineWidth = 1.0f;
  memset(&ms, 0, sizeof(ms));
  ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  memset(&ba, 0, sizeof(ba));
  ba.blendEnable = VK_TRUE;
  ba.srcColorBlendFactor = VK_BLEND_FACTOR_DST_COLOR;
  ba.dstColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  ba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
  ba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  ba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT;
  memset(&cb, 0, sizeof(cb));
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &ba;
  memset(&dy, 0, sizeof(dy));
  dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dy.dynamicStateCount = 2;
  dy.pDynamicStates = dynamic;
  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  info.stageCount = 2;
  info.pStages = stage;
  info.pVertexInputState = &vi;
  info.pInputAssemblyState = &ia;
  info.pViewportState = &vs;
  info.pRasterizationState = &rs;
  info.pMultisampleState = &ms;
  info.pColorBlendState = &cb;
  info.pDynamicState = &dy;
  info.layout = fx->layout;
  info.renderPass = fx->pass;
  if (stage[0].module && stage[1].module)
  {
    r = fx->fn.CreateGraphicsPipelines(fx->dev.device, VK_NULL_HANDLE, 1, &info, NULL, &fx->pipe);
  }
  if (stage[0].module) fx->fn.DestroyShaderModule(fx->dev.device, stage[0].module, NULL);
  if (stage[1].module) fx->fn.DestroyShaderModule(fx->dev.device, stage[1].module, NULL);
  if (r != VK_SUCCESS)
  {
    fx->pipe = VK_NULL_HANDLE;
  }
  return r == VK_SUCCESS;
}

// Builds everything that does not depend on the picture's size.
int iw4x32_wounds_init(struct iw4x32_wounds* fx, const struct iw4x32_wounds_device* dev, VkFormat color, char* err,
                       size_t errSize)
{
  VkSamplerCreateInfo si;
  VkDescriptorSetLayoutBinding b;
  VkDescriptorSetLayoutCreateInfo li;
  VkPushConstantRange push;
  VkPipelineLayoutCreateInfo pi;
  VkDescriptorPoolSize size;
  VkDescriptorPoolCreateInfo po;
  VkDescriptorSetAllocateInfo ai;
  VkAttachmentDescription at;
  VkAttachmentReference ref;
  VkSubpassDescription sub;
  VkSubpassDependency dep[2];
  VkRenderPassCreateInfo rp;

  memset(fx, 0, sizeof(*fx));
  if (!dev || !dev->gipa || !dev->instance || !dev->physical || !dev->device)
  {
    return wounds_err(err, errSize, "no device to build on");
  }
  fx->dev = *dev;
  if (!wounds_resolve(fx, err, errSize))
  {
    return 0;
  }
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  memset(&b, 0, sizeof(b));
  b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  b.descriptorCount = 1;
  b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
  memset(&li, 0, sizeof(li));
  li.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  li.bindingCount = 1;
  li.pBindings = &b;
  size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  size.descriptorCount = 1;
  memset(&po, 0, sizeof(po));
  po.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  po.maxSets = 1;
  po.poolSizeCount = 1;
  po.pPoolSizes = &size;
  push.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  push.offset = 0;
  push.size = sizeof(struct iw4x32_wounds_push);
  memset(&pi, 0, sizeof(pi));
  pi.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  pi.setLayoutCount = 1;
  pi.pSetLayouts = &fx->setLayout;
  pi.pushConstantRangeCount = 1;
  pi.pPushConstantRanges = &push;
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &fx->setLayout;
  memset(&at, 0, sizeof(at));
  at.format = color;
  at.samples = VK_SAMPLE_COUNT_1_BIT;
  at.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  at.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  at.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  at.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  at.initialLayout = at.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  ref.attachment = 0;
  ref.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  memset(&sub, 0, sizeof(sub));
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1;
  sub.pColorAttachments = &ref;
  // The picture's own draws before it, and the next ones after it: the caller has no barrier for the colour
  memset(dep, 0, sizeof(dep));
  dep[0].srcSubpass = VK_SUBPASS_EXTERNAL;
  dep[0].dstSubpass = 0;
  dep[0].srcStageMask = dep[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  dep[0].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dep[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  dep[1] = dep[0];
  dep[1].srcSubpass = 0;
  dep[1].dstSubpass = VK_SUBPASS_EXTERNAL;
  memset(&rp, 0, sizeof(rp));
  rp.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  rp.attachmentCount = 1;
  rp.pAttachments = &at;
  rp.subpassCount = 1;
  rp.pSubpasses = &sub;
  rp.dependencyCount = 2;
  rp.pDependencies = dep;
  if (fx->fn.CreateSampler(dev->device, &si, NULL, &fx->sampler) != VK_SUCCESS ||
      fx->fn.CreateDescriptorSetLayout(dev->device, &li, NULL, &fx->setLayout) != VK_SUCCESS ||
      fx->fn.CreateDescriptorPool(dev->device, &po, NULL, &fx->pool) != VK_SUCCESS ||
      fx->fn.CreatePipelineLayout(dev->device, &pi, NULL, &fx->layout) != VK_SUCCESS ||
      fx->fn.CreateRenderPass(dev->device, &rp, NULL, &fx->pass) != VK_SUCCESS)
  {
    wounds_undo(fx);
    return wounds_err(err, errSize, "the device refused a sampler, a layout, a pool or the pass");
  }
  ai.descriptorPool = fx->pool;
  if (fx->fn.AllocateDescriptorSets(dev->device, &ai, &fx->set) != VK_SUCCESS || !wounds_pipeline(fx))
  {
    wounds_undo(fx);
    return wounds_err(err, errSize, "the device refused the set or the pipeline");
  }
  fx->ready = 1;
  return 1;
}

// The view and the framebuffer for the picture as it is now. The queue must be idle.
int iw4x32_wounds_size(struct iw4x32_wounds* fx, VkImageView color, VkImage depth, VkFormat depthFormat, uint32_t w,
                       uint32_t h, char* err, size_t errSize)
{
  VkImageViewCreateInfo vi;
  VkFramebufferCreateInfo fi;
  VkDescriptorImageInfo ii;
  VkWriteDescriptorSet wr;

  if (!fx->ready || !color || !depth || !w || !h)
  {
    return wounds_err(err, errSize, "nothing to draw on");
  }
  iw4x32_wounds_drop(fx);
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = depth;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = depthFormat;
  vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  memset(&fi, 0, sizeof(fi));
  fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fi.renderPass = fx->pass;
  fi.attachmentCount = 1;
  fi.pAttachments = &color;
  fi.width = w;
  fi.height = h;
  fi.layers = 1;
  if (fx->fn.CreateImageView(fx->dev.device, &vi, NULL, &fx->depthView) != VK_SUCCESS ||
      fx->fn.CreateFramebuffer(fx->dev.device, &fi, NULL, &fx->fb) != VK_SUCCESS)
  {
    iw4x32_wounds_drop(fx);
    return wounds_err(err, errSize, "the device refused the depth's view or the framebuffer");
  }
  ii.sampler = fx->sampler;
  ii.imageView = fx->depthView;
  ii.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  memset(&wr, 0, sizeof(wr));
  wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  wr.dstSet = fx->set;
  wr.descriptorCount = 1;
  wr.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  wr.pImageInfo = &ii;
  fx->fn.UpdateDescriptorSets(fx->dev.device, 1, &wr, 0, NULL);
  fx->w = w;
  fx->h = h;
  return 1;
}

static float dot3(const float* a, const float* b)
{
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void cross3(const float* a, const float* b, float* o)
{
  o[0] = a[1] * b[2] - a[2] * b[1];
  o[1] = a[2] * b[0] - a[0] * b[2];
  o[2] = a[0] * b[1] - a[1] * b[0];
}

#define WOUND_DEEP 5.0f   // how far off the hit's own depth the skin may be: the hit is on a box around the bone
#define WOUND_SOAK 5.0f   // seconds until the cloth has drunk all it will
#define WOUND_FAR 2600.0f // from here on it is less than a pixel's worth

// Where a wound is on the screen, and how its pixels find the wound's own space.
int iw4x32_wounds_place(const struct iw4x32_wound* wound, const struct iw4x32_wounds_view* view,
                        struct iw4x32_wounds_push* push)
{
  const float *X = view->clip[0], *Y = view->clip[1], *Z = view->clip[2], *W = view->clip[3];
  float axis[3][3], rel[3], inv[3][3], back[4][3], lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
  float len = sqrtf(dot3(wound->out, wound->out)), det, spin, away, deep;
  int i, k, front = 0, behind = 0;

  if (!(len > 1e-4f) || !(wound->radius > 0.01f) || !(wound->strength > 0.0f))
  {
    return 0;
  }
  for (i = 0; i < 3; i++)
  {
    axis[2][i] = wound->out[i] / len;
    rel[i] = wound->pos[i] - view->eye[i];
  }
  away = sqrtf(dot3(rel, rel));
  if (!(away < WOUND_FAR))
  {
    return 0; // too far, or not a number
  }
  {
    const float up[3] = {fabsf(axis[2][2]) < 0.9f ? 0.0f : 1.0f, 0.0f, fabsf(axis[2][2]) < 0.9f ? 1.0f : 0.0f};
    float a[3], b[3], c, s;

    cross3(up, axis[2], a);
    len = sqrtf(dot3(a, a));
    for (i = 0; i < 3; i++)
    {
      a[i] /= len;
    }
    cross3(axis[2], a, b);
    spin = wound->seed * 2.399963f; // turned its own way
    c = cosf(spin);
    s = sinf(spin);
    for (i = 0; i < 3; i++)
    {
      axis[0][i] = a[i] * c + b[i] * s;
      axis[1][i] = b[i] * c - a[i] * s;
    }
  }
  deep = WOUND_DEEP / wound->radius;
  for (i = 0; i < 8; i++) // the corners of its box
  {
    float p[3], w, x, y;

    for (k = 0; k < 3; k++)
    {
      p[k] = rel[k] + wound->radius * ((i & 1 ? axis[0][k] : -axis[0][k]) + (i & 2 ? axis[1][k] : -axis[1][k]) +
                                       deep * (i & 4 ? axis[2][k] : -axis[2][k]));
    }
    w = dot3(W, p) + W[3];
    if (w < 1.0f)
    {
      behind++;
      continue;
    }
    front++;
    x = (dot3(X, p) + X[3]) / w;
    y = (dot3(Y, p) + Y[3]) / w;
    lo[0] = x < lo[0] ? x : lo[0];
    hi[0] = x > hi[0] ? x : hi[0];
    lo[1] = y < lo[1] ? y : lo[1];
    hi[1] = y > hi[1] ? y : hi[1];
  }
  if (!front)
  {
    return 0;
  }
  for (k = 0; k < 2; k++)
  {
    lo[k] = behind || lo[k] < -1.0f ? -1.0f : lo[k]; // partly behind the eye: anywhere
    hi[k] = behind || hi[k] > 1.0f ? 1.0f : hi[k];
    if (!(lo[k] < hi[k]))
    {
      return 0;
    }
  }

  // The inverse of the x, y and w rows: p = back[0] * (x w) + back[1] * (y w) + back[2] * w + back[3]
  cross3(Y, W, inv[0]);
  cross3(W, X, inv[1]);
  cross3(X, Y, inv[2]);
  det = dot3(X, inv[0]);
  if (!(fabsf(det) > 1e-12f))
  {
    return 0;
  }
  for (k = 0; k < 3; k++)
  {
    back[0][k] = inv[0][k] / det;
    back[1][k] = inv[1][k] / det;
    back[2][k] = inv[2][k] / det;
    back[3][k] = -(back[0][k] * X[3] + back[1][k] * Y[3] + back[2][k] * W[3]);
  }
  memset(push, 0, sizeof(*push));
  for (k = 0; k < 3; k++)
  {
    float off[3];

    for (i = 0; i < 3; i++)
    {
      off[i] = back[3][i] - rel[i];
    }
    push->dx[k] = dot3(axis[k], back[0]) / wound->radius;
    push->dy[k] = dot3(axis[k], back[1]) / wound->radius;
    push->d1[k] = dot3(axis[k], back[2]) / wound->radius;
    push->d0[k] = dot3(axis[k], off) / wound->radius;
  }
  push->dx[3] = dot3(Z, back[2]);        // z / w = A + B / w
  push->dy[3] = dot3(Z, back[3]) + Z[3];
  push->d1[3] = wound->seed;
  push->d0[3] = 1.0f - expf(-2.5f * (wound->age > 0.0f ? wound->age : 0.0f) / WOUND_SOAK);
  push->view[0] = view->vp.x;
  push->view[1] = view->vp.y;
  push->view[2] = 2.0f / view->vp.width;
  push->view[3] = 2.0f / view->vp.height;
  push->range[0] = view->vp.minDepth;
  push->range[1] = view->vp.maxDepth;
  push->range[2] = deep;
  push->range[3] = wound->strength * (away < WOUND_FAR * 0.6f ? 1.0f : (WOUND_FAR - away) / (WOUND_FAR * 0.4f));
  push->look[0] = -axis[0][2];
  push->look[1] = -axis[1][2];
  push->look[2] = (float)wound->kind;
  push->rect[0] = lo[0];
  push->rect[1] = -hi[1]; // up is negative in Vulkan's clip space
  push->rect[2] = hi[0];
  push->rect[3] = -lo[1];
  return 1;
}

// Records the pass, one strip for each wound in the picture.
uint32_t iw4x32_wounds_record(struct iw4x32_wounds* fx, VkCommandBuffer cmd, const struct iw4x32_wound* wound,
                              uint32_t count, const struct iw4x32_wounds_view* view)
{
  struct iw4x32_wounds_push push;
  VkRenderPassBeginInfo bi;
  VkViewport vp = view->vp;
  VkRect2D sc;
  uint32_t i, drawn = 0;

  if (!fx->ready || !fx->fb || !cmd || !(vp.width > 0.0f) || !(vp.height > 0.0f) || !(vp.maxDepth > vp.minDepth))
  {
    return 0;
  }
  for (i = 0; i < count; i++)
  {
    if (!iw4x32_wounds_place(&wound[i], view, &push))
    {
      continue;
    }
    if (!drawn++)
    {
      memset(&bi, 0, sizeof(bi));
      bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
      bi.renderPass = fx->pass;
      bi.framebuffer = fx->fb;
      bi.renderArea.extent.width = fx->w;
      bi.renderArea.extent.height = fx->h;
      sc = bi.renderArea;
      vp.minDepth = 0.0f;
      vp.maxDepth = 1.0f;
      fx->fn.CmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
      fx->fn.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fx->pipe);
      fx->fn.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fx->layout, 0, 1, &fx->set, 0, NULL);
      fx->fn.CmdSetViewport(cmd, 0, 1, &vp);
      fx->fn.CmdSetScissor(cmd, 0, 1, &sc);
    }
    fx->fn.CmdPushConstants(cmd, fx->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                            sizeof(push), &push);
    fx->fn.CmdDraw(cmd, 4, 1, 0, 0);
  }
  if (drawn)
  {
    fx->fn.CmdEndRenderPass(cmd);
  }
  return drawn;
}

// The view and the framebuffer go; the pipeline stays.
void iw4x32_wounds_drop(struct iw4x32_wounds* fx)
{
  if (fx->fb)
  {
    fx->fn.DestroyFramebuffer(fx->dev.device, fx->fb, NULL);
    fx->fb = VK_NULL_HANDLE;
  }
  if (fx->depthView)
  {
    fx->fn.DestroyImageView(fx->dev.device, fx->depthView, NULL);
    fx->depthView = VK_NULL_HANDLE;
  }
}
