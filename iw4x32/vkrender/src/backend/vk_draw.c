// IW4x-32: vk_draw.c - the device's draw state and the pipeline cache it resolves into (phase 5.1c).
// See vk_draw.h for what is logged and why.
//

#include "vk_draw.h"

#include "vk_res.h"
#include "vk_shader.h"
#include "vk_rtx.h"
#include "vk_d3d9.h" // vk_d3d9_res_of: the VkBuffer / VkImage behind a device object

#include "vk_sys.h" // IW4x-32 step 2: the lock on both lines (vk_port.h here, POSIX there)
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vulkan/vulkan.h>

// ---- D3D9 numbers (d3d9types.h) ----
#define RS_ZENABLE 7u
#define RS_FILLMODE 8u
#define RS_ZWRITEENABLE 14u
#define RS_ALPHATESTENABLE 15u
#define RS_SRCBLEND 19u
#define RS_DESTBLEND 20u
#define RS_CULLMODE 22u
#define RS_ZFUNC 23u
#define RS_ALPHAREF 24u
#define RS_ALPHAFUNC 25u
#define RS_ALPHABLENDENABLE 27u
#define RS_STENCILENABLE 52u
#define RS_STENCILFAIL 53u
#define RS_STENCILZFAIL 54u
#define RS_STENCILPASS 55u
#define RS_STENCILFUNC 56u
#define RS_STENCILREF 57u
#define RS_STENCILMASK 58u
#define RS_STENCILWRITEMASK 59u
#define RS_COLORWRITEENABLE 168u
#define RS_BLENDFACTOR 142u // a D3DCOLOR: 0xAARRGGBB, read only by the *CONSTANT* blend factors
#define RS_BLENDOP 171u
#define RS_SLOPESCALEDEPTHBIAS 175u
#define RS_TWOSIDEDSTENCILMODE 185u
#define RS_CCW_STENCILFAIL 186u
#define RS_CCW_STENCILZFAIL 187u
#define RS_CCW_STENCILPASS 188u
#define RS_CCW_STENCILFUNC 189u
#define RS_SCISSORTESTENABLE 174u
#define RS_SRGBWRITEENABLE 194u
#define RS_DEPTHBIAS 195u
#define RS_SEPARATEALPHABLENDENABLE 206u
#define RS_SRCBLENDALPHA 207u
#define RS_DESTBLENDALPHA 208u
#define RS_BLENDOPALPHA 209u
#define RS_COUNT 256u

#define DECL_END_STREAM 0xFFu
#define DECLTYPE_UNUSED 17u
#define MAX_ELEMENTS 64u
#define MAX_ATTRS 16u

// The draw state, as the engine last set it.
struct state
{
  u32 rs[RS_COUNT];
  u32 ss[VK_DRAW_MAX_SAMPLERS][14];
  const void* tex[VK_DRAW_MAX_SAMPLERS];
  u8 decl[MAX_ELEMENTS * 8u]; // D3DVERTEXELEMENT9: WORD stream, WORD offset, BYTE type, method, usage, index
  u32 declCount;
  const void* declObj;
  const void* vsObj;
  const void* psObj;
  float consts[2][VK_SPIRV_CONSTS][4];
  struct
  {
    const void* buffer;
    u32 offset, stride;
  } stream[VK_DRAW_MAX_STREAMS];
  const void* indices;
  int autoDepth;
  u32 colorFormat, depthFormat; // IW4x-32: vk_draw_targets
  u32 constsEpoch[2]; // every constant write of a stage bumps its count: the target layer looks at that
                      // uniform block again only when the number it last drew with is not this one
  u32 pipeEpoch;      // IW4x-32: moved by every change a pipeline can see (but the textures' and the shaders')
  u32 texEpoch, ssEpoch[VK_DRAW_MAX_SAMPLERS]; // moved by a texture or a sampler state that really changed
};

// What a VkPipeline bakes in. Fields a disabled stage does not read are left 0, so a change the
// pipeline cannot see is not a new combination.
struct key
{
  u64 vs, ps;
  u8 topology, cull, fill, zenable, zwrite, zfunc, stencil, twoSided;
  u8 sfail, szfail, spass, sfunc, cfail, czfail, cpass, cfunc;
  u8 blend, src, dst, op, srcA, dstA, opA, writeMask;
  u8 alphaFunc, alphaRef, depthBias, nAttr, nBind, pad[3];
  u32 stencilMask, stencilWriteMask;
  u32 colorFormat, depthFormat, shadowMask, rt;
  struct
  {
    u8 location, binding, type, pad;
    u32 offset;
  } attr[MAX_ATTRS];
  struct
  {
    u32 binding, stride;
  } bind[VK_DRAW_MAX_STREAMS];
};

struct entry
{
  struct key key;
  u64 hash;
  VkPipeline pipeline; // VK_NULL_HANDLE = refused
  struct entry* next;
};

#define BUCKETS 4096u

static struct state g_st;
static struct entry* g_bucket[BUCKETS];
static struct entry* g_last;
// IW4x-32: what the last draw's pipeline was found with. A draw that differs in nothing here has the same key.
static struct
{
  u64 vs, ps;
  u32 epoch, prim, upStride, shadowMask, rtx;
  struct entry* e;
} g_same;
static u32 g_states, g_built, g_failed, g_draws, g_drawsRefused, g_stateCalls, g_resolves;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// The device objects every pipeline shares, made once.
static int g_devTried;
static char g_devWhy[160];
static VkDevice g_dev;
static VkRenderPass g_pass;
static VkRenderPass g_passLoad; // IW4x-32: g_pass that keeps the depth - see vk_draw_render_pass_load
static VkDescriptorSetLayout g_setLayout;
static VkPipelineLayout g_layout;
static VkPipelineCache g_cache;
static VkFormat g_depthFormat;
static PFN_vkCreateGraphicsPipelines p_vkCreateGraphicsPipelines;
static struct vk_res* g_res;
static int device_locked(void); // the accessors below ask for it before its own turn in the file

// Sets default values for various rendering states, which is needed to initialize the rendering pipeline state.
static void defaults_locked(int autoDepth)
{
  u32 i;

  memset(g_st.rs, 0, sizeof(g_st.rs));
  g_st.rs[RS_ZENABLE] = autoDepth ? 1u : 0u;
  g_st.rs[RS_FILLMODE] = 3;  // solid
  g_st.rs[RS_ZWRITEENABLE] = 1;
  g_st.rs[RS_SRCBLEND] = 2;  // one
  g_st.rs[RS_DESTBLEND] = 1; // zero
  g_st.rs[RS_CULLMODE] = 3;  // ccw
  g_st.rs[RS_ZFUNC] = 4;     // lessequal
  g_st.rs[RS_ALPHAFUNC] = 8; // always
  g_st.rs[RS_STENCILFAIL] = g_st.rs[RS_STENCILZFAIL] = g_st.rs[RS_STENCILPASS] = 1; // keep
  g_st.rs[RS_STENCILFUNC] = 8;
  g_st.rs[RS_STENCILMASK] = g_st.rs[RS_STENCILWRITEMASK] = 0xFFFFFFFFu;
  g_st.rs[RS_CCW_STENCILFAIL] = g_st.rs[RS_CCW_STENCILZFAIL] = g_st.rs[RS_CCW_STENCILPASS] = 1;
  g_st.rs[RS_CCW_STENCILFUNC] = 8;
  g_st.rs[RS_COLORWRITEENABLE] = 0xF;
  g_st.rs[RS_BLENDOP] = 1; // add
  g_st.rs[RS_SRCBLENDALPHA] = 2;
  g_st.rs[RS_DESTBLENDALPHA] = 1;
  g_st.rs[RS_BLENDOPALPHA] = 1;
  for (i = 0; i < VK_DRAW_MAX_SAMPLERS; i++)
  {
    memset(g_st.ss[i], 0, sizeof(g_st.ss[i]));
    g_st.ss[i][1] = g_st.ss[i][2] = g_st.ss[i][3] = 1; // address u/v/w wrap
    g_st.ss[i][5] = g_st.ss[i][6] = 1;                 // mag / min point
    g_st.tex[i] = NULL;
  }
  g_st.autoDepth = autoDepth;
  g_st.colorFormat = g_st.depthFormat = 0;
  g_st.pipeEpoch++;
  g_st.texEpoch++;
  for (i = 0; i < VK_DRAW_MAX_SAMPLERS; i++)
  {
    g_st.ssEpoch[i]++;
  }
}

// Resets every D3D9 state to its default for a new device, with or without an automatic depth buffer.
void vk_draw_device_created(int autoDepthStencil)
{
  pthread_mutex_lock(&g_lock);
  defaults_locked(autoDepthStencil);
  pthread_mutex_unlock(&g_lock);
}

// Updates a render state value in a global structure, preventing race conditions.
void vk_draw_render_state(u32 state, u32 value)
{
  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  if (state < RS_COUNT && g_st.rs[state] != value)
  {
    g_st.rs[state] = value;
    // these three reach the draw beside the pipeline
    g_st.pipeEpoch += state != RS_STENCILREF && state != RS_BLENDFACTOR && state != RS_SCISSORTESTENABLE;
  }
  pthread_mutex_unlock(&g_lock);
}

// Maps a D3D9 sampler number to a slot: 0-15 for pixel samplers, 16-19 for vertex samplers, -1 for the rest.
static int sampler_index(u32 sampler)
{
  if (sampler < 16u)
  {
    return (int)sampler;
  }
  if (sampler >= 257u && sampler <= 260u) // D3DVERTEXTEXTURESAMPLER0..3
  {
    return 16 + (int)(sampler - 257u);
  }
  return -1; // D3DDMAPSAMPLER and anything else: no slot in this layer
}

// Updates a stored sampler state value if the sampler index is non-negative and the type is less than 14.
void vk_draw_sampler_state(u32 sampler, u32 type, u32 value)
{
  int s = sampler_index(sampler);

  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  if (s >= 0 && type < 14u && g_st.ss[s][type] != value)
  {
    g_st.ss[s][type] = value;
    g_st.ssEpoch[s]++;
    g_st.texEpoch++;
  }
  pthread_mutex_unlock(&g_lock);
}

// Updates the stored texture for a given rendering stage if a valid sampler index is provided.
void vk_draw_texture(u32 stage, const void* texture)
{
  int s = sampler_index(stage);

  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  if (s >= 0 && g_st.tex[s] != texture)
  {
    g_st.tex[s] = texture;
    g_st.texEpoch++;
  }
  pthread_mutex_unlock(&g_lock);
}

// Copies vertex declarations and element data into global state structures, protected by a mutex.
void vk_draw_vertex_declaration(const void* decl, const void* elements, u32 count)
{
  pthread_mutex_lock(&g_lock);
  const u32 had = g_st.declCount;
  int moved = 0;

  g_stateCalls++;
  g_st.declObj = decl;
  g_st.declCount = 0;
  if (elements)
  {
    const u8* e = (const u8*)elements;
    u32 i;

    for (i = 0; i < count && i < MAX_ELEMENTS; i++)
    {
      u16 stream;

      memcpy(&stream, e + i * 8u, 2);
      if (stream == DECL_END_STREAM)
      {
        break;
      }
      if (memcmp(g_st.decl + i * 8u, e + i * 8u, 8) != 0)
      {
        memcpy(g_st.decl + i * 8u, e + i * 8u, 8);
        moved = 1;
      }
      g_st.declCount++;
    }
  }
  g_st.pipeEpoch += moved || had != g_st.declCount;
  pthread_mutex_unlock(&g_lock);
}

// Sets the current vertex shader object for rendering.
void vk_draw_vertex_shader(const void* shaderObject)
{
  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  g_st.vsObj = shaderObject;
  pthread_mutex_unlock(&g_lock);
}

// Sets the pixel shader object for rendering, requiring a lock to safely update global state.
void vk_draw_pixel_shader(const void* shaderObject)
{
  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  g_st.psObj = shaderObject;
  pthread_mutex_unlock(&g_lock);
}

// Copies constant values to the global state if the stage is low enough and space permits.
void vk_draw_constants(u32 stage, u32 start, const float* values, u32 vec4Count)
{
  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  if (values && stage <= 1u && start < VK_SPIRV_CONSTS)
  {
    u32 n = vec4Count;

    if (n > VK_SPIRV_CONSTS - start)
    {
      n = VK_SPIRV_CONSTS - start;
    }
    memcpy(g_st.consts[stage][start], values, (size_t)n * 16u);
    g_st.constsEpoch[stage]++;
  }
  pthread_mutex_unlock(&g_lock);
}

// Updates the buffer, offset, and stride for a specified draw stream.
void vk_draw_stream(u32 stream, const void* buffer, u32 offset, u32 stride)
{
  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  if (stream < VK_DRAW_MAX_STREAMS)
  {
    g_st.stream[stream].buffer = buffer;
    g_st.stream[stream].offset = offset;
    g_st.pipeEpoch += g_st.stream[stream].stride != stride;
    g_st.stream[stream].stride = stride;
  }
  pthread_mutex_unlock(&g_lock);
}

// Updates the internal state with a pointer to the index buffer.
void vk_draw_indices(const void* buffer)
{
  pthread_mutex_lock(&g_lock);
  g_stateCalls++;
  g_st.indices = buffer;
  pthread_mutex_unlock(&g_lock);
}

// ---- the shared device objects, for the layer that records the draws (5.1d) ----
int vk_draw_device_ready(void)
{
  pthread_mutex_lock(&g_lock);
  (void)device_locked();
  pthread_mutex_unlock(&g_lock);
  return g_pass != VK_NULL_HANDLE;
}

// Returns why the last draw was refused.
const char* vk_draw_why(void)
{
  return g_devWhy;
}

// Returns the globally stored Vulkan device handle.
VkDevice vk_draw_device_handle(void)
{
  return g_dev;
}

// Returns the globally stored render pass object.
VkRenderPass vk_draw_render_pass(void)
{
  return g_pass;
}

// Returns the stored load render pass, or the default render pass if the load pass is not set.
VkRenderPass vk_draw_render_pass_load(void)
{
  return g_passLoad ? g_passLoad : g_pass;
}

// Returns the globally stored depth format value.
VkFormat vk_draw_depth_format(void)
{
  return g_depthFormat;
}

// Returns the globally stored pipeline layout structure.
VkPipelineLayout vk_draw_pipeline_layout(void)
{
  return g_layout;
}

// The descriptor set layout every pipeline in the cache was built with: the layer that draws writes
// sets against THIS layout, so the bindings 5.1c named are spelled once.
VkDescriptorSetLayout vk_draw_set_layout(void)
{
  return g_setLayout;
}

// ---- the shared device objects ----
static VkFormat decl_format(u32 type)
{
  static const VkFormat f[17] = {
    VK_FORMAT_R32_SFLOAT,          VK_FORMAT_R32G32_SFLOAT,          VK_FORMAT_R32G32B32_SFLOAT,
    VK_FORMAT_R32G32B32A32_SFLOAT, VK_FORMAT_B8G8R8A8_UNORM,         VK_FORMAT_R8G8B8A8_USCALED,
    VK_FORMAT_R16G16_SSCALED,      VK_FORMAT_R16G16B16A16_SSCALED,   VK_FORMAT_R8G8B8A8_UNORM,
    VK_FORMAT_R16G16_SNORM,        VK_FORMAT_R16G16B16A16_SNORM,     VK_FORMAT_R16G16_UNORM,
    VK_FORMAT_R16G16B16A16_UNORM,  VK_FORMAT_A2B10G10R10_USCALED_PACK32, VK_FORMAT_A2B10G10R10_SNORM_PACK32,
    VK_FORMAT_R16G16_SFLOAT,       VK_FORMAT_R16G16B16A16_SFLOAT,
  };

  return type < 17u ? f[type] : VK_FORMAT_UNDEFINED;
}

// Initializes necessary Vulkan handles like render passes, descriptor set layouts, and pipeline layouts for
// rendering operations.
static int device_locked(void)
{
  PFN_vkGetDeviceProcAddr gdpa;
  PFN_vkCreateRenderPass createPass;
  PFN_vkCreateDescriptorSetLayout createSetLayout;
  PFN_vkCreatePipelineLayout createLayout;
  PFN_vkCreatePipelineCache createCache;
  VkResult r;

  if (g_devTried)
  {
    return g_pass != VK_NULL_HANDLE;
  }
  g_devTried = 1;
  g_res = vk_res_get();
  if (!g_res)
  {
    snprintf(g_devWhy, sizeof(g_devWhy), "the resource layer has no device: %s", vk_res_why());
    return 0;
  }
  g_dev = vk_res_device_handle(g_res);
  gdpa = vk_res_device_proc_addr(g_res);
  if (!g_dev || !gdpa)
  {
    snprintf(g_devWhy, sizeof(g_devWhy), "the resource layer named no device handle");
    return 0;
  }
  createPass = (PFN_vkCreateRenderPass)gdpa(g_dev, "vkCreateRenderPass");
  createSetLayout = (PFN_vkCreateDescriptorSetLayout)gdpa(g_dev, "vkCreateDescriptorSetLayout");
  createLayout = (PFN_vkCreatePipelineLayout)gdpa(g_dev, "vkCreatePipelineLayout");
  createCache = (PFN_vkCreatePipelineCache)gdpa(g_dev, "vkCreatePipelineCache");
  p_vkCreateGraphicsPipelines = (PFN_vkCreateGraphicsPipelines)gdpa(g_dev, "vkCreateGraphicsPipelines");
  if (!createPass || !createSetLayout || !createLayout || !createCache || !p_vkCreateGraphicsPipelines)
  {
    snprintf(g_devWhy, sizeof(g_devWhy), "the device answered no pipeline entry points");
    return 0;
  }

  // the packed depth/stencil format this device renders to (AMD has no D24S8)
  {
    static const VkFormat cand[3] = { VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT,
                                      VK_FORMAT_D16_UNORM_S8_UINT };
    u32 i;

    g_depthFormat = VK_FORMAT_UNDEFINED;
    for (i = 0; i < 3u && g_depthFormat == VK_FORMAT_UNDEFINED; i++)
    {
      VkFormatProperties fp;

      if (vk_res_format_properties(g_res, cand[i], &fp) &&
          (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
      {
        g_depthFormat = cand[i];
      }
    }
    if (g_depthFormat == VK_FORMAT_UNDEFINED)
    {
      snprintf(g_devWhy, sizeof(g_devWhy), "the device renders to no packed depth/stencil format");
      return 0;
    }
  }

  {
    VkAttachmentDescription att[2];
    VkAttachmentReference colorRef = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
    VkAttachmentReference depthRef = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
    VkSubpassDescription sub;
    VkRenderPassCreateInfo ci;

    memset(att, 0, sizeof(att));
    att[0].format = VK_FORMAT_B8G8R8A8_UNORM;
    att[0].samples = VK_SAMPLE_COUNT_1_BIT;
    att[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[0].initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att[0].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att[1] = att[0];
    att[1].format = g_depthFormat;
    // The depth image is made once with UNDEFINED layout, so its contents are garbage until told
    // otherwise. LOAD here would hand the default less-equal depth test that garbage, and the
    // fallback clear value a begin_pass names is only read when the load IS a clear - so a frame
    // whose Clear does not set D3DCLEAR_ZBUFFER would test every fragment against undefined depth
    // and draw nothing. CLEAR to 1.0 at every pass start: the front end's quads sit at depth <= 1
    // and pass, and an engine Clear that names a Z value still runs later and wins over this.
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    memset(&sub, 0, sizeof(sub));
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;
    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    ci.attachmentCount = 2;
    ci.pAttachments = att;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    r = createPass(g_dev, &ci, NULL, &g_pass);
    if (r != VK_SUCCESS)
    {
      g_pass = VK_NULL_HANDLE;
      snprintf(g_devWhy, sizeof(g_devWhy), "vkCreateRenderPass answered %d", (int)r);
      return 0;
    }
    // IW4x-32: the same pass, but the depth and stencil are kept. A pass that has to be broken in the
    // middle of a scene goes on in this one: going on in g_pass wiped the depth of everything drawn
    // so far, so what came after was drawn over walls. The two are compatible (load operations are
    // not part of that), so the framebuffer and every pipeline serve both.
    att[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    if (createPass(g_dev, &ci, NULL, &g_passLoad) != VK_SUCCESS)
    {
      g_passLoad = VK_NULL_HANDLE;
    }
  }

  {
    VkDescriptorSetLayoutBinding b[VK_SPIRV_BINDINGS];
    VkDescriptorSetLayoutCreateInfo ci;
    VkPipelineLayoutCreateInfo li;
    VkDescriptorSetLayout layouts[2];
    VkPipelineCacheCreateInfo pc;
    u32 i;

    memset(b, 0, sizeof(b));
    for (i = 0; i < VK_SPIRV_BINDINGS; i++)
    {
      b[i].binding = i;
      b[i].descriptorCount = 1;
      if (i == VK_SPIRV_BIND_VS_CONST || i == VK_SPIRV_BIND_PS_CONST)
      {
        // IW4x-32: dynamic, so one set of textures serves every draw that uses it and a draw only
        // names where its constants are
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        b[i].stageFlags = i == VK_SPIRV_BIND_VS_CONST ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
      }
      else
      {
        b[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        b[i].stageFlags = i >= VK_SPIRV_BIND_VS_SAMPLER ? VK_SHADER_STAGE_VERTEX_BIT : VK_SHADER_STAGE_FRAGMENT_BIT;
      }
    }
    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ci.bindingCount = VK_SPIRV_BINDINGS;
    ci.pBindings = b;
    r = createSetLayout(g_dev, &ci, NULL, &g_setLayout);
    if (r != VK_SUCCESS)
    {
      snprintf(g_devWhy, sizeof(g_devWhy), "vkCreateDescriptorSetLayout answered %d", (int)r);
      g_pass = VK_NULL_HANDLE;
      return 0;
    }
    memset(&li, 0, sizeof(li));
    li.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layouts[0] = g_setLayout;
    layouts[1] = vk_rtx_set_layout(); // IW4x-32: the ray-traced scene, on a device that has rays
    li.setLayoutCount = layouts[1] ? 2u : 1u;
    li.pSetLayouts = layouts;
    r = createLayout(g_dev, &li, NULL, &g_layout);
    if (r != VK_SUCCESS)
    {
      snprintf(g_devWhy, sizeof(g_devWhy), "vkCreatePipelineLayout answered %d", (int)r);
      g_pass = VK_NULL_HANDLE;
      return 0;
    }
    memset(&pc, 0, sizeof(pc));
    pc.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (createCache(g_dev, &pc, NULL, &g_cache) != VK_SUCCESS)
    {
      g_cache = VK_NULL_HANDLE; // a pipeline cache only saves compile time
    }
  }
  printf("vkdev pipelines device ready: render pass B8G8R8A8_UNORM + depth format %d, %u bindings\n",
         (int)g_depthFormat, VK_SPIRV_BINDINGS);
  fflush(stdout);
  return 1;
}

// IW4x-32: the render pass for a pair of target formats, made once each. Both load operations of a pair
// are compatible with each other, so a pipeline built for one draws in the other.
static VkFormat main_or(VkFormat f, VkFormat mainFormat)
{
  return f == (VkFormat)0 ? mainFormat : f;
}

// Creates or retrieves a cached Vulkan render pass based on specified color and depth formats and depth keeping
// state.
VkRenderPass vk_draw_pass(VkFormat color, VkFormat depth, int keepDepth)
{
  static struct
  {
    VkFormat color, depth;
    int keep;
    VkRenderPass pass;
  } made[32];
  static u32 count;
  static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
  PFN_vkCreateRenderPass createPass;
  VkAttachmentDescription att[2];
  VkAttachmentReference colorRef, depthRef;
  VkSubpassDescription sub;
  VkRenderPassCreateInfo ci;
  VkRenderPass pass = VK_NULL_HANDLE;
  u32 i, n = 0;

  if (color == (VkFormat)0 && depth == (VkFormat)0)
  {
    return keepDepth && g_passLoad ? g_passLoad : g_pass;
  }
  color = main_or(color, VK_FORMAT_B8G8R8A8_UNORM);
  depth = main_or(depth, g_depthFormat);
  pthread_mutex_lock(&lock);
  for (i = 0; i < count; i++)
  {
    if (made[i].color == color && made[i].depth == depth && made[i].keep == keepDepth)
    {
      pass = made[i].pass;
      pthread_mutex_unlock(&lock);
      return pass;
    }
  }
  memset(att, 0, sizeof(att));
  memset(&sub, 0, sizeof(sub));
  colorRef.attachment = depthRef.attachment = VK_ATTACHMENT_UNUSED;
  colorRef.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  depthRef.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
  if (color != VK_DRAW_FORMAT_NONE)
  {
    att[n].format = color;
    att[n].samples = VK_SAMPLE_COUNT_1_BIT;
    att[n].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[n].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att[n].initialLayout = att[n].finalLayout = colorRef.layout;
    colorRef.attachment = n++;
  }
  if (depth != VK_DRAW_FORMAT_NONE)
  {
    att[n].format = depth;
    att[n].samples = VK_SAMPLE_COUNT_1_BIT;
    att[n].loadOp = keepDepth ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    att[n].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[n].stencilLoadOp = att[n].loadOp;
    att[n].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
    att[n].initialLayout = att[n].finalLayout = depthRef.layout;
    depthRef.attachment = n++;
  }
  sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  sub.colorAttachmentCount = 1; // always one, so every pipeline has the one blend state
  sub.pColorAttachments = &colorRef;
  sub.pDepthStencilAttachment = &depthRef;
  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
  ci.attachmentCount = n;
  ci.pAttachments = att;
  ci.subpassCount = 1;
  ci.pSubpasses = &sub;
  createPass = g_res ? (PFN_vkCreateRenderPass)vk_res_device_proc_addr(g_res)(g_dev, "vkCreateRenderPass") : NULL;
  if (!createPass || createPass(g_dev, &ci, NULL, &pass) != VK_SUCCESS)
  {
    pass = VK_NULL_HANDLE;
    printf("vkdev render pass refused: color %d depth %d\n", (int)color, (int)depth);
  }
  else if (count < sizeof(made) / sizeof(made[0]))
  {
    made[count].color = color;
    made[count].depth = depth;
    made[count].keep = keepDepth;
    made[count++].pass = pass;
    printf("vkdev render pass for color %d depth %d%s\n", (int)color, (int)depth, keepDepth ? " (keeps depth)" : "");
  }
  pthread_mutex_unlock(&lock);
  return pass;
}

// Updates global state variables for color and depth formats, requiring locking to ensure thread safety.
void vk_draw_targets(VkFormat color, VkFormat depth)
{
  pthread_mutex_lock(&g_lock);
  const u32 c = color == VK_FORMAT_B8G8R8A8_UNORM ? 0u : (u32)color, d = depth == g_depthFormat ? 0u : (u32)depth;

  g_st.pipeEpoch += c != g_st.colorFormat || d != g_st.depthFormat;
  g_st.colorFormat = c;
  g_st.depthFormat = d;
  pthread_mutex_unlock(&g_lock);
}

// Reads the two states that change what a clear does: sRGB write and the scissor test.
void vk_draw_clear_state(int* srgbWrite, int* scissorTest)
{
  pthread_mutex_lock(&g_lock);
  *srgbWrite = g_st.rs[RS_SRGBWRITEENABLE] != 0;
  *scissorTest = g_st.rs[RS_SCISSORTESTENABLE] != 0;
  pthread_mutex_unlock(&g_lock);
}

// ---- the key ----
static u8 cmp_d3d(u32 v) // D3DCMPFUNC 1..8, anything else = always
{
  return (u8)((v >= 1u && v <= 8u) ? v : 8u);
}

// Keeps a D3D9 stencil operation in its valid range of 1 to 8 and uses 1 (keep) for anything else.
static u8 stencil_op(u32 v)
{
  return (u8)((v >= 1u && v <= 8u) ? v : 1u);
}

// Collects everything a pipeline depends on (shaders, formats, blend, depth, stencil, vertex layout) into one key.
// The samplers of this pixel shader that have a depth texture bound: they read it with a compare.
static u32 shadow_mask(const struct vk_shader_prog* ps)
{
  u32 i, m, mask = 0;

  for (i = 0, m = ps->info.samplerMask & 0xFFFFu; m; i++, m >>= 1)
  {
    if ((m & 1u) && ps->info.samplerDim[i] == 2u && g_st.tex[i])
    {
      const struct vk_res_slot* s = vk_d3d9_res_of(g_st.tex[i]);

      if (s && s->made && s->isImage && vk_res_depth_format(s->vkformat))
      {
        mask |= 1u << i;
      }
    }
  }
  return mask;
}

static void build_key(struct key* k, const struct vk_shader_prog* vs, const struct vk_shader_prog* ps,
                      u32 primType, u32 upStride, u32 shadowMask, u32* unfedOut)
{
  const u32* rs = g_st.rs;
  u32 i, used = 0, unfed;

  memset(k, 0, sizeof(*k));
  k->vs = vs->hash;
  k->ps = ps->hash;
  k->colorFormat = g_st.colorFormat;
  if (rs[RS_SRGBWRITEENABLE])
  {
    const VkFormat twin = vk_res_srgb_twin(main_or((VkFormat)g_st.colorFormat, VK_FORMAT_B8G8R8A8_UNORM));

    k->colorFormat = twin ? (u32)twin : k->colorFormat;
  }
  k->depthFormat = g_st.depthFormat;
  k->shadowMask = shadowMask;
  if (vs->roles.viewProj >= 0 && g_st.depthFormat != (u32)VK_DRAW_FORMAT_NONE)
  {
    k->rt = vk_rtx_live(); // only what this program has light for, so an effect it lacks is no new state
    k->rt &= ((ps->roles.rt.sun & k->shadowMask) && ps->roles.sunDir >= 0 ? VK_RTX_SUN : 0u) |
             (ps->roles.rt.ambient ? VK_RTX_AO : 0u) | (ps->roles.rt.reflect ? VK_RTX_REFLECT : 0u);
  }
  k->topology = (u8)primType;
  k->cull = (u8)((rs[RS_CULLMODE] >= 1u && rs[RS_CULLMODE] <= 3u) ? rs[RS_CULLMODE] : 3u);
  k->fill = (u8)(rs[RS_FILLMODE] == 0 ? 3u : rs[RS_FILLMODE]);
  k->zenable = rs[RS_ZENABLE] ? 1 : 0;
  if (k->zenable)
  {
    k->zwrite = rs[RS_ZWRITEENABLE] ? 1 : 0;
    k->zfunc = cmp_d3d(rs[RS_ZFUNC]);
  }
  k->stencil = rs[RS_STENCILENABLE] ? 1 : 0;
  if (k->stencil)
  {
    k->sfail = stencil_op(rs[RS_STENCILFAIL]);
    k->szfail = stencil_op(rs[RS_STENCILZFAIL]);
    k->spass = stencil_op(rs[RS_STENCILPASS]);
    k->sfunc = cmp_d3d(rs[RS_STENCILFUNC]);
    k->stencilMask = rs[RS_STENCILMASK] & 0xFFu;
    k->stencilWriteMask = rs[RS_STENCILWRITEMASK] & 0xFFu;
    k->twoSided = rs[RS_TWOSIDEDSTENCILMODE] ? 1 : 0;
    if (k->twoSided)
    {
      k->cfail = stencil_op(rs[RS_CCW_STENCILFAIL]);
      k->czfail = stencil_op(rs[RS_CCW_STENCILZFAIL]);
      k->cpass = stencil_op(rs[RS_CCW_STENCILPASS]);
      k->cfunc = cmp_d3d(rs[RS_CCW_STENCILFUNC]);
    }
  }
  k->writeMask = (u8)(rs[RS_COLORWRITEENABLE] & 0xFu);
  k->blend = rs[RS_ALPHABLENDENABLE] ? 1 : 0;
  if (k->blend)
  {
    k->src = (u8)rs[RS_SRCBLEND];
    k->dst = (u8)rs[RS_DESTBLEND];
    k->op = (u8)rs[RS_BLENDOP];
    if (rs[RS_SEPARATEALPHABLENDENABLE])
    {
      k->srcA = (u8)rs[RS_SRCBLENDALPHA];
      k->dstA = (u8)rs[RS_DESTBLENDALPHA];
      k->opA = (u8)rs[RS_BLENDOPALPHA];
    }
    else
    {
      k->srcA = k->src;
      k->dstA = k->dst;
      k->opA = k->op;
    }
  }
  k->alphaFunc = 8;
  if (rs[RS_ALPHATESTENABLE] && (ps->info.colorOut & 1u))
  {
    k->alphaFunc = cmp_d3d(rs[RS_ALPHAFUNC]);
    if (k->alphaFunc != 8u)
    {
      k->alphaRef = (u8)(rs[RS_ALPHAREF] & 0xFFu);
    }
  }
  // IW4x-32: only what ends up on the screen may write the light's history: depth decided before the
  // shader runs, nothing discarded, nothing blended.
  if ((k->rt & (VK_RTX_SUN | VK_RTX_AO)) && (vk_rtx_live() & VK_RTX_HISTORY) && k->zenable &&
      (k->zwrite || k->zfunc == 3u) && !k->blend && k->alphaFunc == 8u && !ps->info.kills &&
      !ps->info.writesDepth)
  {
    k->rt |= VK_RTX_HISTORY;
  }
  // Sand and dirt are painted over the ground in blended layers. The ground below has the light of this very
  // place already, averaged; traced on their own they showed the raw rays of one frame.
  else if ((k->rt & (VK_RTX_SUN | VK_RTX_AO)) && (vk_rtx_live() & VK_RTX_HISTORY) && k->zenable && k->blend &&
           !ps->info.writesDepth)
  {
    k->rt |= VK_RTX_READS;
  }
  k->depthBias = (rs[RS_DEPTHBIAS] || rs[RS_SLOPESCALEDEPTHBIAS]) ? 1 : 0;

  // the vertex layout: every element the vertex shader reads, at the location both agree on
  for (i = 0; i < g_st.declCount && k->nAttr < MAX_ATTRS; i++)
  {
    const u8* e = g_st.decl + i * 8u;
    u16 stream, offset;
    u32 v;
    int loc;

    memcpy(&stream, e, 2);
    memcpy(&offset, e + 2, 2);
    if (e[4] == DECLTYPE_UNUSED || stream >= VK_DRAW_MAX_STREAMS)
    {
      continue;
    }
    loc = vk_spirv_location(e[6], e[7]);
    if (loc < 0)
    {
      continue;
    }
    for (v = 0; v < 16u; v++)
    {
      if ((vs->info.inputMask & (1u << v)) &&
          vk_spirv_location(vs->info.inSem[v] >> 8, vs->info.inSem[v] & 0xFFu) == loc)
      {
        break;
      }
    }
    if (v == 16u || (used & (1u << (u32)loc)))
    {
      continue; // the shader does not read it (or an earlier element already feeds that location)
    }
    used |= 1u << (u32)loc;
    k->attr[k->nAttr].location = (u8)loc;
    k->attr[k->nAttr].binding = (u8)stream;
    k->attr[k->nAttr].type = e[4];
    k->attr[k->nAttr].offset = offset;
    k->nAttr++;
    {
      u32 b;

      for (b = 0; b < k->nBind && k->bind[b].binding != stream; b++)
      {
      }
      if (b == k->nBind)
      {
        k->bind[b].binding = stream;
        k->bind[b].stride = (upStride && stream == 0) ? upStride : g_st.stream[stream].stride;
        k->nBind++;
      }
    }
  }
  unfed = 0;
  for (i = 0; i < 16u; i++)
  {
    if ((vs->info.inputMask & (1u << i)))
    {
      int loc = vk_spirv_location(vs->info.inSem[i] >> 8, vs->info.inSem[i] & 0xFFu);

      if (loc >= 0 && !(used & (1u << (u32)loc)))
      {
        unfed++;
      }
    }
  }
  *unfedOut = unfed;
}

// Hashes a pipeline key eight bytes at a time, as this runs for every draw.
static u64 key_hash(const struct key* k)
{
  const u8* b = (const u8*)k;
  u64 h = 0xCBF29CE484222325ull, v;
  size_t i;

  // IW4x-32: eight bytes a step, not one: this runs for every draw.
  _Static_assert(sizeof(*k) % 8u == 0u, "the state key is whole 8-byte words");
  for (i = 0; i < sizeof(*k); i += 8u)
  {
    memcpy(&v, b + i, 8u);
    h = (h ^ v) * 0x9E3779B97F4A7C15ull;
    h ^= h >> 32;
  }
  return h;
}

// ---- D3D9 -> Vulkan state ----
static VkBlendFactor blend_factor(u32 b, int alpha)
{
  switch (b)
  {
  case 1: return VK_BLEND_FACTOR_ZERO;
  case 2: return VK_BLEND_FACTOR_ONE;
  case 3: return alpha ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_SRC_COLOR;
  case 4: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
  case 5: return VK_BLEND_FACTOR_SRC_ALPHA;
  case 6: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  case 7: return VK_BLEND_FACTOR_DST_ALPHA;
  case 8: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
  case 9: return alpha ? VK_BLEND_FACTOR_DST_ALPHA : VK_BLEND_FACTOR_DST_COLOR;
  case 10: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
  case 11: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
  case 14: return alpha ? VK_BLEND_FACTOR_CONSTANT_ALPHA : VK_BLEND_FACTOR_CONSTANT_COLOR;
  case 15: return alpha ? VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA : VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
  default: return VK_BLEND_FACTOR_ONE;
  }
}

// Turns a D3D9 blend operation into the Vulkan one, and uses add for unknown values.
static VkBlendOp blend_op(u32 op)
{
  return (op >= 1u && op <= 5u) ? (VkBlendOp)(op - 1u) : VK_BLEND_OP_ADD;
}

// Constructs a VkStencilOpState structure by decrementing input values to set stencil operation and comparison
// states.
static VkStencilOpState stencil_state(u8 fail, u8 zfail, u8 pass, u8 func, u32 mask, u32 writeMask)
{
  VkStencilOpState s;

  memset(&s, 0, sizeof(s));
  s.failOp = (VkStencilOp)(fail - 1u);
  s.depthFailOp = (VkStencilOp)(zfail - 1u);
  s.passOp = (VkStencilOp)(pass - 1u);
  s.compareOp = (VkCompareOp)(func - 1u);
  s.compareMask = mask;
  s.writeMask = writeMask;
  return s;
}

// Maps an integer code to the corresponding Vulkan primitive topology enum value.
static VkPrimitiveTopology topology(u32 t)
{
  switch (t)
  {
  case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
  case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
  case 3: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
  case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  case 6: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
  default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  }
}

// Builds and creates a Vulkan graphics pipeline using various state structures based on provided key data.
static VkPipeline build_locked(const struct key* k, VkShaderModule vsm, VkShaderModule psm, char* why,
                               size_t whySize)
{
  VkPipelineShaderStageCreateInfo stages[2];
  VkSpecializationMapEntry specMap[2];
  VkSpecializationInfo spec;
  struct
  {
    int32_t func;
    float ref;
  } specData;
  VkVertexInputBindingDescription binds[VK_DRAW_MAX_STREAMS];
  VkVertexInputAttributeDescription attrs[MAX_ATTRS];
  VkPipelineVertexInputStateCreateInfo vi;
  VkPipelineInputAssemblyStateCreateInfo ia;
  VkPipelineViewportStateCreateInfo vp;
  VkPipelineRasterizationStateCreateInfo rs;
  VkPipelineMultisampleStateCreateInfo ms;
  VkPipelineDepthStencilStateCreateInfo ds;
  VkPipelineColorBlendAttachmentState cba;
  VkPipelineColorBlendStateCreateInfo cb;
  VkDynamicState dyn[5] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                            VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_STENCIL_REFERENCE };
  VkPipelineDynamicStateCreateInfo dy;
  VkGraphicsPipelineCreateInfo ci;
  VkPipeline p = VK_NULL_HANDLE;
  VkResult r;
  u32 i;

  for (i = 0; i < k->nAttr; i++)
  {
    VkFormat f = decl_format(k->attr[i].type);
    VkFormatProperties fp;

    if (f == VK_FORMAT_UNDEFINED)
    {
      snprintf(why, whySize, "vertex element type %u has no Vulkan format", k->attr[i].type);
      return VK_NULL_HANDLE;
    }
    if (!vk_res_format_properties(g_res, f, &fp) || !(fp.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT))
    {
      snprintf(why, whySize, "vertex element type %u: format %d is not a vertex format on this device",
               k->attr[i].type, (int)f);
      return VK_NULL_HANDLE;
    }
    attrs[i].location = k->attr[i].location;
    attrs[i].binding = k->attr[i].binding;
    attrs[i].format = f;
    attrs[i].offset = k->attr[i].offset;
  }
  for (i = 0; i < k->nBind; i++)
  {
    binds[i].binding = k->bind[i].binding;
    binds[i].stride = k->bind[i].stride;
    binds[i].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
  }

  specData.func = k->alphaFunc;
  specData.ref = (float)k->alphaRef / 255.0f;
  specMap[0].constantID = VK_SPIRV_SPEC_ALPHA_FUNC;
  specMap[0].offset = 0;
  specMap[0].size = 4;
  specMap[1].constantID = VK_SPIRV_SPEC_ALPHA_REF;
  specMap[1].offset = 4;
  specMap[1].size = 4;
  spec.mapEntryCount = 2;
  spec.pMapEntries = specMap;
  spec.dataSize = sizeof(specData);
  spec.pData = &specData;

  memset(stages, 0, sizeof(stages));
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = vsm;
  stages[0].pName = "main";
  stages[1] = stages[0];
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = psm;
  stages[1].pSpecializationInfo = &spec;

  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vi.vertexBindingDescriptionCount = k->nBind;
  vi.pVertexBindingDescriptions = binds;
  vi.vertexAttributeDescriptionCount = k->nAttr;
  vi.pVertexAttributeDescriptions = attrs;

  memset(&ia, 0, sizeof(ia));
  ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  ia.topology = topology(k->topology);

  memset(&vp, 0, sizeof(vp));
  vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  vp.viewportCount = 1;
  vp.scissorCount = 1;

  memset(&rs, 0, sizeof(rs));
  rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  rs.polygonMode = VK_POLYGON_MODE_FILL; // D3DFILL_WIREFRAME / POINT need fillModeNonSolid: drawn solid
  // D3D9's front face is clockwise; D3DCULL_CCW (its default) culls the counter-clockwise ones
  rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
  rs.cullMode = k->cull == 1u ? VK_CULL_MODE_NONE : (k->cull == 2u ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT);
  rs.depthBiasEnable = k->depthBias ? VK_TRUE : VK_FALSE;
  rs.lineWidth = 1.0f;

  memset(&ms, 0, sizeof(ms));
  ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

  memset(&ds, 0, sizeof(ds));
  ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  ds.depthTestEnable = k->zenable ? VK_TRUE : VK_FALSE;
  ds.depthWriteEnable = k->zwrite ? VK_TRUE : VK_FALSE;
  ds.depthCompareOp = k->zenable ? (VkCompareOp)(k->zfunc - 1u) : VK_COMPARE_OP_ALWAYS;
  ds.stencilTestEnable = k->stencil ? VK_TRUE : VK_FALSE;
  if (k->stencil)
  {
    ds.front = stencil_state(k->sfail, k->szfail, k->spass, k->sfunc, k->stencilMask, k->stencilWriteMask);
    ds.back = k->twoSided ? stencil_state(k->cfail, k->czfail, k->cpass, k->cfunc, k->stencilMask, k->stencilWriteMask)
                          : ds.front;
  }

  memset(&cba, 0, sizeof(cba));
  cba.colorWriteMask = k->writeMask;
  cba.blendEnable = k->blend ? VK_TRUE : VK_FALSE;
  if (k->blend)
  {
    u32 src = k->src, dst = k->dst, srcA = k->srcA, dstA = k->dstA;

    if (src == 12u) // D3DBLEND_BOTHSRCALPHA: src = srcalpha, dst = invsrcalpha (dst ignored)
    {
      src = 5;
      dst = 6;
    }
    else if (src == 13u) // D3DBLEND_BOTHINVSRCALPHA
    {
      src = 6;
      dst = 5;
    }
    if (srcA == 12u)
    {
      srcA = 5;
      dstA = 6;
    }
    else if (srcA == 13u)
    {
      srcA = 6;
      dstA = 5;
    }
    cba.srcColorBlendFactor = blend_factor(src, 0);
    cba.dstColorBlendFactor = blend_factor(dst, 0);
    cba.colorBlendOp = blend_op(k->op);
    cba.srcAlphaBlendFactor = blend_factor(srcA, 1);
    cba.dstAlphaBlendFactor = blend_factor(dstA, 1);
    cba.alphaBlendOp = blend_op(k->opA);
  }
  memset(&cb, 0, sizeof(cb));
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &cba;

  memset(&dy, 0, sizeof(dy));
  dy.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dy.dynamicStateCount = 5;
  dy.pDynamicStates = dyn;

  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  ci.stageCount = 2;
  ci.pStages = stages;
  ci.pVertexInputState = &vi;
  ci.pInputAssemblyState = &ia;
  ci.pViewportState = &vp;
  ci.pRasterizationState = &rs;
  ci.pMultisampleState = &ms;
  ci.pDepthStencilState = &ds;
  ci.pColorBlendState = &cb;
  ci.pDynamicState = &dy;
  ci.layout = g_layout;
  ci.renderPass = vk_draw_pass((VkFormat)k->colorFormat, (VkFormat)k->depthFormat, 0);
  ci.subpass = 0;
  r = p_vkCreateGraphicsPipelines(g_dev, g_cache, 1, &ci, NULL, &p);
  if (r != VK_SUCCESS)
  {
    snprintf(why, whySize, "vkCreateGraphicsPipelines answered %d", (int)r);
    return VK_NULL_HANDLE;
  }
  return p;
}

// Prints a summary of the number of built, failed, and executed draw calls for the vkdev backend.
static void summary_locked(void)
{
  printf("vkdev pipelines states %u built %u failed %u draws %u draws_refused %u\n", g_states, g_built, g_failed,
         g_draws, g_drawsRefused);
  fflush(stdout);
}

// The current state as a cache entry: the combination it names is built the first time a draw asks
// for it and found by hash every time after. The caller holds g_lock. `*refusedOut` names the case
// where the state cannot even be keyed (no vertex shader the layer can read, or a pixel shader that
// was refused at create); an entry whose pipeline is VK_NULL_HANDLE is a combination that was built
// and refused, which is a different answer and stays in the cache so the reason is printed once.
static struct entry* resolve_locked(u32 primitiveType, u32 upStride, int* refusedOut)
{
  struct vk_shader_prog *vs, *ps;
  struct key k;
  struct entry* e;
  u64 h;
  u32 unfed = 0;
  char why[192];
  char vsHex[20], psHex[20], keyHex[20];

  *refusedOut = 0;
  vs = vk_shader_of(g_st.vsObj);
  ps = g_st.psObj ? vk_shader_of(g_st.psObj) : vk_shader_null_ps();
  if (!vs || !ps)
  {
    // a draw this layer cannot even name a combination for: counted, and said once per reason
    static int saidVs, saidPs;

    if (!vs && !saidVs)
    {
      saidVs = 1;
      printf("vkdev pipeline draw refused: %s\n", g_st.vsObj ? "the bound vertex shader was refused at create"
                                                             : "no vertex shader bound (fixed-function vertex "
                                                               "processing is not translated)");
    }
    if (vs && !ps && !saidPs)
    {
      saidPs = 1;
      printf("vkdev pipeline draw refused: the bound pixel shader was refused at create\n");
    }
    fflush(stdout);
    *refusedOut = 1;
    return NULL;
  }
  const u32 shadowMask = shadow_mask(ps), rtx = vk_rtx_live();

  if (g_same.e && g_same.epoch == g_st.pipeEpoch && g_same.vs == vs->hash && g_same.ps == ps->hash &&
      g_same.prim == primitiveType && g_same.upStride == upStride && g_same.shadowMask == shadowMask &&
      g_same.rtx == rtx)
  {
    return g_same.e;
  }
  g_same.vs = vs->hash;
  g_same.ps = ps->hash;
  g_same.epoch = g_st.pipeEpoch;
  g_same.prim = primitiveType;
  g_same.upStride = upStride;
  g_same.shadowMask = shadowMask;
  g_same.rtx = rtx;
  g_same.e = NULL;
  build_key(&k, vs, ps, primitiveType, upStride, shadowMask, &unfed);
  h = key_hash(&k);
  if (g_last && g_last->hash == h && memcmp(&g_last->key, &k, sizeof(k)) == 0)
  {
    e = g_last;
  }
  else
  {
    for (e = g_bucket[h & (BUCKETS - 1u)]; e; e = e->next)
    {
      if (e->hash == h && memcmp(&e->key, &k, sizeof(k)) == 0)
      {
        break;
      }
    }
  }
  if (e)
  {
    g_last = g_same.e = e;
    return e;
  }

  // a combination no draw asked for before: build it
  e = calloc(1, sizeof(*e));
  if (!e)
  {
    *refusedOut = 1;
    return NULL;
  }
  e->key = k;
  e->hash = h;
  why[0] = 0;
  {
    VkShaderModule vsm = vk_shader_convert(vs);
    VkShaderModule psm = vk_shader_convert_shadow(ps, k.shadowMask, k.rt);

    if (!device_locked())
    {
      snprintf(why, sizeof(why), "%s", g_devWhy);
    }
    else if (!vsm)
    {
      snprintf(why, sizeof(why), "vertex shader: %s", vs->why);
    }
    else if (!psm)
    {
      snprintf(why, sizeof(why), "pixel shader: %s", ps->why);
    }
    else
    {
      e->pipeline = build_locked(&k, vsm, psm, why, sizeof(why));
    }
  }
  e->next = g_bucket[h & (BUCKETS - 1u)];
  g_bucket[h & (BUCKETS - 1u)] = e;
  g_last = e;
  g_states++;
  vk_shader_hex(vs->hash, vsHex, sizeof(vsHex));
  vk_shader_hex(ps->hash, psHex, sizeof(psHex));
  vk_shader_hex(h, keyHex, sizeof(keyHex));
  if (e->pipeline)
  {
    g_built++;
    printf("vkdev pipeline built state %s vs %s ps %s decl %u attr(s) %u stream(s) unfed %u topology %u cull %u "
           "z %u/%u/%u blend %u %u/%u/%u alpha %u/%u stencil %u mask 0x%x\n",
           keyHex, vsHex, psHex, k.nAttr, k.nBind, unfed, k.topology, k.cull, k.zenable, k.zwrite, k.zfunc,
           k.blend, k.src, k.dst, k.op, k.alphaFunc, k.alphaRef, k.stencil, k.writeMask);
    printf("vkdbg pipeline %llx vs %s ps %s\n", (unsigned long long)e->pipeline, vsHex, psHex); // VKDBG556
  }
  else
  {
    g_failed++;
    printf("vkdev pipeline refused state %s vs %s ps %s why \"%s\"\n", keyHex, vsHex, psHex, why);
  }
  summary_locked();
  return e;
}

// A draw that only resolves (5.1c's answer): counted, and 1 when the state has a pipeline.
int vk_draw_draw(u32 primitiveType, u32 primitiveCount, int indexed, u32 upStride)
{
  struct entry* e;
  int refused = 0, ok;

  (void)primitiveCount;
  (void)indexed;
  pthread_mutex_lock(&g_lock);
  g_draws++;
  e = resolve_locked(primitiveType, upStride, &refused);
  ok = e && e->pipeline != VK_NULL_HANDLE;
  if (!ok)
  {
    g_drawsRefused++;
  }
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// A draw that resolves AND names its bindings (5.1d, for src/backend/vk_target.c). Same state, same
// cache entry, one lock: the pipeline it hands over is only drawable with the streams, the index
// buffer, the textures and the constants of THIS state, and a second lookup after the lock goes is a
// draw that could bind another thread's state.
int vk_draw_resolve(u32 primitiveType, u32 primitiveCount, int indexed, u32 upStride,
                    struct vk_draw_bind* out)
{
  struct entry* e;
  u32 i;
  int refused = 0;

  (void)primitiveCount; // the cache keys on the STATE; the count belongs to the draw call, not the pipeline

  if (!out)
  {
    return 0;
  }
  memset(out, 0, sizeof(*out));
  pthread_mutex_lock(&g_lock);
  g_draws++;
  g_resolves++;
  e = resolve_locked(primitiveType, upStride, &refused);
  if (!e || !e->pipeline)
  {
    g_drawsRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  out->pipeline = e->pipeline;
  out->topology = e->key.topology;
  out->nBind = e->key.nBind;
  out->writeMask = e->key.writeMask;
  for (i = 0; i < e->key.nBind && i < VK_DRAW_MAX_STREAMS; i++)
  {
    u32 stream = e->key.bind[i].binding;
    out->bind[i].stream = stream;
    out->bind[i].offset = g_st.stream[stream].offset;
    out->bind[i].stride = g_st.stream[stream].stride;
    const struct vk_res_slot* s = g_st.stream[stream].buffer
                                        ? vk_d3d9_res_of(g_st.stream[stream].buffer)
                                        : NULL;

    out->bind[i].buffer = s ? s->buffer : VK_NULL_HANDLE;
    out->bind[i].slot = (struct vk_res_slot*)s;
  }
  {
    const struct vk_res_slot* s = g_st.indices ? vk_d3d9_res_of(g_st.indices) : NULL;

    out->indexBuffer = (indexed && s) ? s->buffer : VK_NULL_HANDLE;
    out->indexSlot = indexed ? (struct vk_res_slot*)s : NULL;
    out->indexBytes = s ? s->bytes : 0u;
    // The index WIDTH is not in the slot (a buffer has no VkFormat): it is the D3DFMT the create call
    // named, which the device layer keeps on the object.
    out->indexFormat = vk_d3d9_object_format(g_st.indices);
  }
  out->tex = g_st.tex;
  out->ss = (const u32 (*)[14])g_st.ss;
  out->ssEpoch = g_st.ssEpoch;
  out->texEpoch = g_st.texEpoch;
  out->samplerMask = ((g_st.psObj ? vk_shader_of(g_st.psObj) : vk_shader_null_ps())->info.samplerMask & 0xFFFFu) |
                     ((vk_shader_of(g_st.vsObj)->info.samplerMask & 0xFu) << 16);
  out->vsConsts = g_st.consts[0][0];
  out->psConsts = g_st.consts[1][0];
  out->constsEpoch[0] = g_st.constsEpoch[0];
  out->constsEpoch[1] = g_st.constsEpoch[1];
  out->constCount[0] = vk_shader_of(g_st.vsObj)->info.constCount;
  out->constCount[1] = VK_SPIRV_CONSTS; // a traced draw has the light's own values at the end of the block
  if (!e->key.rt)
  {
    out->constCount[1] = (g_st.psObj ? vk_shader_of(g_st.psObj) : vk_shader_null_ps())->info.constCount;
  }
  out->stencilRef = g_st.rs[RS_STENCILREF];
  out->shadowMask = e->key.shadowMask;
  out->scissorTest = g_st.rs[RS_SCISSORTESTENABLE] != 0;
  out->srgbWrite = g_st.rs[RS_SRGBWRITEENABLE] != 0;
  out->rt = e->key.rt;
  {
    const struct vk_shader_prog* vs = vk_shader_of(g_st.vsObj);
    const struct vk_shader_prog* ps = g_st.psObj ? vk_shader_of(g_st.psObj) : NULL;
    const struct vk_res_slot* s = g_st.stream[0].buffer ? vk_d3d9_res_of(g_st.stream[0].buffer) : NULL;
    int at = vk_spirv_location(0, 0); // POSITION0

    out->vsWorld = vs ? vs->roles.world : -1;
    out->vsMatrix = vs && vs->roles.matrix[0] ? vs->roles.matrix : NULL;
    out->vsViewProj = vs ? vs->roles.viewProj : -1;
    out->psSunDir = ps ? ps->roles.sunDir : -1;
    if (ps)
    {
      out->rtSamplers = ps->roles.rt;
    }
    out->fresh = s && s->upSerial && s->upSerial + 2u >= vk_res_up_serial(g_res);
    out->posType = 0xFFFFFFFFu;
    for (i = 0; i < e->key.nAttr; i++)
    {
      if (e->key.attr[i].location == at && e->key.attr[i].binding == 0u && e->key.bind[0].binding == 0u)
      {
        out->posType = e->key.attr[i].type;
        out->posOffset = e->key.attr[i].offset;
      }
    }
  }
  if (e->key.depthBias)
  {
    memcpy(&out->depthBias, &g_st.rs[RS_DEPTHBIAS], sizeof(float));
    memcpy(&out->slopeBias, &g_st.rs[RS_SLOPESCALEDEPTHBIAS], sizeof(float));
  }
  {
    const u32 c = g_st.rs[RS_BLENDFACTOR];

    out->blendConst[0] = (float)((c >> 16) & 0xFFu) / 255.0f; // D3DCOLOR: 0xAARRGGBB
    out->blendConst[1] = (float)((c >> 8) & 0xFFu) / 255.0f;
    out->blendConst[2] = (float)(c & 0xFFu) / 255.0f;
    out->blendConst[3] = (float)((c >> 24) & 0xFFu) / 255.0f;
  }
  pthread_mutex_unlock(&g_lock);
  return 1;
}

// Locks a mutex, calls summary_locked, and then unlocks the mutex to safely report drawing information.
void vk_draw_report(void)
{
  pthread_mutex_lock(&g_lock);
  summary_locked();
  pthread_mutex_unlock(&g_lock);
}

// Copies global drawing statistics into the provided structure using a mutex.
void vk_draw_counts(struct vk_draw_counts* out)
{
  pthread_mutex_lock(&g_lock);
  out->states = g_states;
  out->built = g_built;
  out->failed = g_failed;
  out->draws = g_draws;
  out->drawsRefused = g_drawsRefused;
  out->stateCalls = g_stateCalls;
  out->resolves = g_resolves;
  pthread_mutex_unlock(&g_lock);
}
