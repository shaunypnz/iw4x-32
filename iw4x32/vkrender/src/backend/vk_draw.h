#ifndef IW4X32_VK_DRAW_H
#define IW4X32_VK_DRAW_H
// IW4x-32: vk_draw - the device's draw state, recorded, and the VkPipeline every draw's state
// combination resolves to (phase 5.1c).
//
// Our IDirect3DDevice9 (src/backend/vk_d3d9.c) hands every state call here: render states, sampler
// states, textures, the vertex declaration, the two shaders, the float constants, the streams and the
// index buffer. Nothing is drawn yet (5.1d records and presents): a draw call is the moment the state
// it was issued with has to BE a pipeline, so the draw resolves it - a key built from exactly the
// state a VkPipeline bakes in (shaders, vertex layout, topology, blend, depth/stencil, cull, the alpha
// test as specialization constants), looked up in a cache, and built on the resource layer's device
// when it is new. One line per new combination:
//
//     vkdev pipeline built state <key> vs <hash> ps <hash> decl <attributes> ...
//     vkdev pipeline refused state <key> vs <hash> ps <hash> why "<why>"
//
// followed each time by the running summary the gate reads (the last one in a console agrees with
// every line before it):
//
//     vkdev pipelines states <S> built <P> failed <F> draws <D> draws_refused <R>
//
// What a pipeline is built against, until 5.1d gives the draws real targets: one colour attachment of
// B8G8R8A8_UNORM (the swap chain's format on the box) and the device's packed depth/stencil format.
//

#include "../win32.h"

#include <vulkan/vulkan.h>

#include "vk_spirv.h"

// D3DPRIMITIVETYPE / D3DRENDERSTATETYPE numbers the device needs to name.
#define VK_DRAW_MAX_STREAMS 16u
#define VK_DRAW_MAX_SAMPLERS 20u // 16 PS + D3DVERTEXTEXTURESAMPLER0..3 (257..260 map to 16..19)

void vk_draw_device_created(int autoDepthStencil); // CreateDevice / Reset: D3D9's default state

void vk_draw_render_state(u32 state, u32 value);
void vk_draw_sampler_state(u32 sampler, u32 type, u32 value);
void vk_draw_texture(u32 stage, const void* texture);
// `elements` is the D3DVERTEXELEMENT9 array the declaration was created with (D3DDECL_END
// included or not), `count` its element count; NULL = no declaration bound.
void vk_draw_vertex_declaration(const void* decl, const void* elements, u32 count);
void vk_draw_vertex_shader(const void* shaderObject);
void vk_draw_pixel_shader(const void* shaderObject);
void vk_draw_constants(u32 stage, u32 start, const float* values, u32 vec4Count); // stage VK_SH_VS/PS
void vk_draw_stream(u32 stream, const void* buffer, u32 offset, u32 stride);
void vk_draw_indices(const void* buffer);

// A draw: resolve the current state into a pipeline. `upStride` != 0 = a DrawPrimitiveUP /
// DrawIndexedPrimitiveUP, whose vertices come from the call itself at that stride (stream 0).
// Answers 1 when the state has a pipeline.
int vk_draw_draw(u32 primitiveType, u32 primitiveCount, int indexed, u32 upStride);

// IW4x-32: 5.1d - the target layer (src/backend/vk_target.c) records the draws. A VkFramebuffer can
// only be made against the render pass the pipelines were built against, and a draw can only be bound
// with what the pipeline was built for, so the objects 5.1c made ONCE are named here rather than
// built a second time by the layer that draws.
int vk_draw_device_ready(void); // 1 = the render pass / layout exist (or `vk_draw_why` says why not)
const char* vk_draw_why(void);
VkDevice vk_draw_device_handle(void);
VkRenderPass vk_draw_render_pass(void);
// IW4x-32: the target formats a draw renders to. 0 names the back buffer's own, _NONE no attachment.
#define VK_DRAW_FORMAT_NONE ((VkFormat)0x7FFFFFFE)
void vk_draw_targets(VkFormat color, VkFormat depth);
// What a Clear obeys of the render states: D3DRS_SRGBWRITEENABLE and D3DRS_SCISSORTESTENABLE
void vk_draw_clear_state(int* srgbWrite, int* scissorTest);
VkRenderPass vk_draw_pass(VkFormat color, VkFormat depth, int keepDepth);
VkRenderPass vk_draw_render_pass_load(void); // IW4x-32: the same pass, going on with the depth it left
VkFormat vk_draw_depth_format(void);
VkPipelineLayout vk_draw_pipeline_layout(void);
VkDescriptorSetLayout vk_draw_set_layout(void); // the set layout those pipelines were built with

// One draw, resolved: the pipeline AND everything binding it takes, from the same state and the same
// cache entry, under the same lock. `upStride` != 0 for the UP variants, whose vertices the target
// layer has to stage itself. Answers 1 with `out` filled when the state has a pipeline.
struct vk_draw_bind
{
  u32 firstVertex, numVertices; // IW4x-32: the vertices the call says it reads; 0 = it did not say
  VkPipeline pipeline;
  u32 topology; // the D3DPRIMITIVETYPE the pipeline was built for (D3D9 numbering)
  u32 nBind;    // streams the pipeline's vertex layout names
  struct
  {
    u32 stream;  // the Vulkan binding index (the D3D9 stream number, as 5.1c builds it)
    u32 offset;  // into the buffer
    u32 stride;
    struct vk_res_slot* slot; // whose buffer that is
    VkBuffer buffer;   // VK_NULL_HANDLE = the stream has no VkBuffer (say so, bind the dummy)
  } bind[VK_DRAW_MAX_STREAMS];
  VkBuffer indexBuffer; // VK_NULL_HANDLE for a non-indexed draw or a stream with no buffer
  struct vk_res_slot* indexSlot;
  u32 indexOffset;      // IW4x-32: where the UP variants' indices start in it (0 for a real buffer)
  u32 indexBytes;       // the index buffer's own length (0 = the create call never named one)
  u32 indexFormat;      // the D3DFMT_INDEX16 / _INDEX32 CreateIndexBuffer was asked for
  // IW4x-32: the draw state's own arrays, on the draw state's own thread (as the constants are): copying them was
  // 1.3 KB for every draw.
  const void* const* tex;    // the bound textures (the device's own objects)
  const u32 (*ss)[14];       // their sampler states (the VkSampler key)
  const u32* ssEpoch;        // one count per sampler, moved by a state that really changed
  u32 texEpoch;              // moved by any of those and by any other texture
  u32 samplerMask;           // the samplers this draw's two shaders read; the others are not looked at
  const float* vsConsts; // VK_SPIRV_CONSTS vec4s, or NULL when nothing was ever set
  const float* psConsts;
  u32 constCount[2];    // IW4x-32: how many of those vec4s this draw's two shaders can read
  u32 constsEpoch[2];   // counts every SetVertexShaderConstantF / SetPixelShaderConstantF: the
                       // target layer looks at a uniform block again only when its count moved
  u32 stencilRef;
  u32 shadowMask;       // IW4x-32: the pixel samplers that read a depth texture with a compare
  int scissorTest;      // IW4x-32: D3DRS_SCISSORTESTENABLE: off, the rectangle the engine named clips nothing
  int srgbWrite;        // IW4x-32: D3DRS_SRGBWRITEENABLE, and its pipeline is for the sRGB view of the target
  u32 rt;               // IW4x-32: the traced effects its pixel shader was built with (vk_rtx.h)
  struct vk_spirv_rt rtSamplers;
  int vsWorld, vsViewProj, psSunDir; // the registers of those constants, -1 = not named
  u32 posType, posOffset; // the position's D3DDECLTYPE and place in stream 0 (posType ~0 = elsewhere)
  int fresh;            // stream 0 was written this frame
  const char* vsMatrix; // a matrix the vertex shader names beside those two, or NULL
  float depthBias, slopeBias; // D3DRS_DEPTHBIAS (in units of the depth range) / _SLOPESCALEDEPTHBIAS
  float blendConst[4];  // D3DRS_BLENDFACTOR, unpacked
  u32 writeMask;        // D3DRS_COLORWRITEENABLE (0xF = all four)
};
int vk_draw_resolve(u32 primitiveType, u32 primitiveCount, int indexed, u32 upStride,
                    struct vk_draw_bind* out);

// The summary line (also printed after every new combination), with the census.
void vk_draw_report(void);

// The counters a test reads.
struct vk_draw_counts
{
  u32 states;   // distinct state combinations a draw asked for
  u32 built;    // of those, built into a VkPipeline
  u32 failed;   // of those, refused
  u32 draws;
  u32 drawsRefused;
  u32 stateCalls; // state calls recorded
  u32 resolves;   // draws that asked for their pipeline AND their bindings (5.1d)
};
void vk_draw_counts(struct vk_draw_counts* out);

#endif // IW4X32_VK_DRAW_H
