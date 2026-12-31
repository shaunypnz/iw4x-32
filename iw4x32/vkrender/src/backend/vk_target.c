// IW4x-32: vk_target.c - the render target, the command buffer and the recorded draws of our own
// IDirect3DDevice9 (phase 5.1d). See vk_target.h for what each D3D9 slot becomes and why the
// image -> host copy is the way the frame gates see this device at all.
//
// Three rules, each one a mistake this epic already paid for:
//
//   * ONE device. The VkImages of 5.1b and the VkPipelines of 5.1c live on the resource layer's
//     logical device, so the target images, the framebuffer and the command buffer are made on that
//     handle and submitted on its queue: Vulkan objects of two devices cannot be combined.
//   * ONE render pass. A pipeline is only drawable in the pass it was created against, so the pass,
//     its depth format and its descriptor layout come from vk_draw.c and are never rebuilt here.
//   * LAYOUTS THAT ARE ANNOUNCED. The layout an image is really in is the resource layer's record
//     (slot->layout), and every change of it is a barrier this layer records before the use that
//     needs it, with the record updated to match. An unannounced layout is what Vulkan calls
//     undefined behaviour; a box run of 2026-11-15 died inside the driver's own barrier code for
//     exactly that class of mistake.
//
// Threading: the engine drives its device from its renderer thread; the fastfile thread only creates
// and fills resources. Every entry point here takes one lock, so the frame's command buffer is never
// recorded into by two threads at once - the same mistake as 5.1b's, seen from this side.
//

#include "vk_target.h"

#include "vk_draw.h"
#include "vk_res.h"
#include "vk_d3d9.h" // vk_d3d9_res_of: the VkImage a bound texture really holds
#include "vk_rtx.h"   // IW4x-32: the scene the lit draws trace, and who casts a shadow in it
#include "vk_spirv.h" // the binding numbers and the constant-block size the pipelines were built for

#include "vk_sys.h" // IW4x-32 step 2: the lock on both lines (vk_port.h here, POSIX there)
#include "../vk_present_framegen.h" // IW4x-32: the UI-boundary capture and the generator's latches
#include "../post/wounds_vk.h"
#include "../post/fsr1_vk.h" // IW4x-32: the enlarging copy onto the window
#include "../post/scenefx_vk.h" // IW4x-32: SMAA and the HDR output
#include "../post/bloom_vk.h" // IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <math.h>
#include <vulkan/vulkan.h>

// Every entry point this layer calls, resolved once against the device. The resource layer's lesson
// is kept here: an instance-level question asked of a device answers NULL, and a layer that never
// counts what it asked for cannot tell that apart from a driver that has the command.
#define VK_TARGET_COMMANDS(V)                                                                                  \
  V(vkGetDeviceQueue) V(vkCreateImage) V(vkDestroyImage) V(vkGetImageMemoryRequirements)                        \
  V(vkAllocateMemory) V(vkFreeMemory) V(vkBindImageMemory) V(vkCreateImageView) V(vkDestroyImageView)           \
  V(vkCreateFramebuffer) V(vkDestroyFramebuffer) V(vkCreateCommandPool) V(vkDestroyCommandPool)                 \
  V(vkAllocateCommandBuffers) V(vkFreeCommandBuffers) V(vkBeginCommandBuffer) V(vkEndCommandBuffer)             \
  V(vkResetCommandBuffer) V(vkCmdBeginRenderPass) V(vkCmdEndRenderPass) V(vkCmdClearAttachments)                \
  V(vkResetDescriptorPool) V(vkCmdClearColorImage) V(vkCmdClearDepthStencilImage)                                                                                      \
  V(vkCmdPipelineBarrier) V(vkCmdSetViewport) V(vkCmdSetScissor) V(vkCmdSetBlendConstants)                      \
  V(vkCmdSetDepthBias) V(vkCmdSetStencilReference) V(vkCmdBindPipeline) V(vkCmdBindVertexBuffers)               \
  V(vkCmdBindIndexBuffer) V(vkCmdBindDescriptorSets) V(vkCmdDraw) V(vkCmdDrawIndexed) V(vkQueueSubmit)          \
  V(vkQueueWaitIdle) V(vkCreateBuffer) V(vkDestroyBuffer) V(vkGetBufferMemoryRequirements)                      \
  V(vkBindBufferMemory) V(vkMapMemory) V(vkUnmapMemory) V(vkFlushMappedMemoryRanges)                           \
  V(vkCmdUpdateBuffer) V(vkCmdCopyImageToBuffer) V(vkCmdCopyBufferToImage) V(vkCmdBlitImage) V(vkCreateSampler) V(vkDestroySampler)                    \
  V(vkCreateDescriptorPool) V(vkDestroyDescriptorPool) V(vkAllocateDescriptorSets)                              \
  V(vkUpdateDescriptorSets) V(vkCreateFence) V(vkWaitForFences) V(vkResetFences) V(vkCreateSemaphore)            \
  V(vkCreateQueryPool) V(vkCmdResetQueryPool) V(vkCmdBeginQuery) V(vkCmdEndQuery) V(vkGetQueryPoolResults)

#define VK_TARGET_FIELD(V) PFN_##V V;
#define VK_TARGET_ASK(V)                                                                                       \
  do                                                                                                           \
  {                                                                                                            \
    t->V = (PFN_##V)gdpa(t->dev, #V);                                                                          \
    t->wanted++;                                                                                               \
    if (t->V)                                                                                                  \
    {                                                                                                          \
      t->resolved++;                                                                                           \
    }                                                                                                          \
    else if (missingCount < 8u)                                                                                \
    {                                                                                                          \
      missing[missingCount++] = #V;                                                                            \
    }                                                                                                          \
  } while (0);

// D3DPRIMITIVETYPE, D3DFMT_INDEX16 / _INDEX32 (d3d9types.h)
#define D3DPT_POINTLIST 1u
#define D3DPT_LINELIST 2u
#define D3DPT_LINESTRIP 3u
#define D3DPT_TRIANGLELIST 4u
#define D3DPT_TRIANGLESTRIP 5u
#define D3DPT_TRIANGLEFAN 6u
#define D3DFMT_INDEX16 101u
#define D3DFMT_INDEX32 102u

// A read-back window is filled with this before the copy: "the answer is all marker" means the copy
// brought nothing back (the resource layer's rule, kept here too).
#define VK_TARGET_MARKER 0xA5u

// The constant blocks the shaders read (5.1c's binding model): 256 vec4s, one buffer per stage.
#define VK_TARGET_CONST_BYTES (VK_SPIRV_CONSTS * 16u)
// IW4x-32: how many draws one submission may record. Every draw names its own copy of the constant
// blocks, because a command buffer reads them when it EXECUTES, not when it is recorded. A frame that
// outgrows this goes on in the next slot (vk_target_draw), its depth kept; it is never dropped.
#define VK_TARGET_DRAW_SLOTS 2048u
// IW4x-32: frames in flight. The CPU records into one slot while the GPU draws the ones before it, and
// only waits when it comes back round to a slot the GPU has not finished.
#define VK_TARGET_FRAMES 3u
#define VK_TARGET_SWAP_IMAGES 16u
#define VK_TARGET_UP_MIN (4u * 1024u * 1024u) // each slot's share for the UP variants, grown on need
// What one UP draw may stage, and how many samplers / views the caches hold.
#define VK_TARGET_UP_MAX (32u * 1024u * 1024u)
#define VK_TARGET_SAMPLERS_MAX 512u
#define VK_TARGET_VIEWS 16384u
#define VK_TARGET_VIEW_BUCKETS 8192u // a power of two

// The Clear / scissor rectangles this layer copies at once; a Clear with more rectangles than this is
// recorded as a clear of the whole target, and says so.
#define VK_TARGET_RECTS 32u

// IW4x-32: the engine's occlusion queries (how many pixels of the sun are not hidden: its glare). A
// Vulkan query may not cross a render pass, a D3D9 one may, so every draw inside one counts on its
// own and the counts are added up once the GPU is done with that frame.
#define VK_TARGET_OCC_IDS 64u
#define VK_TARGET_OCC_DRAWS 256u

struct view_ent
{
  const void* obj; // the device object this view was made for
  VkImage img;     // what that object held at the time - a recycled slot cannot hit a stale view
  VkImageView view;
  int srgb;    // the view D3DSAMP_SRGBTEXTURE reads through
  int missing; // no view this layer can make; cached so the reason is printed once
  u32 next;    // the next entry of the same bucket (or of the free list), + 1; 0 ends it
};

// IW4x-32: one frame's worth of everything the GPU reads while it draws it.
// What a descriptor set holds: draws with the same textures and samplers share it.
struct set_ent
{
  VkImageView view[VK_DRAW_MAX_SAMPLERS];
  VkSampler sampler[VK_DRAW_MAX_SAMPLERS];
};

struct frame_slot
{
  VkCommandBuffer cmd;
  VkFence fence;
  int pending;  // submitted, not seen finished yet
  u64 serial;   // which submission that was
  VkBuffer up;  // the UP variants' vertices and indices
  VkDeviceMemory upMem;
  void* upMap;
  u32 upBytes, upUsed;
  VkDescriptorSet sets[VK_TARGET_DRAW_SLOTS];
  // The sets stay written from one frame of this slot to the next (two frames look at nearly the same textures) until
  // a texture view was destroyed since, or half of them are used: see ensure_cmd.
  u32 setsUsed, setsGone;
  u32 setBucket[VK_TARGET_DRAW_SLOTS * 2u]; // hash -> set index + 1, probed linearly
  struct set_ent setKey[VK_TARGET_DRAW_SLOTS];
  VkQueryPool occ;
  u32 occUsed;                       // queries of the pool this frame recorded
  u8 occOf[VK_TARGET_OCC_DRAWS];     // which engine query each belongs to
  u8 occEnded[VK_TARGET_OCC_IDS];    // the engine queries that ended in this frame
};

struct blit_slot // the copy onto the window, a submission of its own
{
  VkCommandBuffer cmd;
  VkFence fence;
  int pending;
};


// A VkSampler per distinct D3D9 sampler state: a frame with 717 SetSamplerState calls must not build
// a sampler per draw. The key is every field of the state that has a Vulkan answer.
struct sampler_ent
{
  u64 key;
  VkSampler sampler;
  struct sampler_ent* next;
};

// IW4x-32: what the engine's SetRenderTarget / SetDepthStencilSurface named.
struct attach
{
  int kind; // VK_TARGET_MAIN: this layer's own image; _SURFACE: `slot`; _NONE: nothing
  struct vk_res_slot* slot;
  VkImage img;
  VkFormat format;
  u32 level, layer, w, h;
};

#define VK_TARGET_WOUNDS 64u // the nearest that many
#define VK_TARGET_ATT_VIEWS 128u
#define VK_TARGET_FBS 128u
struct att_view
{
  VkImage img;
  u32 level, layer;
  VkFormat format;
  VkImageView view;
};
struct att_fb
{
  VkImageView color, depth;
  VkFramebuffer fb;
};

struct vk_target
{
  int tried, ready;
  char why[200];
  VkDevice dev;
  VkQueue queue;
  u32 queueFamily;
  struct vk_res* res;
  u32 resolved, wanted;

  u32 w, h;
  VkFormat colorFormat, depthFormat;
  VkRenderPass pass;
  VkFramebuffer fb;
  VkImage colorImg, depthImg;
  VkDeviceMemory colorMem, depthMem;
  VkImageView colorView, depthView;
  int attachmentsSettled; // the one barrier that puts them in the layouts the pass names

  VkCommandPool pool;
  VkCommandBuffer cmd; // the open slot's
  int cmdOpen, inPass;
  int depthSeen;  // IW4x-32: this frame has begun a pass on the main depth: the next ones keep it
  struct attach rt, ds;
  int depthOnly;  // the depth reaches past the colour target: a shadow map, drawn with no colour attached
  int srgb;       // the pass writes the colour through its sRGB view (D3DRS_SRGBWRITEENABLE)
  u32 tw, th;     // the extent both of them cover
  struct att_view attView[VK_TARGET_ATT_VIEWS];
  struct att_fb attFb[VK_TARGET_FBS];
  u32 attViews, attFbs;
  struct frame_slot slot[VK_TARGET_FRAMES];
  u8 occTaken[VK_TARGET_OCC_IDS];     // engine queries handed out
  u32 occCount;                       // one past the highest of them so far
  u32 occOpen;                        // the one between its Begin and End, + 1
  u32 occPixels[VK_TARGET_OCC_IDS];   // what each counted the last time it was finished
  u32 cur;        // the slot being recorded, or the last one that was
  u64 serial;     // submissions so far
  struct blit_slot blit[VK_TARGET_FRAMES];
  u32 blitCur;
  VkSemaphore shown[VK_TARGET_SWAP_IMAGES]; // per swap chain image: its copy is done, present may go

  // what the open command buffer has bound already: a draw only records what changed
  VkPipeline boundPipe;
  VkDescriptorSet boundSet, boundScene;
  // IW4x-32: the last draw's set and what it was made from, so a draw with the same textures looks nothing up
  VkDescriptorSet sameSet;
  u32 sameTex, sameMask, sameShadow, sameImages, sameCur;
  const void *sameRt, *sameDs;
  u32 samplerSeen[VK_DRAW_MAX_SAMPLERS]; // the sampler's state count its last VkSampler was looked up at
  int samplerCompare[VK_DRAW_MAX_SAMPLERS];
  u32 constSeen[2], constSeenBytes[2]; // the count the last copy was compared at, and how much of it was
  u32 boundVb; // how many of these are bound (0 = none known)
  VkBuffer boundBuf[VK_DRAW_MAX_STREAMS];
  VkDeviceSize boundBufAt[VK_DRAW_MAX_STREAMS];
  u32 boundOff[2];
  VkBuffer boundIndex;
  u32 boundIndexOffset;
  VkIndexType boundIndexType;
  int boundDyn;
  float boundBias[2];
  float boundBlend[4];
  u32 boundStencil;

  VkViewport vp; // the dynamic state, and whether the engine ever named it
  VkRect2D sc;
  int scOn;       // D3DRS_SCISSORTESTENABLE: off, `sc` is only remembered
  int vpNamed, scNamed;

  VkBuffer stage; // the frame read-back, and the staging of the UP variants
  VkDeviceMemory stageMem;
  void* stageMap;
  u32 stageBytes;

  // The two constant blocks, one copy per draw that changed them: slot f, copy i of stage s lives at
  // (f * VK_TARGET_DRAW_SLOTS + i) * VK_TARGET_CONST_BYTES of constBuf[s].
  VkBuffer constBuf[2];
  VkDeviceMemory constMem[2];
  void* constMap[2];
  u32 constUsed;     // draws recorded in this submission
  u32 constCopies[2]; // copies of each stage's block taken
  float constLast[2][VK_SPIRV_CONSTS * 4u]; // the last copy, to tell a draw that changed nothing
  u32 constLastBytes[2];                    // how much of the block that copy holds
  VkSampler samplerLast[VK_DRAW_MAX_SAMPLERS];
  struct vk_target_cost cost;

  VkDescriptorPool descPool;
  VkSampler whiteSampler;
  VkImage whiteImg; // 1x1 white: a texture the state names with no VkImage behind it draws white
  VkDeviceMemory whiteMem;
  VkImageView whiteView;
  VkBuffer dummy; // a stream the pipeline names that no SetStreamSource fed binds this
  VkDeviceMemory dummyMem;

  struct sampler_ent* samplers;
  u32 samplerCount;

  struct vk_target_counts c;

  VK_TARGET_COMMANDS(VK_TARGET_FIELD)
};

static struct vk_target g_t;
static struct view_ent g_views[VK_TARGET_VIEWS];
static u32 g_viewCount;
static u32 g_viewFree;                             // entries whose image is gone, + 1
static u32 g_viewBucket[VK_TARGET_VIEW_BUCKETS];   // the first entry of each bucket, + 1
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// ---- the small helpers ----
u64 vk_target_now_us(void)
{
  static LARGE_INTEGER freq;
  LARGE_INTEGER now;

  if (!freq.QuadPart)
  {
    QueryPerformanceFrequency(&freq);
  }
  QueryPerformanceCounter(&now);
  return freq.QuadPart ? (u64)now.QuadPart * 1000000ull / (u64)freq.QuadPart : 0u;
}

// Keeps the first reason the target could not be used.
static void set_why(struct vk_target* t, const char* fmt, ...)
{
  va_list ap;

  if (t->why[0])
  {
    return;
  }
  va_start(ap, fmt);
  vsnprintf(t->why, sizeof(t->why), fmt, ap);
  va_end(ap);
}

// One `vkdev target refuse ...` line per call site that met it, bounded: a red frame has to name
// which step refused, and a run that met it a thousand times must not fill its own console.
static void refuse(const char* fmt, ...)
{
  static int printed;
  char line[240];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(line, sizeof(line), fmt, ap);
  va_end(ap);
  if (printed < 12)
  {
    printed++;
    printf("vkdev target refuse %s\n", line);
    fflush(stdout);
  }
}

// The vertices one primitive of this type takes - and, because D3D9 numbers a primitive count the
// same way for both the indexed and the non-indexed draw, the indices too.
static u32 prim_size(u32 type)
{
  switch (type)
  {
  case D3DPT_POINTLIST:
    return 1u;
  case D3DPT_LINELIST:
  case D3DPT_LINESTRIP:
    return 2u;
  default:
    return 3u; // TRIANGLELIST / TRIANGLESTRIP / TRIANGLEFAN
  }
}

// Determines the appropriate image aspect flags based on the provided Vulkan format.
static VkImageAspectFlags aspect_of_format(VkFormat f)
{
  if (f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT ||
      f == VK_FORMAT_D16_UNORM_S8_UINT)
  {
    return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
  }
  if (vk_res_depth_format(f))
  {
    return VK_IMAGE_ASPECT_DEPTH_BIT;
  }
  return VK_IMAGE_ASPECT_COLOR_BIT;
}

// What a layout's user writes and reads. Written down once, a barrier stops being a guess.
static VkAccessFlags layout_access(VkImageLayout l)
{
  switch (l)
  {
  case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
    return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
    return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
  case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
    return VK_ACCESS_TRANSFER_READ_BIT;
  case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
    return VK_ACCESS_TRANSFER_WRITE_BIT;
  case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
    return VK_ACCESS_SHADER_READ_BIT;
  case VK_IMAGE_LAYOUT_GENERAL:
    return VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
  default:
    return 0;
  }
}

// IW4x-32: FSR 1 between the drawn frame and the window's image (vk_target_blit_to).
static struct
{
  struct iw4x32_fsr1_vk pass;
  vk_target_fsr1_policy policy;
  VkImage out;
  VkDeviceMemory mem;
  VkImageView view;
  u32 w, h;      // the output image's size
  int broken;    // the device refused it once: the linear copy from there on
  unsigned int frames;
} g_fsr1;

// IW4x-32: SMAA before the HUD, HDR on the copy onto the window.
static struct
{
  struct iw4x32_scenefx fx;
  volatile int smaa, hdr;       // the settings
  volatile float paper, peak;   // nits
  volatile int space;           // the window's: 0 SDR, 1 HDR10, 2 scRGB
  volatile int broken;          // the device refused the passes: the picture stays as it was drawn
  u32 sceneFrame;               // cost.frames + 1 when fx.scene was filled; 0 never
  int sceneRead;                // fx.scene is SHADER_READ_ONLY_OPTIMAL (else it has no contents)
  VkImageView hdrPicture;       // what the HDR set points at
  unsigned int smaaFrames, hdrFrames;
} g_sfx;

// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap at scene_done - the 3D
// picture finished, the HUD not drawn yet. The two dvars (r_bloomQuality, r_tonemap) arrive through
// vk_target_set_postfx_policy; at their defaults (0, 0) nothing here runs and the frame costs what
// it cost before the module existed.
static struct
{
  struct iw4x32_bloom fx;
  volatile int quality; // r_bloomQuality: 0 stock bloom, 1 the threshold chain
  volatile int tonemap; // r_tonemap: 0 stock/gamma, 1 ACES, 2 AgX
  volatile int broken;  // the device refused the passes: the picture stays as it was drawn
  VkImageView color;    // what the sets point at (the frame's colour)
  u32 w, h;             // the size they were sized for
  unsigned int frames;
} g_postfx;

// The images go; the pipelines stay. The queue is idle here.
static void postfx_drop(void)
{
  iw4x32_bloom_drop(&g_postfx.fx);
  g_postfx.color = VK_NULL_HANDLE;
}

// The mips and the composite, and the sets pointed at them. The queue is idle here.
static int postfx_open(struct vk_target* t)
{
  char err[200] = "";

  if (g_postfx.fx.ready && g_postfx.fx.dev.device != t->dev)
  {
    memset(&g_postfx.fx, 0, sizeof(g_postfx.fx)); // built on a device that is gone, and its objects with it
    postfx_drop();
  }
  if (g_postfx.fx.out.view && g_postfx.color == t->colorView && g_postfx.w == t->w && g_postfx.h == t->h)
  {
    return 1; // free_target drops them with the colour they were sized for
  }
  if (!g_postfx.fx.ready)
  {
    struct iw4x32_bloom_device dev;

    memset(&dev, 0, sizeof(dev));
    dev.gipa = vk_res_instance_proc_addr(t->res);
    dev.instance = vk_res_instance_handle(t->res);
    dev.physical = vk_res_physical_handle(t->res);
    dev.device = t->dev;
    if (!iw4x32_bloom_init(&g_postfx.fx, &dev, err, sizeof(err)))
    {
      refuse("bloom: %s", err);
      g_postfx.broken = 1;
      return 0;
    }
  }
  if (!iw4x32_bloom_size(&g_postfx.fx, t->colorView, t->w, t->h, err, sizeof(err)))
  {
    refuse("bloom: %s", err);
    postfx_drop();
    g_postfx.broken = 1;
    return 0;
  }
  g_postfx.color = t->colorView;
  g_postfx.w = t->w;
  g_postfx.h = t->h;
  return 1;
}

// The dvars' values, pushed by the client (IW4x32Vk.cpp) when either changes. 0/0 is the stock
// path: scene_done runs nothing and the frame is the frame the game drew.
void vk_target_set_postfx_policy(int quality, int tonemap)
{
  g_postfx.quality = quality;
  g_postfx.tonemap = tonemap;
}

// Frames the chain and the composite have graded since the start, for the status line.
unsigned int vk_target_postfx_frames(void)
{
  return g_postfx.frames;
}

// IW4x-32: bullet wounds on the bodies (post/wounds_vk.h). The list comes from the client's own thread, the view from
// the draws of the picture they go on.
static void barrier_image(struct vk_target* t, VkImage img, VkImageAspectFlags aspects, VkImageLayout from,
                          VkImageLayout to);
static VkViewport shifted_viewport(const struct vk_target* t);
static void break_pass(struct vk_target* t);
static void forget_bound(struct vk_target* t);
static struct
{
  struct iw4x32_wounds fx;
  VkImageView color; // what the framebuffer was made on
  int broken, depthRead; // refused for good; the depth image was made for a shader to read
  u32 count;             // read without the lock by every draw: 0 costs one test
  struct iw4x32_wound list[VK_TARGET_WOUNDS];
  float eye[3];                  // where the client says the camera is
  struct iw4x32_wounds_view view; // ... and the draws' own word, the nearest to that
  float off;                     // how near it is
  int seen;
  unsigned int drawn, frames;
  unsigned int asked, unseen, looked; // pictures with a list, those whose view no draw told, draws looked at
  float nearest;                       // the nearest miss of those
} g_wounds;
static pthread_mutex_t g_woundsLock = PTHREAD_MUTEX_INITIALIZER; // the list and the client's eye

// The client's list for the frames from here on, and where the camera is.
void vk_target_set_wounds(const struct iw4x32_wound* list, unsigned int count, const float* eye)
{
  pthread_mutex_lock(&g_woundsLock);
  count = count < VK_TARGET_WOUNDS ? count : VK_TARGET_WOUNDS;
  if (count)
  {
    memcpy(g_wounds.list, list, count * sizeof(*list));
    memcpy(g_wounds.eye, eye, sizeof(g_wounds.eye));
  }
  g_wounds.count = g_wounds.broken ? 0u : count;
  pthread_mutex_unlock(&g_woundsLock);
}

// 1 until the device has refused the pass. `drawn` counts wounds put into a picture since the start.
int vk_target_wounds(unsigned int* drawn, unsigned int* frames)
{
  *drawn = g_wounds.drawn;
  *frames = g_wounds.frames;
  return !g_wounds.broken;
}

// A draw of the 3D picture tells how the picture is seen. The map's surfaces are drawn with a matrix that only takes
// the eye's place away, so of the draws whose matrix only moves, the one that agrees with the client is the eye's.
void vk_target_wounds_why(unsigned int* asked, unsigned int* unseen, unsigned int* looked, float* nearest)
{
  *asked = g_wounds.asked;
  *unseen = g_wounds.unseen;
  *looked = g_wounds.looked;
  *nearest = g_wounds.nearest;
}

static void wounds_watch(struct vk_target* t, const struct vk_draw_bind* b)
{
  const float *m, *v;
  float off = 0.0f;
  int i, k;

  if (b->vsWorld < 0 || b->vsViewProj < 0 || !b->vsConsts || t->rt.kind != VK_TARGET_MAIN ||
      t->ds.kind != VK_TARGET_MAIN || t->vp.maxDepth < 0.1f || t->vp.width < 1.0f)
  {
    return;
  }
  m = b->vsConsts + (u32)b->vsWorld * 4u;
  for (i = 0; i < 3; i++)
  {
    for (k = 0; k < 3; k++)
    {
      if (fabsf(m[i * 4 + k] - (i == k ? 1.0f : 0.0f)) > 1e-4f)
      {
        return;
      }
    }
    off += fabsf(-m[i * 4 + 3] - g_wounds.eye[i]);
  }
  g_wounds.looked++;
  g_wounds.nearest = !g_wounds.seen && (off < g_wounds.nearest || g_wounds.nearest == 0.0f) ? off : g_wounds.nearest;
  if (off > 96.0f || (g_wounds.seen && off >= g_wounds.off))
  {
    return;
  }
  v = b->vsConsts + (u32)b->vsViewProj * 4u;
  memcpy(g_wounds.view.clip, v, sizeof(g_wounds.view.clip));
  for (i = 0; i < 3; i++)
  {
    g_wounds.view.eye[i] = -m[i * 4 + 3];
  }
  g_wounds.view.vp = shifted_viewport(t);
  g_wounds.off = off;
  g_wounds.seen = 1;
}

// The framebuffer and the view go; the pipeline stays. The queue is idle here.
static void wounds_drop(void)
{
  iw4x32_wounds_drop(&g_wounds.fx);
  g_wounds.color = VK_NULL_HANDLE;
}

// Paints them onto the finished 3D picture. Everything stays as it was when the device cannot.
static void wounds_draw(struct vk_target* t)
{
  static struct iw4x32_wound list[VK_TARGET_WOUNDS]; // under g_lock
  char err[200] = "the depth cannot be read by a shader";
  int ok = g_wounds.depthRead;
  u32 n;

  pthread_mutex_lock(&g_woundsLock);
  n = g_wounds.count;
  memcpy(list, g_wounds.list, n * sizeof(list[0]));
  pthread_mutex_unlock(&g_woundsLock);
  g_wounds.asked += n != 0;
  g_wounds.unseen += n && !g_wounds.seen;
  if (!n || g_wounds.broken || !g_wounds.seen)
  {
    return;
  }
  g_wounds.seen = 0;
  if (ok && g_wounds.fx.ready && g_wounds.fx.dev.device != t->dev)
  {
    memset(&g_wounds.fx, 0, sizeof(g_wounds.fx)); // built on a device that is gone, and its objects with it
    g_wounds.color = VK_NULL_HANDLE;
  }
  if (ok && !g_wounds.fx.ready)
  {
    struct iw4x32_wounds_device dev;

    dev.gipa = vk_res_instance_proc_addr(t->res);
    dev.instance = vk_res_instance_handle(t->res);
    dev.physical = vk_res_physical_handle(t->res);
    dev.device = t->dev;
    ok = iw4x32_wounds_init(&g_wounds.fx, &dev, t->colorFormat, err, sizeof(err));
  }
  if (ok && g_wounds.color != t->colorView) // free_target drops it with the colour it was made on
  {
    ok = iw4x32_wounds_size(&g_wounds.fx, t->colorView, t->depthImg, t->depthFormat, t->w, t->h, err, sizeof(err));
    g_wounds.color = ok ? t->colorView : VK_NULL_HANDLE;
  }
  if (!ok)
  {
    refuse("wounds: %s", err);
    g_wounds.broken = 1;
    g_wounds.count = 0;
    return;
  }
  break_pass(t); // the next draw opens it again and loads what is there
  barrier_image(t, t->depthImg, aspect_of_format(t->depthFormat), VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  n = iw4x32_wounds_record(&g_wounds.fx, t->cmd, list, n, &g_wounds.view);
  barrier_image(t, t->depthImg, aspect_of_format(t->depthFormat), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
  forget_bound(t); // it bound its own pipeline, viewport and scissor
  g_wounds.drawn += n;
  g_wounds.frames += n != 0;
}

// The images go; the pipelines stay. The queue is idle here.
static void scenefx_drop(void)
{
  iw4x32_scenefx_drop(&g_sfx.fx);
  g_sfx.sceneFrame = 0;
  g_sfx.sceneRead = 0;
  g_sfx.hdrPicture = VK_NULL_HANDLE;
}

// The output image goes; the pass itself (its pipelines) stays. The queue is idle here.
static void fsr1_drop(struct vk_target* t)
{
  if (g_fsr1.view)
  {
    t->vkDestroyImageView(t->dev, g_fsr1.view, NULL);
  }
  if (g_fsr1.out)
  {
    t->vkDestroyImage(t->dev, g_fsr1.out, NULL);
  }
  if (g_fsr1.mem)
  {
    t->vkFreeMemory(t->dev, g_fsr1.mem, NULL);
  }
  g_fsr1.view = VK_NULL_HANDLE;
  g_fsr1.out = VK_NULL_HANDLE;
  g_fsr1.mem = VK_NULL_HANDLE;
  g_fsr1.w = g_fsr1.h = 0;
}

// IW4x-32: the finished picture at the window's size, for a window Vulkan cannot present to (vk_target_window_pixels).
static struct
{
  VkImage img;
  VkDeviceMemory mem, bufMem;
  VkImageView view;
  VkBuffer buf;
  void* map;
  u32 w, h;
} g_win;

static void free_host_buffer(struct vk_target* t, VkBuffer* buf, VkDeviceMemory* mem, void** map);

// Destroys it. The queue is idle here.
static void window_drop(struct vk_target* t)
{
  if (g_win.view)
  {
    t->vkDestroyImageView(t->dev, g_win.view, NULL);
  }
  if (g_win.img)
  {
    t->vkDestroyImage(t->dev, g_win.img, NULL);
  }
  if (g_win.mem)
  {
    t->vkFreeMemory(t->dev, g_win.mem, NULL);
  }
  free_host_buffer(t, &g_win.buf, &g_win.bufMem, &g_win.map);
  memset(&g_win, 0, sizeof(g_win));
}

// Inserts a pipeline barrier to transition an image between specified layouts when necessary.
static void barrier_image(struct vk_target* t, VkImage img, VkImageAspectFlags aspects,
                          VkImageLayout from, VkImageLayout to)
{
  VkImageMemoryBarrier b;

  if (from == to || !t->cmd)
  {
    return;
  }
  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0u : layout_access(from);
  b.dstAccessMask = layout_access(to);
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange.aspectMask = aspects;
  b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
  b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
  t->vkCmdPipelineBarrier(t->cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

// Flushes a specified memory range on the device memory associated with the target.
static void flush_range(struct vk_target* t, VkDeviceMemory mem, u64 offset, u64 bytes)
{
  VkMappedMemoryRange mr;

  if (!bytes)
  {
    return;
  }
  memset(&mr, 0, sizeof(mr));
  mr.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
  mr.memory = mem;
  mr.offset = offset;
  mr.size = bytes;
  t->vkFlushMappedMemoryRanges(t->dev, 1, &mr);
}

// Let go of one of those buffers: unmapped, freed, and the caller's words set to 0 so a later
// "is it still there?" test cannot read a stale handle.
static void free_host_buffer(struct vk_target* t, VkBuffer* buf, VkDeviceMemory* mem, void** map)
{
  if (map && *map)
  {
    t->vkUnmapMemory(t->dev, *mem);
    *map = NULL;
  }
  if (*mem)
  {
    t->vkFreeMemory(t->dev, *mem, NULL);
    *mem = VK_NULL_HANDLE;
  }
  if (*buf)
  {
    t->vkDestroyBuffer(t->dev, *buf, NULL);
    *buf = VK_NULL_HANDLE;
  }
}

// A host-visible, host-coherent buffer, mapped for the run. The resource layer's staging arena is
// deliberately NOT shared with it: an upload and a frame read-back that share one arena alias each
// other's bytes, and the 5.1b round already chased a read-back that answered another object's data.
static int make_host_buffer(struct vk_target* t, VkBuffer* buf, VkDeviceMemory* mem, void** map,
                            u32 bytes, const char* what)
{
  VkBufferCreateInfo bi;
  VkMemoryAllocateInfo mai;
  VkMemoryRequirements req;
  u32 type = 0;

  if (map)
  {
    *map = NULL;
  }
  *buf = VK_NULL_HANDLE;
  *mem = VK_NULL_HANDLE;
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bi.size = bytes;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
             VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
             VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
  if (t->vkCreateBuffer(t->dev, &bi, NULL, buf) != VK_SUCCESS)
  {
    refuse("vkCreateBuffer(%s, %u byte(s)) failed", what, bytes);
    return 0;
  }
  t->vkGetBufferMemoryRequirements(t->dev, *buf, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  // The CPU reads the frame back out of `stage`: from memory that is not cached that takes tens of ms.
  if (((buf != &t->stage && buf != &g_win.buf) ||
       !vk_res_pick_memory(t->res, &req,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                             VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                           &type)) &&
      !vk_res_pick_memory(t->res, &req,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &type))
  {
    refuse("%s: the device offers no host-visible memory type for %llu byte(s)", what,
           (unsigned long long)req.size);
    t->vkDestroyBuffer(t->dev, *buf, NULL);
    return 0;
  }
  mai.memoryTypeIndex = type;
  if (t->vkAllocateMemory(t->dev, &mai, NULL, mem) != VK_SUCCESS)
  {
    refuse("vkAllocateMemory(%s, %u byte(s)) failed", what, bytes);
    t->vkDestroyBuffer(t->dev, *buf, NULL);
    return 0;
  }
  if (t->vkBindBufferMemory(t->dev, *buf, *mem, 0) != VK_SUCCESS)
  {
    refuse("vkBindBufferMemory(%s) failed", what);
    free_host_buffer(t, buf, mem, map);
    return 0;
  }
  if (map && t->vkMapMemory(t->dev, *mem, 0, req.size, 0, map) != VK_SUCCESS)
  {
    refuse("vkMapMemory(%s) failed", what);
    free_host_buffer(t, buf, mem, map);
    return 0;
  }
  return 1;
}

// ---- the sampler cache ----
// D3DSAMPLERSTATETYPE (d3d9types.h), the numbers vk_draw_sampler_state files them under. IW4x-32: this
// used to read 6/7/8 as the address modes and 10 as the filter, which are the min filter, the mip filter,
// the LOD bias and the anisotropy: every texture was wrapped and filtered by the wrong setting.
#define SS_ADDRESSU 1u
#define SS_ADDRESSV 2u
#define SS_ADDRESSW 3u
#define SS_BORDERCOLOR 4u
#define SS_MAGFILTER 5u
#define SS_MINFILTER 6u
#define SS_MIPFILTER 7u
#define SS_MIPLODBIAS 8u // a float's bits
#define SS_MAXMIPLEVEL 9u
#define SS_MAXANISOTROPY 10u
#define SS_SRGBTEXTURE 11u
// Generates a unique 64-bit hash key from an array of sampler state values.
static u64 sampler_key(const u32* ss, int compare)
{
  static const u32 take[10] = {SS_ADDRESSU, SS_ADDRESSV, SS_ADDRESSW, SS_BORDERCOLOR, SS_MAGFILTER,
                              SS_MINFILTER, SS_MIPFILTER, SS_MIPLODBIAS, SS_MAXMIPLEVEL,
                               SS_MAXANISOTROPY};
  u64 h = compare ? 0x9AE16A3B2F90404Full : 0xCBF29CE484222325ull;
  u32 i;

  for (i = 0; i < 10u; i++)
  {
    h ^= ss[take[i]];
    h *= 0x100000001B3ull;
  }
  return h;
}

// Converts a D3D texture filter enumeration value to a Vulkan filter enum, mapping linear and anisotropic to linear
// and others to nearest.
static VkFilter d3d_filter(u32 v) // D3DTEXF_*: 0 NONE, 1 POINT, 2 LINEAR, 3 ANISOTROPIC
{
  return v == 2u || v == 3u ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
}

// Converts a D3D mipmap mode value to the corresponding Vulkan sampler mipmap mode.
static VkSamplerMipmapMode d3d_mip(u32 v)
{
  return v == 2u || v == 3u ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
}

// Translates a D3D texture address mode integer to a Vulkan sampler address mode.
static VkSamplerAddressMode d3d_address(u32 v)
{
  switch (v)
  {
  case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;          // D3DTADDRESS_WRAP
  case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; // MIRROR
  case 3: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;   // CLAMP
  case 4: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER; // BORDER
  // D3DTADDRESS_MIRRORONCE (mirror, then clamp past the edge): the closest mode every device has is
  // MIRRORED_REPEAT, and the difference only shows beyond a texture's first repeat.
  case 5: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT; // MIRRORONCE
  default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
  }
}

// Creates and stores a VkSampler if one matching the provided settings does not already exist.
static VkSampler get_sampler(struct vk_target* t, const u32* ss, int compare)
{
  u64 key = sampler_key(ss, compare);
  struct sampler_ent* e;
  VkSamplerCreateInfo ci;
  float lodBias;

  for (e = t->samplers; e; e = e->next)
  {
    if (e->key == key)
    {
      return e->sampler;
    }
  }
  if (t->samplerCount >= VK_TARGET_SAMPLERS_MAX)
  {
    return t->whiteSampler;
  }
  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  ci.magFilter = d3d_filter(ss[SS_MAGFILTER]);
  ci.minFilter = d3d_filter(ss[SS_MINFILTER]);
  ci.mipmapMode = d3d_mip(ss[SS_MIPFILTER]);
  ci.addressModeU = d3d_address(ss[SS_ADDRESSU]);
  ci.addressModeV = d3d_address(ss[SS_ADDRESSV]);
  ci.addressModeW = d3d_address(ss[SS_ADDRESSW]);
  // The three border colours core Vulkan has; the engine's borders are black or white.
  ci.borderColor = (ss[SS_BORDERCOLOR] & 0x00FFFFFFu) ? VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE
                   : (ss[SS_BORDERCOLOR] >> 24)       ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK
                                                      : VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
  // D3D9 hands the bias as a float's bits. Every device allows at least 2 either way (the smallest
  // maxSamplerLodBias the specification lets one report).
  memcpy(&lodBias, &ss[SS_MIPLODBIAS], sizeof(lodBias));
  if (!(lodBias >= -2.0f)) // NaN lands here too
  {
    lodBias = lodBias < -2.0f ? -2.0f : 0.0f;
  }
  ci.mipLodBias = lodBias > 2.0f ? 2.0f : lodBias;
  ci.minLod = (float)(ss[SS_MAXMIPLEVEL] < 16u ? ss[SS_MAXMIPLEVEL] : 0u); // the largest mip allowed
  // D3DTEXF_NONE between mips means the first one only; 0.25 is how Vulkan spells that and still
  // tells magnification from minification.
  ci.maxLod = ss[SS_MIPFILTER] ? 1000.0f : ci.minLod + 0.25f;
  if ((ss[SS_MINFILTER] == 3u || ss[SS_MAGFILTER] == 3u) && ss[SS_MAXANISOTROPY] > 1u && !compare)
  {
    const float most = vk_res_max_anisotropy(t->res), asked = (float)ss[SS_MAXANISOTROPY];

    ci.anisotropyEnable = most > 1.0f;
    ci.maxAnisotropy = asked < most ? asked : most;
  }
  if (compare) // a depth texture: lit where the asked z is not behind the stored one
  {
    ci.compareEnable = VK_TRUE;
    ci.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
  }
  e = calloc(1, sizeof(*e));
  if (!e)
  {
    return t->whiteSampler;
  }
  if (t->vkCreateSampler(t->dev, &ci, NULL, &e->sampler) != VK_SUCCESS)
  {
    refuse("vkCreateSampler(filter %u address %u/%u/%u) failed", ss[SS_MINFILTER], ss[SS_ADDRESSU],
           ss[SS_ADDRESSV], ss[SS_ADDRESSW]);
    free(e);
    return t->whiteSampler;
  }
  e->key = key;
  e->next = t->samplers;
  t->samplers = e;
  t->samplerCount++;
  t->c.samplers++;
  return e->sampler;
}

// ---- entry points and the frame's command buffer ----
static int resolve_commands(struct vk_target* t, struct vk_res* res)
{
  PFN_vkGetDeviceProcAddr gdpa;
  const char* missing[8];
  u32 missingCount = 0, i;

  gdpa = vk_res_device_proc_addr(res);
  t->res = res;
  t->dev = vk_res_device_handle(res);
  t->queue = vk_res_queue_handle(res);
  t->queueFamily = vk_res_queue_family(res);
  if (!gdpa || !t->dev)
  {
    set_why(t, "the resource layer named no device to draw on");
    return 0;
  }
  if (!t->queue)
  {
    set_why(t, "that device has no queue to submit to");
    return 0;
  }
  VK_TARGET_COMMANDS(VK_TARGET_ASK)
  if (t->resolved != t->wanted)
  {
    for (i = 0; i < missingCount; i++)
    {
      refuse("the device answered no entry point for %s", missing[i]);
    }
    set_why(t, "the device answered %u of %u entry point(s)", t->resolved, t->wanted);
    return 0;
  }
  printf("vkdev target device shared with 5.1b/5.1c, queue %u: %u/%u entry point(s)\n",
         t->queueFamily, t->resolved, t->wanted);
  return 1;
}

// IW4x-32: the driver reset the card, or it was taken away. Nothing this device made can be used again: every later
// frame is refused, the picture stands still and the game runs on behind it. The game asks and says so (IW4x32Vk.cpp).
static volatile long g_deviceLost;

static void note_lost(VkResult r)
{
  if (r == VK_ERROR_DEVICE_LOST)
  {
    g_deviceLost = 1;
  }
}

int vk_target_device_lost(void)
{
  return g_deviceLost != 0;
}

// Creates a Vulkan fence object if one is not already provided.
static int make_fence(struct vk_target* t, VkFence* fence)
{
  VkFenceCreateInfo fi;

  if (*fence)
  {
    return 1;
  }
  memset(&fi, 0, sizeof(fi));
  fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
  if (t->vkCreateFence(t->dev, &fi, NULL, fence) != VK_SUCCESS)
  {
    *fence = VK_NULL_HANDLE;
    refuse("vkCreateFence for a frame failed");
    return 0;
  }
  return 1;
}

// Waits for a specified Vulkan fence to be signaled, updates timing costs, and resets the fence.
static int fence_done(struct vk_target* t, VkFence fence, int* pending)
{
  VkResult r;
  u64 from;

  if (!*pending)
  {
    return 1;
  }
  from = vk_target_now_us();
  r = t->vkWaitForFences(t->dev, 1, &fence, VK_TRUE, UINT64_MAX);
  t->cost.waitUs += vk_target_now_us() - from;
  if (r != VK_SUCCESS)
  {
    note_lost(r);
    refuse("vkWaitForFences answered %d for a frame", (int)r);
    return 0;
  }
  t->vkResetFences(t->dev, 1, &fence);
  *pending = 0;
  return 1;
}

// IW4x-32: the GPU is done with the frame, so its counts are there to read.
static void occ_collect(struct vk_target* t, struct frame_slot* f)
{
  u64 sum[VK_TARGET_OCC_IDS] = { 0 };
  u32 got[VK_TARGET_OCC_DRAWS];
  u32 i;

  if (f->occUsed && t->vkGetQueryPoolResults(t->dev, f->occ, 0, f->occUsed, sizeof(got), got, sizeof(got[0]), 0) == VK_SUCCESS)
  {
    for (i = 0; i < f->occUsed; i++)
    {
      sum[f->occOf[i]] += got[i];
    }
  }
  for (i = 0; i < t->occCount; i++)
  {
    if (f->occEnded[i])
    {
      t->occPixels[i] = sum[i] > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)sum[i];
      f->occEnded[i] = 0;
    }
  }
  f->occUsed = 0;
}

// Checks if a fence is done, and if a previous slot was pending, it collects occupied resources.
static int slot_done(struct vk_target* t, struct frame_slot* f)
{
  int was = f->pending;

  if (!fence_done(t, f->fence, &f->pending))
  {
    return 0;
  }
  if (was)
  {
    occ_collect(t, f);
  }
  return 1;
}

// A query for the draw about to be recorded, when the engine is counting. -1: none.
static int occ_begin(struct vk_target* t)
{
  struct frame_slot* f = &t->slot[t->cur];

  if (!t->occOpen || !f->occ || f->occUsed >= VK_TARGET_OCC_DRAWS)
  {
    return -1;
  }
  f->occOf[f->occUsed] = (u8)(t->occOpen - 1u);
  t->vkCmdBeginQuery(t->cmd, f->occ, f->occUsed, vk_res_precise_queries(t->res) ? VK_QUERY_CONTROL_PRECISE_BIT : 0u);
  return (int)f->occUsed++;
}

// Every submission of this layer, finished: for whoever reads the result or destroys what it used.
static int all_done(struct vk_target* t)
{
  u32 i;
  int ok = 1;

  for (i = 0; i < VK_TARGET_FRAMES; i++)
  {
    ok = slot_done(t, &t->slot[i]) && ok;
    ok = fence_done(t, t->blit[i].fence, &t->blit[i].pending) && ok;
  }
  return ok;
}

// Resets the bound pipeline, sets, scene, index, and dynamic state handles to null.
static void forget_bound(struct vk_target* t)
{
  t->boundPipe = VK_NULL_HANDLE;
  t->boundSet = t->boundScene = VK_NULL_HANDLE;
  t->boundIndex = VK_NULL_HANDLE;
  t->boundDyn = 0;
  t->boundVb = 0;
}

// Calculates a view bucket index using a hash of the provided object pointer.
static u32 view_bucket(const void* obj)
{
  u64 h = (u64)(uintptr_t)obj * 0x9E3779B97F4A7C15ull;

  return (u32)(h >> 40) & (VK_TARGET_VIEW_BUCKETS - 1u);
}

// The resource layer is about to destroy `image`: its views go first, and the entry with them.
static void fb_gone(struct vk_target* t, VkImageView view)
{
  u32 i;

  for (i = 0; i < t->attFbs;)
  {
    if (view && t->attFb[i].color != view && t->attFb[i].depth != view)
    {
      i++;
      continue;
    }
    t->vkDestroyFramebuffer(t->dev, t->attFb[i].fb, NULL);
    t->attFb[i] = t->attFb[--t->attFbs];
  }
}

// Removes and destroys attached view images from a target when the associated image changes.
static void attach_views_gone(struct vk_target* t, VkImage image)
{
  u32 i;

  for (i = 0; i < t->attViews;)
  {
    if (t->attView[i].img != image)
    {
      i++;
      continue;
    }
    fb_gone(t, t->attView[i].view);
    t->vkDestroyImageView(t->dev, t->attView[i].view, NULL);
    t->attView[i] = t->attView[--t->attViews];
  }
}

static u32 g_viewsGone; // moves when a texture's view is destroyed: what a kept descriptor set names may be gone

// No room for one more draw in this frame slot: out of constant copies, or of descriptor sets.
static int slot_full(const struct vk_target* t)
{
  return t->constUsed >= VK_TARGET_DRAW_SLOTS || t->slot[t->cur].setsUsed >= VK_TARGET_DRAW_SLOTS;
}

// Cleans up resources associated with a given image by calling platform-specific and internal cleanup routines.
static void view_gone(void* ctx, VkImage image)
{
  struct vk_target* t = ctx;
  u32 i;

  vk_rtx_image_gone(image);
  attach_views_gone(t, image);
  for (i = 0; i < g_viewCount; i++)
  {
    struct view_ent* e = &g_views[i];
    u32* link;

    if (!e->obj || e->img != image)
    {
      continue;
    }
    for (link = &g_viewBucket[view_bucket(e->obj)]; *link; link = &g_views[*link - 1u].next)
    {
      if (*link == i + 1u)
      {
        *link = e->next;
        break;
      }
    }
    if (e->view)
    {
      g_viewsGone++; // a new view may get the same handle: no set written before this one may be found again
      t->vkDestroyImageView(t->dev, e->view, NULL);
    }
    memset(e, 0, sizeof(*e));
    e->next = g_viewFree;
    g_viewFree = i + 1u;
  }
}

// Free what the engine released in submissions the GPU has finished. Called with no command buffer
// open, so with nothing pending everything on the list may go.
static void retire(struct vk_target* t)
{
  u64 done = t->serial + 1u;
  u32 i;

  for (i = 0; i < VK_TARGET_FRAMES; i++)
  {
    if (t->slot[i].pending && t->slot[i].serial <= done)
    {
      done = t->slot[i].serial - 1u;
    }
  }
  vk_res_collect(t->res, done, view_gone, t);
}

// Prepares a command buffer for rendering by allocating, resetting, and beginning recording, which is needed to
// ensure rendering commands are ready for execution.
static int ensure_cmd(struct vk_target* t, char* why, size_t whySize)
{
  struct frame_slot* f;
  VkCommandBufferAllocateInfo ai;
  VkCommandBufferBeginInfo bi;

  if (t->cmdOpen)
  {
    return 1;
  }
  if (why && whySize)
  {
    why[0] = 0;
  }
  if (!t->pool)
  {
    VkCommandPoolCreateInfo pi;

    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = t->queueFamily;
    if (t->vkCreateCommandPool(t->dev, &pi, NULL, &t->pool) != VK_SUCCESS)
    {
      refuse("vkCreateCommandPool failed");
      if (why && whySize)
      {
        snprintf(why, whySize, "vkCreateCommandPool failed");
      }
      return 0;
    }
  }
  // IW4x-32: the next slot, once the GPU is done with it. This is the only place a frame waits.
  t->cur = (t->cur + 1u) % VK_TARGET_FRAMES;
  f = &t->slot[t->cur];
  if (!slot_done(t, f))
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "the frame before did not finish");
    }
    return 0;
  }
  retire(t);
  t->cmd = f->cmd;
  if (!t->cmd)
  {
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = t->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    if (t->vkAllocateCommandBuffers(t->dev, &ai, &t->cmd) != VK_SUCCESS)
    {
      refuse("vkAllocateCommandBuffers failed");
      t->cmd = VK_NULL_HANDLE;
      if (why && whySize)
      {
        snprintf(why, whySize, "vkAllocateCommandBuffers failed");
      }
      return 0;
    }
    f->cmd = t->cmd;
  }
  else if (t->vkResetCommandBuffer(t->cmd, 0) != VK_SUCCESS)
  {
    refuse("vkResetCommandBuffer failed");
    if (why && whySize)
    {
      snprintf(why, whySize, "vkResetCommandBuffer failed");
    }
    return 0;
  }
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (t->vkBeginCommandBuffer(t->cmd, &bi) != VK_SUCCESS)
  {
    refuse("vkBeginCommandBuffer failed");
    if (why && whySize)
    {
      snprintf(why, whySize, "vkBeginCommandBuffer failed");
    }
    return 0;
  }
  t->cmdOpen = 1;
  // The slot's sets, constant copies and staging bytes are free again: the GPU is done with them.
  t->constUsed = 0u;
  t->constCopies[0] = t->constCopies[1] = 0u;
  t->sameSet = VK_NULL_HANDLE;
  if (f->setsGone != g_viewsGone || f->setsUsed > VK_TARGET_DRAW_SLOTS / 2u)
  {
    f->setsGone = g_viewsGone;
    f->setsUsed = 0u;
    memset(f->setBucket, 0, sizeof(f->setBucket));
  }
  f->upUsed = 0u;
  if (t->occCount && !f->occ)
  {
    VkQueryPoolCreateInfo qi;

    memset(&qi, 0, sizeof(qi));
    qi.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    qi.queryType = VK_QUERY_TYPE_OCCLUSION;
    qi.queryCount = VK_TARGET_OCC_DRAWS;
    if (t->vkCreateQueryPool(t->dev, &qi, NULL, &f->occ) != VK_SUCCESS)
    {
      f->occ = VK_NULL_HANDLE;
    }
  }
  if (f->occ)
  {
    t->vkCmdResetQueryPool(t->cmd, f->occ, 0, VK_TARGET_OCC_DRAWS);
  }
  forget_bound(t);
  return 1;
}

// End the command buffer (closing a pass the engine never closed) and run it. IW4x-32: `wait` is for
// whoever reads the result on the CPU. A frame on its way to the window does not wait: the queue keeps
// the order, and the slot's fence says when what it used may be written again.
static int submit_now(struct vk_target* t, int wait, char* why, size_t whySize)
{
  struct frame_slot* f = &t->slot[t->cur];
  VkSubmitInfo si;
  VkResult r;

  if (why && whySize)
  {
    why[0] = 0;
  }
  if (!t->cmdOpen)
  {
    return !wait || all_done(t);
  }
  // IW4x-32 (task 1075): the engine's dynamic-buffer uploads sit in the resource layer's upload
  // batch, and this queue has to run those copies BEFORE this command buffer's draws read the
  // bytes - flush first. Lock order as everywhere else here: the target lock outside, the
  // resource lock inside. A flush that fails names itself; the frame goes on with what the device
  // really holds, which is what a failed submission meant before this batch existed too.
  if (t->res)
  {
    char upWhy[160];

    upWhy[0] = 0;
    if (!vk_res_flush_uploads(t->res, upWhy, sizeof(upWhy)))
    {
      refuse("the upload batch refused to go: %s", upWhy[0] ? upWhy : "no reason");
    }
  }
  if (t->inPass)
  {
    t->vkCmdEndRenderPass(t->cmd);
    t->inPass = 0;
  }
  if (t->vkEndCommandBuffer(t->cmd) != VK_SUCCESS)
  {
    t->cmdOpen = 0;
    t->c.badSubmits++;
    refuse("vkEndCommandBuffer refused the frame's command buffer");
    if (why && whySize)
    {
      snprintf(why, whySize, "vkEndCommandBuffer failed");
    }
    return 0;
  }
  t->cmdOpen = 0;
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &t->cmd;
  if (!make_fence(t, &f->fence))
  {
    t->c.badSubmits++;
    if (why && whySize)
    {
      snprintf(why, whySize, "no fence for the frame");
    }
    return 0;
  }
  vk_res_queue_lock();
  r = t->vkQueueSubmit(t->queue, 1, &si, f->fence);
  vk_res_queue_unlock();
  t->c.submits++;
  if (r != VK_SUCCESS)
  {
    t->c.badSubmits++;
    note_lost(r);
    refuse("vkQueueSubmit answered %d", (int)r);
    if (why && whySize)
    {
      snprintf(why, whySize, "vkQueueSubmit answered %d", (int)r);
    }
    return 0;
  }
  f->pending = 1;
  f->serial = ++t->serial;
  vk_res_open_serial(t->res, t->serial + 1u);
  if (wait && !all_done(t))
  {
    t->c.badSubmits++;
    if (why && whySize)
    {
      snprintf(why, whySize, "the frame did not finish");
    }
    return 0;
  }
  return 1;
}

// ---- the target ----
static int make_image(struct vk_target* t, u32 w, u32 h, VkImage* img, VkDeviceMemory* mem,
                      VkImageView* view, VkFormat format, VkImageUsageFlags usage)
{
  VkImageCreateInfo ii;
  VkImageViewCreateInfo vi;
  VkImageFormatListCreateInfo formats;
  VkFormat pair[2];
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;
  u32 type = 0;

  *img = VK_NULL_HANDLE;
  *mem = VK_NULL_HANDLE;
  *view = VK_NULL_HANDLE;
  memset(&ii, 0, sizeof(ii));
  ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = format;
  ii.extent.width = w;
  ii.extent.height = h;
  ii.extent.depth = 1u;
  ii.mipLevels = 1u;
  ii.arrayLayers = 1u;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = usage;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  vk_res_allow_srgb(t->res, &ii, &formats, pair);
  if (t->vkCreateImage(t->dev, &ii, NULL, img) != VK_SUCCESS)
  {
    refuse("vkCreateImage %ux%u format %d usage 0x%x failed", w, h, (int)format,
           (unsigned)usage);
    return 0;
  }
  t->vkGetImageMemoryRequirements(t->dev, *img, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  if (!vk_res_pick_memory(t->res, &req, 0u, &type))
  {
    refuse("the device offers no memory type for a %ux%u target image (%llu byte(s))", w, h,
           (unsigned long long)req.size);
    t->vkDestroyImage(t->dev, *img, NULL);
    *img = VK_NULL_HANDLE;
    return 0;
  }
  mai.memoryTypeIndex = type;
  if (t->vkAllocateMemory(t->dev, &mai, NULL, mem) != VK_SUCCESS ||
      t->vkBindImageMemory(t->dev, *img, *mem, 0) != VK_SUCCESS)
  {
    refuse("the device has no memory for a %ux%u target image (%llu byte(s))", w, h,
           (unsigned long long)req.size);
    if (*mem)
    {
      t->vkFreeMemory(t->dev, *mem, NULL);
      *mem = VK_NULL_HANDLE;
    }
    t->vkDestroyImage(t->dev, *img, NULL);
    *img = VK_NULL_HANDLE;
    return 0;
  }
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = *img;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange.aspectMask = aspect_of_format(format);
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  if (t->vkCreateImageView(t->dev, &vi, NULL, view) != VK_SUCCESS)
  {
    refuse("vkCreateImageView of a %ux%u target failed", w, h);
    return 0;
  }
  return 1;
}

// An image of the frame's own size.
static int make_attachment(struct vk_target* t, VkImage* img, VkDeviceMemory* mem,
                           VkImageView* view, VkFormat format, VkImageUsageFlags usage)
{
  return make_image(t, t->w, t->h, img, mem, view, format, usage);
}

// The stand-ins: a 1x1 white image (a texture the state names but the loader has no VkImage for) and
// a zeroed buffer (a stream the pipeline names that no SetStreamSource fed). Both are real objects,
// so a frame keeps the SHAPE of what the engine drew and the counters say how often this happened -
// the difference between "an effect is missing" and "the renderer is blind".
static int make_stand_ins(struct vk_target* t)
{
  static const u32 white[4] = {0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu};
  VkImageCreateInfo ii;
  VkImageViewCreateInfo vi;
  VkImageSubresourceLayers sub;
  VkBufferImageCopy copy;
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;
  VkSamplerCreateInfo si;
  u32 type = 0;

  if (!make_host_buffer(t, &t->dummy, &t->dummyMem, NULL, 256u, "the unfed-stream buffer"))
  {
    return 0;
  }
  if (!make_host_buffer(t, &t->stage, &t->stageMem, &t->stageMap, t->w * t->h * 4u,
                        "the frame read-back"))
  {
    return 0;
  }
  t->stageBytes = t->w * t->h * 4u;

  memset(&ii, 0, sizeof(ii));
  ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = VK_FORMAT_B8G8R8A8_UNORM;
  ii.extent.width = 1u;
  ii.extent.height = 1u;
  ii.extent.depth = 1u;
  ii.mipLevels = 1u;
  ii.arrayLayers = 1u;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (t->vkCreateImage(t->dev, &ii, NULL, &t->whiteImg) != VK_SUCCESS)
  {
    refuse("vkCreateImage of the 1x1 white stand-in failed");
    return 0;
  }
  t->vkGetImageMemoryRequirements(t->dev, t->whiteImg, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  if (!vk_res_pick_memory(t->res, &req, 0u, &type))
  {
    refuse("no memory type for the 1x1 white stand-in");
    return 0;
  }
  mai.memoryTypeIndex = type;
  if (t->vkAllocateMemory(t->dev, &mai, NULL, &t->whiteMem) != VK_SUCCESS ||
      t->vkBindImageMemory(t->dev, t->whiteImg, t->whiteMem, 0) != VK_SUCCESS)
  {
    refuse("no device memory for the 1x1 white stand-in");
    return 0;
  }
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = t->whiteImg;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = VK_FORMAT_B8G8R8A8_UNORM;
  vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  if (t->vkCreateImageView(t->dev, &vi, NULL, &t->whiteView) != VK_SUCCESS)
  {
    refuse("vkCreateImageView of the 1x1 white stand-in failed");
    return 0;
  }
  // Filled with a buffer -> image copy: a white pixel the driver wrote, never a host write straight
  // into an optimal-tiled image.
  if (!ensure_cmd(t, NULL, 0))
  {
    return 0;
  }
  memcpy(t->stageMap, white, sizeof(white));
  flush_range(t, t->stageMem, 0, sizeof(white));
  memset(&sub, 0, sizeof(sub));
  sub.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  sub.layerCount = 1;
  memset(&copy, 0, sizeof(copy));
  copy.imageSubresource = sub;
  copy.imageExtent.width = 1u;
  copy.imageExtent.height = 1u;
  copy.imageExtent.depth = 1u;
  barrier_image(t, t->whiteImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  t->vkCmdCopyBufferToImage(t->cmd, t->stage, t->whiteImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                            &copy);
  barrier_image(t, t->whiteImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  if (!submit_now(t, 1, NULL, 0)) // waited: the read-back writes the same staging bytes
  {
    refuse("the 1x1 white stand-in could not be filled");
    return 0;
  }
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  si.magFilter = VK_FILTER_NEAREST;
  si.minFilter = VK_FILTER_NEAREST;
  si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  si.maxLod = 1000.0f;
  if (t->vkCreateSampler(t->dev, &si, NULL, &t->whiteSampler) != VK_SUCCESS)
  {
    refuse("vkCreateSampler of the default sampler failed");
    return 0;
  }
  return 1;
}

// Releases all Vulkan resources associated with a target structure to prevent leaks.
static void free_target(struct vk_target* t)
{
  g_viewsGone++;
  // IW4x-32: the frames on the queue still draw into these images
  if (t->serial)
  {
    (void)all_done(t);
    vk_res_queue_idle(t->res);
  }
  fsr1_drop(t);
  window_drop(t);
  wounds_drop();
  scenefx_drop();
  postfx_drop(); // its sets point at the colour that goes below
  fb_gone(t, VK_NULL_HANDLE); // the ones made with the attachments that go below
  if (t->fb)
  {
    t->vkDestroyFramebuffer(t->dev, t->fb, NULL);
    t->fb = VK_NULL_HANDLE;
  }
  if (t->colorView)
  {
    t->vkDestroyImageView(t->dev, t->colorView, NULL);
    t->colorView = VK_NULL_HANDLE;
  }
  if (t->depthView)
  {
    t->vkDestroyImageView(t->dev, t->depthView, NULL);
    t->depthView = VK_NULL_HANDLE;
  }
  if (t->colorImg)
  {
    attach_views_gone(t, t->colorImg);
    t->vkDestroyImage(t->dev, t->colorImg, NULL);
    t->colorImg = VK_NULL_HANDLE;
  }
  if (t->colorMem)
  {
    t->vkFreeMemory(t->dev, t->colorMem, NULL);
    t->colorMem = VK_NULL_HANDLE;
  }
  if (t->depthImg)
  {
    t->vkDestroyImage(t->dev, t->depthImg, NULL);
    t->depthImg = VK_NULL_HANDLE;
  }
  if (t->depthMem)
  {
    t->vkFreeMemory(t->dev, t->depthMem, NULL);
    t->depthMem = VK_NULL_HANDLE;
  }
  // A command buffer still open recorded against attachments that are gone: it is never submitted, and
  // its slot is reset when its turn comes round.
  t->cmd = VK_NULL_HANDLE;
  t->cmdOpen = 0;
  t->inPass = 0;
  t->constUsed = 0;
  t->attachmentsSettled = 0;
  t->depthSeen = 0;
}

static int settle_attachments(struct vk_target* t);
static void default_state(struct vk_target* t);

// The pool's sets, ALL taken once when the pool is made, each frame slot its own: a frame's whole
// bookkeeping is a counter, and a set is only written again when the GPU has finished its slot.
static int alloc_sets(struct vk_target* t)
{
  static VkDescriptorSetLayout each[VK_TARGET_DRAW_SLOTS]; // under g_lock, and too big for a stack
  VkDescriptorSetLayout layout = vk_draw_set_layout();
  VkDescriptorSetAllocateInfo ai;
  u32 i;

  if (!layout)
  {
    refuse("the pipeline layer named no descriptor set layout");
    return 0;
  }
  for (i = 0; i < VK_TARGET_DRAW_SLOTS; i++)
  {
    each[i] = layout;
  }
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  ai.descriptorPool = t->descPool;
  ai.descriptorSetCount = VK_TARGET_DRAW_SLOTS;
  ai.pSetLayouts = each;
  for (i = 0; i < VK_TARGET_FRAMES; i++)
  {
    if (t->vkAllocateDescriptorSets(t->dev, &ai, t->slot[i].sets) != VK_SUCCESS)
    {
      refuse("vkAllocateDescriptorSets of %u set(s) failed", VK_TARGET_DRAW_SLOTS);
      return 0;
    }
  }
  return 1;
}

// Initializes and sets up all necessary resources for a rendering target, which is needed to allow rendering
// operations to proceed.
int vk_target_open(u32 width, u32 height, char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  VkFramebufferCreateInfo fi;
  VkImageView att[2];

  if (why && whySize)
  {
    why[0] = 0;
  }
  pthread_mutex_lock(&g_lock);
  if (!width || !height)
  {
    t->c.openRefused++;
    refuse("an extent of %ux%u is not a target", width, height);
    set_why(t, "the device was created with no extent");
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (t->ready && t->w == width && t->h == height)
  {
    pthread_mutex_unlock(&g_lock);
    return 1;
  }
  if (!t->tried)
  {
    struct vk_res* res;

    t->tried = 1;
    res = vk_res_get();
    if (!res)
    {
      set_why(t, "the resource layer has no device: %s", vk_res_why());
      t->c.openRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    // The pass, the depth format and the descriptor layout are 5.1c's: the pipelines were built
    // against them, so a framebuffer or a set that does not name the very same objects cannot hold
    // those pipelines.
    if (!vk_draw_device_ready())
    {
      set_why(t, "the pipeline layer has no render pass: %s", vk_draw_why());
      t->c.openRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    t->pass = vk_draw_render_pass();
    t->depthFormat = vk_draw_depth_format();
    t->colorFormat = VK_FORMAT_B8G8R8A8_UNORM;
    if (!t->pass || !t->depthFormat)
    {
      set_why(t, "the pipeline layer named no render pass or no depth format");
      t->c.openRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    if (!resolve_commands(t, res))
    {
      t->c.openRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
  }
  if (t->ready)
  {
    t->c.resizes++;
  }
  free_target(t);
  t->w = width;
  t->h = height;
  t->c.opens++;
  t->constUsed = 0u; // a new extent starts the draw slots again
  g_viewsGone++;

  if (!t->stage && !make_stand_ins(t))
  {
    set_why(t, "%s", t->why[0] ? t->why : "the stand-in objects could not be made");
    t->c.openRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  g_wounds.depthRead = iw4x32_wounds_depth_ok(vk_res_instance_proc_addr(t->res), vk_res_instance_handle(t->res),
                                              vk_res_physical_handle(t->res), t->depthFormat);
  if (!make_attachment(t, &t->colorImg, &t->colorMem, &t->colorView, t->colorFormat,
                       VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                           VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) ||
      !make_attachment(t, &t->depthImg, &t->depthMem, &t->depthView, t->depthFormat,
                       VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
                           (g_wounds.depthRead ? VK_IMAGE_USAGE_SAMPLED_BIT : 0u)))
  {
    set_why(t, "%s", t->why[0] ? t->why : "the target images could not be made");
    t->c.openRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  att[0] = t->colorView;
  att[1] = t->depthView;
  memset(&fi, 0, sizeof(fi));
  fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fi.renderPass = t->pass;
  fi.attachmentCount = 2;
  fi.pAttachments = att;
  fi.width = width;
  fi.height = height;
  fi.layers = 1;
  if (t->vkCreateFramebuffer(t->dev, &fi, NULL, &t->fb) != VK_SUCCESS)
  {
    refuse("vkCreateFramebuffer at %ux%u failed", width, height);
    set_why(t, "no framebuffer at %ux%u", width, height);
    t->c.openRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  // One slot of each block PER DRAW slot: the constants of draw i live at i * VK_TARGET_CONST_BYTES,
  // so the draws of a frame that changed the constants between them each read their own pair.
  if (!t->constBuf[0] &&
      (!make_host_buffer(t, &t->constBuf[0], &t->constMem[0], &t->constMap[0],
                         VK_TARGET_FRAMES * VK_TARGET_DRAW_SLOTS * VK_TARGET_CONST_BYTES, "the VS constants") ||
       !make_host_buffer(t, &t->constBuf[1], &t->constMem[1], &t->constMap[1],
                         VK_TARGET_FRAMES * VK_TARGET_DRAW_SLOTS * VK_TARGET_CONST_BYTES, "the PS constants")))
  {
    set_why(t, "%s", t->why[0] ? t->why : "no uniform buffer for the shader constants");
    t->c.openRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!t->descPool)
  {
    VkDescriptorPoolSize sizes[2];
    VkDescriptorPoolCreateInfo pi;

    memset(sizes, 0, sizeof(sizes));
    sizes[0].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sizes[0].descriptorCount = VK_SPIRV_BINDINGS * VK_TARGET_DRAW_SLOTS * VK_TARGET_FRAMES;
    sizes[1].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    sizes[1].descriptorCount = 2u * VK_TARGET_DRAW_SLOTS * VK_TARGET_FRAMES;
    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    pi.maxSets = VK_TARGET_DRAW_SLOTS * VK_TARGET_FRAMES; // at worst one per draw - see write_set()
    pi.poolSizeCount = 2;
    pi.pPoolSizes = sizes;
    if (t->vkCreateDescriptorPool(t->dev, &pi, NULL, &t->descPool) != VK_SUCCESS)
    {
      refuse("vkCreateDescriptorPool failed");
      set_why(t, "no descriptor pool");
      t->c.openRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    // All of them taken once, here: a frame then never allocates from the pool while its command
    // buffer is open, and the pool reset of a submission only has to mark them free again.
    if (!alloc_sets(t))
    {
      set_why(t, "%s", t->why[0] ? t->why : "no descriptor sets for the draw slots");
      t->c.openRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
  }
  // The engine never calls SetViewport or SetScissorRect in a menu run (the census of
  // n17948509321331954 counts neither), and D3D9's default is the whole back buffer: that is the
  // state a pass of this layer starts in.
  t->vpNamed = 0;
  t->scNamed = 0;
  memset(&t->rt, 0, sizeof(t->rt)); // a new back buffer is what a device draws into
  memset(&t->ds, 0, sizeof(t->ds));
  t->depthOnly = 0;
  t->rt.w = t->ds.w = t->w; // both are the main images until the engine binds its own
  t->rt.h = t->ds.h = t->h;
  t->tw = t->w;
  t->th = t->h;
  default_state(t);
  t->ready = 1;
  t->why[0] = 0;
  printf("vkdev target ready %ux%u: color %d, depth %d, render pass and set layout shared with "
         "5.1c, staging %u byte(s), constants %u byte(s) x%u slot(s) x%u frame(s) in flight\n",
         width, height, (int)t->colorFormat, (int)t->depthFormat, t->stageBytes,
         VK_TARGET_CONST_BYTES, VK_TARGET_DRAW_SLOTS, VK_TARGET_FRAMES);
  fflush(stdout);
  pthread_mutex_unlock(&g_lock);
  return 1;
}

// Initializes the viewport and scissor rectangle parameters for a given target structure.
static void default_state(struct vk_target* t)
{
  t->vp.x = 0.0f;
  t->vp.y = 0.0f;
  t->vp.width = (float)t->tw;
  t->vp.height = (float)t->th;
  t->vp.minDepth = 0.0f;
  t->vp.maxDepth = 1.0f;
  t->sc.offset.x = 0;
  t->sc.offset.y = 0;
  t->sc.extent.width = t->tw;
  t->sc.extent.height = t->th;
}

// The pass's attachments have to BE in the layout the pass names before it begins: the pass 5.1c
// built says COLOR_ATTACHMENT_OPTIMAL and DEPTH_STENCIL_ATTACHMENT_OPTIMAL for both their initial and
// their final layout, and an image that has never been touched is UNDEFINED. One barrier each, once,
// and no pass ever has to transition them again.
static int settle_attachments(struct vk_target* t)
{
  if (t->attachmentsSettled)
  {
    return 1;
  }
  if (!ensure_cmd(t, NULL, 0))
  {
    return 0;
  }
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  barrier_image(t, t->depthImg, aspect_of_format(t->depthFormat), VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
  if (!submit_now(t, 0, NULL, 0))
  {
    return 0;
  }
  t->attachmentsSettled = 1;
  return 1;
}

// Returns the scissor rectangle, using the target's stored scissor if active, otherwise returning the full target
// dimensions.
static VkRect2D scissor_now(const struct vk_target* t)
{
  VkRect2D all;

  if (t->scOn)
  {
    return t->sc;
  }
  all.offset.x = all.offset.y = 0;
  all.extent.width = t->tw;
  all.extent.height = t->th;
  return all;
}

// IW4x-32: the viewport as Vulkan wants it. Direct3D 9 has the centre of a pixel on its whole number, Vulkan half a
// pixel further on, and the game's full-screen draws are made for the first: without the shift each of them read
// between four texels, and the whole scene came out softer than Direct3D 9's and up to a pixel away from it. The
// 1/128 keeps an edge that lies on a pixel's centre on the side Direct3D 9 gives it.
static VkViewport shifted_viewport(const struct vk_target* t)
{
  VkViewport vp = t->vp;

  vp.x += 0.5f - 1.0f / 128.0f;
  vp.y += 0.5f - 1.0f / 128.0f;
  return vp;
}

// Sets the viewport and scissor rectangles for the current rendering command.
static void push_viewport_scissor(struct vk_target* t)
{
  const VkRect2D sc = scissor_now(t);
  const VkViewport vp = shifted_viewport(t);

  t->vkCmdSetViewport(t->cmd, 0, 1, &vp);
  t->vkCmdSetScissor(t->cmd, 0, 1, &sc);
}

// Updates the scissor test state on the target, pushing the viewport scissor if the state changes and the target is
// in a render pass.
static void scissor_test(struct vk_target* t, int on)
{
  if (t->scOn != on)
  {
    t->scOn = on;
    if (t->inPass)
    {
      push_viewport_scissor(t);
    }
  }
}

// ---- the engine's own targets (IW4x-32) ----
// 0 for the main image, so a pipeline built before any SetRenderTarget is the same one after it
static VkFormat attach_format(const struct attach* a)
{
  return a->kind == VK_TARGET_MAIN ? (VkFormat)0 : a->kind == VK_TARGET_NONE ? VK_DRAW_FORMAT_NONE : a->format;
}

// What the pipelines and the pass have for a colour target
static VkFormat color_format(const struct vk_target* t)
{
  return t->depthOnly ? VK_DRAW_FORMAT_NONE : attach_format(&t->rt);
}

// The colour format of the pass: the target's own, or its sRGB twin while the engine asks for that
static VkFormat pass_color(const struct vk_target* t)
{
  const VkFormat twin = !t->srgb || t->depthOnly || t->rt.kind == VK_TARGET_NONE ? (VkFormat)0
                        : vk_res_srgb_twin(t->rt.kind == VK_TARGET_MAIN ? t->colorFormat : t->rt.format);

  return twin ? twin : color_format(t);
}

// The image in the layout the pass names. One nothing was ever drawn into is cleared first: what it
// holds is whatever that memory held before.
static void attach_ready(struct vk_target* t, struct attach* a, int depth)
{
  VkImageLayout want = depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL
                             : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  VkImageAspectFlags aspects;

  if (a->kind != VK_TARGET_SURFACE || a->slot->layout == want)
  {
    return;
  }
  aspects = aspect_of_format(a->format);
  if (a->slot->layout == VK_IMAGE_LAYOUT_UNDEFINED)
  {
    VkImageSubresourceRange all;

    memset(&all, 0, sizeof(all));
    all.aspectMask = aspects;
    all.levelCount = VK_REMAINING_MIP_LEVELS;
    all.layerCount = VK_REMAINING_ARRAY_LAYERS;
    barrier_image(t, a->img, aspects, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (depth)
    {
      VkClearDepthStencilValue far1 = {1.0f, 0u};

      t->vkCmdClearDepthStencilImage(t->cmd, a->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &far1, 1, &all);
    }
    else
    {
      VkClearColorValue none;

      memset(&none, 0, sizeof(none));
      t->vkCmdClearColorImage(t->cmd, a->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &none, 1, &all);
    }
    barrier_image(t, a->img, aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, want);
  }
  else
  {
    barrier_image(t, a->img, aspects, a->slot->layout, want);
  }
  vk_res_note_layout(t->res, a->slot, want);
}

// Creates or retrieves a VkImageView for a specified render target attachment view.
static VkImageView attach_view(struct vk_target* t, const struct attach* a, VkImageView mainView, VkFormat format)
{
  VkImage img = a->kind == VK_TARGET_MAIN ? t->colorImg : a->img;
  VkImageViewCreateInfo vi;
  VkImageView view = VK_NULL_HANDLE;
  u32 i;

  if (a->kind == VK_TARGET_NONE || (a->kind == VK_TARGET_MAIN && !format))
  {
    return a->kind == VK_TARGET_MAIN ? mainView : VK_NULL_HANDLE;
  }
  for (i = 0; i < t->attViews; i++)
  {
    if (t->attView[i].img == img && t->attView[i].level == a->level && t->attView[i].layer == a->layer &&
        t->attView[i].format == format)
    {
      return t->attView[i].view;
    }
  }
  if (t->attViews >= VK_TARGET_ATT_VIEWS)
  {
    refuse("more than %u render target views", VK_TARGET_ATT_VIEWS);
    return VK_NULL_HANDLE;
  }
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = img;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange.aspectMask = aspect_of_format(format);
  vi.subresourceRange.baseMipLevel = a->level;
  vi.subresourceRange.levelCount = 1u;
  vi.subresourceRange.baseArrayLayer = a->layer;
  vi.subresourceRange.layerCount = 1u;
  if (t->vkCreateImageView(t->dev, &vi, NULL, &view) != VK_SUCCESS)
  {
    refuse("vkCreateImageView of a %ux%u render target (format %d) failed", a->w, a->h, (int)format);
    return VK_NULL_HANDLE;
  }
  t->attView[t->attViews].img = img;
  t->attView[t->attViews].format = format;
  t->attView[t->attViews].level = a->level;
  t->attView[t->attViews].layer = a->layer;
  t->attView[t->attViews++].view = view;
  return view;
}

// Creates or retrieves a VkFramebuffer for a given render pass and target configuration.
static VkFramebuffer attach_fb(struct vk_target* t, VkRenderPass pass)
{
  VkFramebufferCreateInfo fi;
  VkImageView views[2], color, depth;
  u32 i, n = 0;

  if (!pass_color(t) && t->ds.kind == VK_TARGET_MAIN)
  {
    return t->fb;
  }
  color = t->depthOnly ? VK_NULL_HANDLE : attach_view(t, &t->rt, t->colorView, pass_color(t));
  depth = attach_view(t, &t->ds, t->depthView, attach_format(&t->ds));
  if (!pass || (color_format(t) != VK_DRAW_FORMAT_NONE && !color) || (t->ds.kind != VK_TARGET_NONE && !depth) ||
      (!color && !depth))
  {
    return VK_NULL_HANDLE;
  }
  for (i = 0; i < t->attFbs; i++)
  {
    if (t->attFb[i].color == color && t->attFb[i].depth == depth)
    {
      return t->attFb[i].fb;
    }
  }
  if (t->attFbs >= VK_TARGET_FBS)
  {
    refuse("more than %u pairs of render targets", VK_TARGET_FBS);
    return VK_NULL_HANDLE;
  }
  if (color)
  {
    views[n++] = color;
  }
  if (depth)
  {
    views[n++] = depth;
  }
  memset(&fi, 0, sizeof(fi));
  fi.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
  fi.renderPass = pass;
  fi.attachmentCount = n;
  fi.pAttachments = views;
  fi.width = t->tw;
  fi.height = t->th;
  fi.layers = 1u;
  if (t->vkCreateFramebuffer(t->dev, &fi, NULL, &t->attFb[t->attFbs].fb) != VK_SUCCESS)
  {
    refuse("vkCreateFramebuffer of %ux%u (color %d, depth %d) failed", t->tw, t->th, (int)pass_color(t),
           (int)attach_format(&t->ds));
    return VK_NULL_HANDLE;
  }
  t->attFb[t->attFbs].color = color;
  t->attFb[t->attFbs].depth = depth;
  printf("vkdev target pair %u: %ux%u color %d (%s) depth %d (%s)\n", t->attFbs, t->tw, t->th,
         (int)pass_color(t),
         color_format(t) == VK_DRAW_FORMAT_NONE ? "none" : t->rt.kind == VK_TARGET_MAIN ? "main" : "own",
         (int)attach_format(&t->ds), t->ds.kind == VK_TARGET_MAIN ? "main" : t->ds.kind == VK_TARGET_NONE ? "none" : "own");
  return t->attFb[t->attFbs++].fb;
}

// Ends a render pass if the target is currently inside one, which is needed to correctly manage render pass state.
static void break_pass(struct vk_target* t)
{
  if (t->inPass)
  {
    t->vkCmdEndRenderPass(t->cmd);
    t->inPass = 0;
  }
}

// The view is the pass's own, so the pass ends where the state changes; what was drawn stays.
static void write_srgb(struct vk_target* t, int on)
{
  if (t->srgb != on)
  {
    const VkFormat was = pass_color(t);

    t->srgb = on;
    if (pass_color(t) != was)
    {
      break_pass(t);
      t->cost.srgbTurns++;
    }
  }
}

// IW4x-32: the open command buffer uses bytes [lo, hi) of this buffer.
static void note_used(struct vk_target* t, struct vk_res_slot* s, u64 lo, u64 hi)
{
  u32 i;

  if (s->drawnSerial != t->serial + 1u)
  {
    s->drawnSerial = t->serial + 1u;
    s->readN = 0;
  }
  // One nobody has written for a long time (the map's own geometry) is not worth the bookkeeping.
  if (hi > s->bytes || lo >= hi || s->wroteSerial + 512u < s->drawnSerial)
  {
    lo = 0;
    hi = s->bytes;
  }
  for (i = s->readN; i-- > 0u;)
  {
    if (lo <= s->read[i].hi && hi >= s->read[i].lo)
    {
      break;
    }
  }
  if (i >= s->readN && s->readN < VK_RES_READS)
  {
    i = s->readN++;
    s->read[i].lo = (u32)lo;
    s->read[i].hi = (u32)hi;
    return;
  }
  i = i < s->readN ? i : VK_RES_READS - 1u; // no room for another range: the last one grows over the gap
  s->read[i].lo = lo < s->read[i].lo ? (u32)lo : s->read[i].lo;
  s->read[i].hi = hi > s->read[i].hi ? (u32)hi : s->read[i].hi;
}

// IW4x-32: a buffer write in the middle of a frame. The upload batch runs BEFORE the draws recorded so
// far, so a write over bytes those draws read has to go between them instead: with every write in the
// batch, the last one won and text already drawn came out as the text written over it. 1 = it is
// recorded here; 0 = nothing recorded reads these bytes, the batch may have it.
// What counts is what the draws READ: an Unlock uploads only the bytes that changed, so two writes of
// one quad can miss each other, and the second one moved a corner of the quad already drawn.
int vk_target_buffer_write(struct vk_res_slot* slot, u32 offset, u32 len, const void* bits)
{
  struct vk_target* t = &g_t;
  static u32 ordered;
  VkMemoryBarrier b;
  u64 open;
  u32 at, end, i;
  int inOrder = 0;

  pthread_mutex_lock(&g_lock);
  open = t->serial + 1u;
  for (i = 0; t->ready && t->cmdOpen && slot->drawnSerial == open && i < slot->readN; i++)
  {
    inOrder |= offset < slot->read[i].hi && offset + len > slot->read[i].lo;
  }
  slot->wroteSerial = open;
  at = offset & ~3u; // vkCmdUpdateBuffer writes whole words
  end = (offset + len + 3u) & ~3u;
  if (!inOrder || end > slot->bytes)
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  note_used(t, slot, at, end); // a later write of these bytes has to come after this one
  break_pass(t);
  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  t->vkCmdPipelineBarrier(t->cmd, VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, NULL, 0, NULL);
  while (at < end)
  {
    u32 n = end - at < 65536u ? end - at : 65536u; // its limit

    t->vkCmdUpdateBuffer(t->cmd, slot->buffer, at, n, (const char*)bits + at);
    at += n;
  }
  b.dstAccessMask = VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
  t->vkCmdPipelineBarrier(t->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0,
                          NULL, 0, NULL);
  if (ordered++ < 4u || ordered % 10000u == 0u)
  {
    printf("vkdev buffer write %u between two draws: %u byte(s) at %u\n", ordered, len, offset);
  }
  pthread_mutex_unlock(&g_lock);
  return 1;
}

// Updates the target's attachment structure based on the provided depth and render target information.
static void bind_locked(struct vk_target* t, int depth, int kind, struct vk_res_slot* slot, u32 level, u32 layer)
{
  struct attach* a = depth ? &t->ds : &t->rt;
  struct attach n;

  memset(&n, 0, sizeof(n));
  n.kind = kind;
  if (kind == VK_TARGET_SURFACE)
  {
    n.slot = slot;
    n.img = slot->image;
    n.format = slot->vkformat;
    n.level = level;
    n.layer = layer;
    n.w = slot->w >> level ? slot->w >> level : 1u;
    n.h = slot->h >> level ? slot->h >> level : 1u;
  }
  else if (kind == VK_TARGET_MAIN)
  {
    n.w = t->w;
    n.h = t->h;
  }
  if (a->kind != n.kind || a->img != n.img || a->level != level || a->layer != layer)
  {
    break_pass(t);
  }
  *a = n;
  // D3D9 lets the depth surface be the bigger one; a framebuffer is what both of them cover.
  // Except a shadow map's: the engine leaves the screen bound beside it and writes no colour. Its two maps
  // lie one above the other, 2048 rows, and the far one was cut off at the screen's 1080.
  t->depthOnly = t->ds.kind == VK_TARGET_SURFACE && (t->ds.w > t->rt.w || t->ds.h > t->rt.h);
  t->tw = color_format(t) == VK_DRAW_FORMAT_NONE ? t->ds.w : t->rt.w;
  t->th = color_format(t) == VK_DRAW_FORMAT_NONE ? t->ds.h : t->rt.h;
  if (t->ds.kind != VK_TARGET_NONE && color_format(t) != VK_DRAW_FORMAT_NONE)
  {
    t->tw = t->tw && t->tw < t->ds.w ? t->tw : t->ds.w;
    t->th = t->th && t->th < t->ds.h ? t->th : t->ds.h;
  }
}

// Binds the render target and resets the viewport and scissor if the depth is zero.
void vk_target_bind(int depth, int kind, struct vk_res_slot* slot, u32 level, u32 layer)
{
  struct vk_target* t = &g_t;

  pthread_mutex_lock(&g_lock);
  if (t->ready)
  {
    bind_locked(t, depth, kind, slot, level, layer);
    if (!depth)
    {
      // SetRenderTarget makes the viewport and the scissor the whole of the new target.
      // Of the target itself: the depth of the one before may still be bound here, and a shadow map's
      // 512 texels were the scissor of the whole screen after it.
      default_state(t);
      if (t->rt.kind != VK_TARGET_NONE)
      {
        t->vp.width = (float)t->rt.w;
        t->vp.height = (float)t->rt.h;
        t->sc.extent.width = t->rt.w;
        t->sc.extent.height = t->rt.h;
      }
      if (t->inPass)
      {
        push_viewport_scissor(t);
      }
    }
    vk_draw_targets(color_format(t), attach_format(&t->ds));
  }
  pthread_mutex_unlock(&g_lock);
}

// The engine lets go of an image: nothing may draw into it from here on.
void vk_target_unbind(const struct vk_res_slot* slot)
{
  struct vk_target* t = &g_t;

  if (!slot || (t->rt.slot != slot && t->ds.slot != slot))
  {
    return;
  }
  pthread_mutex_lock(&g_lock);
  if (t->rt.slot == slot)
  {
    bind_locked(t, 0, VK_TARGET_MAIN, NULL, 0, 0);
  }
  if (t->ds.slot == slot)
  {
    bind_locked(t, 1, VK_TARGET_MAIN, NULL, 0, 0);
  }
  vk_draw_targets(color_format(t), attach_format(&t->ds));
  pthread_mutex_unlock(&g_lock);
}

// What has been recorded so far goes to the queue and is waited for: the caller reads an image back.
int vk_target_finish(char* why, size_t whySize)
{
  int ok;

  pthread_mutex_lock(&g_lock);
  ok = g_t.ready && submit_now(&g_t, 1, why, whySize);
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// StretchRect on the GPU, in the frame's own order. A NULL slot is the main colour image.
int vk_target_stretch(struct vk_res_slot* src, u32 srcLevel, u32 srcLayer, const int* srcRect,
                      struct vk_res_slot* dst, u32 dstLevel, u32 dstLayer, const int* dstRect, int linear)
{
  struct vk_target* t = &g_t;
  VkImage simg, dimg;
  VkImageAspectFlags aspects;
  VkImageLayout from, to;
  VkImageBlit b;
  u32 sw, sh, dw, dh;

  pthread_mutex_lock(&g_lock);
  if (!t->ready || src == dst || !settle_attachments(t) || !ensure_cmd(t, NULL, 0))
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  simg = src ? src->image : t->colorImg;
  dimg = dst ? dst->image : t->colorImg;
  aspects = src ? aspect_of_format(src->vkformat) : VK_IMAGE_ASPECT_COLOR_BIT;
  if (aspects != (dst ? aspect_of_format(dst->vkformat) : (VkImageAspectFlags)VK_IMAGE_ASPECT_COLOR_BIT) ||
      (aspects != VK_IMAGE_ASPECT_COLOR_BIT && src->vkformat != dst->vkformat) ||
      (src && src->layout == VK_IMAGE_LAYOUT_UNDEFINED))
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  break_pass(t);
  sw = src ? src->w >> srcLevel : t->w;
  sh = src ? src->h >> srcLevel : t->h;
  dw = dst ? dst->w >> dstLevel : t->w;
  dh = dst ? dst->h >> dstLevel : t->h;
  from = src ? src->layout : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  to = dst ? dst->layout : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  memset(&b, 0, sizeof(b));
  b.srcSubresource.aspectMask = b.dstSubresource.aspectMask = aspects;
  b.srcSubresource.mipLevel = srcLevel;
  b.srcSubresource.baseArrayLayer = srcLayer;
  b.srcSubresource.layerCount = b.dstSubresource.layerCount = 1u;
  b.dstSubresource.mipLevel = dstLevel;
  b.dstSubresource.baseArrayLayer = dstLayer;
  b.srcOffsets[0].x = srcRect ? srcRect[0] : 0;
  b.srcOffsets[0].y = srcRect ? srcRect[1] : 0;
  b.srcOffsets[1].x = srcRect ? srcRect[2] : (int32_t)(sw ? sw : 1u);
  b.srcOffsets[1].y = srcRect ? srcRect[3] : (int32_t)(sh ? sh : 1u);
  b.srcOffsets[1].z = 1;
  b.dstOffsets[0].x = dstRect ? dstRect[0] : 0;
  b.dstOffsets[0].y = dstRect ? dstRect[1] : 0;
  b.dstOffsets[1].x = dstRect ? dstRect[2] : (int32_t)(dw ? dw : 1u);
  b.dstOffsets[1].y = dstRect ? dstRect[3] : (int32_t)(dh ? dh : 1u);
  b.dstOffsets[1].z = 1;
  barrier_image(t, simg, aspects, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  barrier_image(t, dimg, aspects, to, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  t->vkCmdBlitImage(t->cmd, simg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dimg,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &b,
                    linear && aspects == VK_IMAGE_ASPECT_COLOR_BIT ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
  barrier_image(t, simg, aspects, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, from);
  to = dst ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  barrier_image(t, dimg, aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to);
  if (dst)
  {
    vk_res_note_layout(t->res, dst, to);
  }
  pthread_mutex_unlock(&g_lock);
  return 1;
}

// Begins a render pass, which is needed to set up the necessary rendering state for drawing operations.
static int begin_pass(struct vk_target* t, char* why, size_t whySize)
{
  VkRenderPassBeginInfo bi;
  VkClearValue cv[2];

  if (t->inPass)
  {
    return 1;
  }
  if (!settle_attachments(t))
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "the attachments refused their layout transition");
    }
    return 0;
  }
  if (!ensure_cmd(t, why, whySize))
  {
    return 0;
  }
  if (!t->depthOnly)
  {
    attach_ready(t, &t->rt, 0);
  }
  attach_ready(t, &t->ds, 1);
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
  bi.renderPass = vk_draw_pass(pass_color(t), attach_format(&t->ds),
                               t->ds.kind != VK_TARGET_MAIN || t->depthSeen);
  bi.framebuffer = attach_fb(t, bi.renderPass);
  if (!bi.renderPass || !bi.framebuffer)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "no render pass for the bound targets");
    }
    return 0;
  }
  if (t->ds.kind == VK_TARGET_MAIN)
  {
    t->depthSeen = 1;
  }
  bi.renderArea.offset.x = 0;
  bi.renderArea.offset.y = 0;
  bi.renderArea.extent.width = t->tw;
  bi.renderArea.extent.height = t->th;
  // The pass LOADS the color (the engine's Clear paints it) but CLEARS the depth/stencil every
  // start (5.1c built it that way, because the depth image is UNDEFINED until then and a frame
  // whose Clear omits D3DCLEAR_ZBUFFER would otherwise test against garbage depth). So cv[0] is
  // the value a frame that never clears its color would fall back to, and cv[1] is the depth the
  // frame starts at before any draw writes one - both named here, both read by the pass.
  memset(cv, 0, sizeof(cv));
  cv[0].color.float32[0] = 0.0f;
  cv[0].color.float32[1] = 0.0f;
  cv[0].color.float32[2] = 0.0f;
  cv[0].color.float32[3] = 1.0f;
  cv[1].depthStencil.depth = 1.0f;
  cv[1].depthStencil.stencil = 0u;
  if (color_format(t) == VK_DRAW_FORMAT_NONE)
  {
    cv[0] = cv[1]; // the depth is the only attachment
  }
  bi.clearValueCount = 2;
  bi.pClearValues = cv;
  t->vkCmdBeginRenderPass(t->cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
  t->inPass = 1;
  forget_bound(t);
  // IW4x-32 (task 556): a pass is NOT a frame. The engine opens several scenes per frame and the
  // command buffer is only submitted at Present, so resetting the slots here made a later scene's
  // draws rewrite the descriptor sets and constant blocks the earlier scenes of the SAME unsubmitted
  // buffer had bound - vkUpdateDescriptorSets on a bound set invalidates the command buffer. The
  // slots now start over in ensure_cmd, when a fresh command buffer begins.
  push_viewport_scissor(t);
  return 1;
}

// ---- the frame ----
int vk_target_begin(char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  int ok;

  pthread_mutex_lock(&g_lock);
  if (!t->ready)
  {
    t->c.noTarget++;
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", t->why[0] ? t->why : "no target yet");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  ok = begin_pass(t, why, whySize);
  if (ok)
  {
    t->c.begins++;
    // IW4x-32 framegen: a frame's first BeginScene resets the generator's latches; a second scene
    // in the same frame (the engine opens several) does not, because a capture already recorded
    // for THIS frame must survive it. The submits counter is the frame line: it moves at Present.
    vk_framegen_begin(t->c.submits);
  }
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// Clears colour, depth or stencil of the current target, whole or in the given rectangles.
int vk_target_clear(u32 flags, u32 color, float z, u32 stencil, const int* rects, u32 rectCount,
                    char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  VkClearAttachment att[2];
  VkClearRect cr[VK_TARGET_RECTS + 1u];
  u32 nAtt = 0, nRect = 0, i;
  int ok = 0, srgb, scissor;

  pthread_mutex_lock(&g_lock);
  if (!t->ready)
  {
    t->c.noTarget++;
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", t->why[0] ? t->why : "no target yet");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  vk_draw_clear_state(&srgb, &scissor);
  if (flags & VK_TARGET_CLEAR_TARGET)
  {
    write_srgb(t, srgb);
  }
  scissor_test(t, scissor);
  if (!begin_pass(t, why, whySize))
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  memset(att, 0, sizeof(att));
  if ((flags & VK_TARGET_CLEAR_TARGET) && color_format(t) != VK_DRAW_FORMAT_NONE)
  {
    att[nAtt].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    // D3DCOLOR is 0xAARRGGBB and the attachment is B8G8R8A8, so each channel goes where the format
    // says it does - not where the D3DCOLOR's bytes sit.
    // The union member of VkClearAttachment is `clearValue` in the Vulkan headers this tree and the
    // test host carry; the four channels go where the B8G8R8A8 attachment says they do.
    att[nAtt].clearValue.color.float32[0] = (float)((color >> 16) & 0xFFu) / 255.0f; // B
    att[nAtt].clearValue.color.float32[1] = (float)((color >> 8) & 0xFFu) / 255.0f;  // G
    att[nAtt].clearValue.color.float32[2] = (float)(color & 0xFFu) / 255.0f;         // R
    att[nAtt].clearValue.color.float32[3] = (float)((color >> 24) & 0xFFu) / 255.0f;
    nAtt++;
  }
  if ((flags & (VK_TARGET_CLEAR_ZBUFFER | VK_TARGET_CLEAR_STENCIL)) && t->ds.kind != VK_TARGET_NONE)
  {
    // IW4x-32: only what the engine named - a Clear of the depth alone keeps the stencil
    att[nAtt].aspectMask = aspect_of_format(t->ds.kind == VK_TARGET_MAIN ? t->depthFormat : t->ds.format) &
                           (((flags & VK_TARGET_CLEAR_ZBUFFER) ? VK_IMAGE_ASPECT_DEPTH_BIT : 0u) |
                            ((flags & VK_TARGET_CLEAR_STENCIL) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0u));
    att[nAtt].clearValue.depthStencil.depth = z;
    att[nAtt].clearValue.depthStencil.stencil = stencil;
    nAtt++;
  }
  if (!nAtt)
  {
    pthread_mutex_unlock(&g_lock);
    return 0; // Clear(0): the engine asked for nothing
  }
  if (!rects || !rectCount)
  {
    cr[0].rect = scissor_now(t); // no rectangles: D3D9 clears the target (the scissor is its own answer)
    cr[0].baseArrayLayer = 0;
    cr[0].layerCount = 1;
    nRect = 1;
  }
  else
  {
    // D3DRECT is {left, top, right, bottom} in the space D3D9's viewport names - which is the space
    // this layer's attachments are in, because this layer never introduced a flip.
    for (i = 0; i < rectCount && nRect < VK_TARGET_RECTS; i++)
    {
      const int* r = rects + i * 4u; // IW4x-32: a D3DRECT is four numbers; this stepped by three
      long left = r[0], top = r[1], right = r[2], bottom = r[3];

      if (right <= left || bottom <= top)
      {
        continue;
      }
      cr[nRect].rect.offset.x = (int32_t)left;
      cr[nRect].rect.offset.y = (int32_t)top;
      cr[nRect].rect.extent.width = (u32)(right - left);
      cr[nRect].rect.extent.height = (u32)(bottom - top);
      cr[nRect].baseArrayLayer = 0;
      cr[nRect].layerCount = 1;
      nRect++;
    }
    if (!nRect)
    {
      refuse("a Clear of %u rectangle(s) named none of them; clearing the target instead",
             rectCount);
      cr[0].rect = scissor_now(t);
      cr[0].baseArrayLayer = 0;
      cr[0].layerCount = 1;
      nRect = 1;
    }
    else if (rectCount > VK_TARGET_RECTS)
    {
      refuse("a Clear of %u rectangles is recorded as %u of them", rectCount, nRect);
    }
  }
  // IW4x-32: D3D9 clears inside the viewport (two shadow maps share one surface, each with its own),
  // and Vulkan wants the rectangle inside the pass.
  for (i = 0; i < nRect;)
  {
    int32_t l = cr[i].rect.offset.x, u = cr[i].rect.offset.y;
    int32_t r = l + (int32_t)cr[i].rect.extent.width, d = u + (int32_t)cr[i].rect.extent.height;
    int32_t vl = (int32_t)t->vp.x, vu = (int32_t)t->vp.y;
    int32_t vr = vl + (int32_t)t->vp.width, vd = vu + (int32_t)t->vp.height;

    // The engine clears both shadow maps with one Clear before it names a viewport: it is still the colour
    // target's, 1080 rows, and D3D9 clears the whole depth surface. The far map kept every older frame's shadows.
    if (t->depthOnly && vl <= 0 && vu <= 0 && vr >= (int32_t)t->rt.w && vd >= (int32_t)t->rt.h)
    {
      vr = (int32_t)t->tw;
      vd = (int32_t)t->th;
    }
    vl = vl > 0 ? vl : 0;
    vu = vu > 0 ? vu : 0;
    vr = vr < (int32_t)t->tw ? vr : (int32_t)t->tw;
    vd = vd < (int32_t)t->th ? vd : (int32_t)t->th;
    l = l > vl ? l : vl;
    u = u > vu ? u : vu;
    r = r < vr ? r : vr;
    d = d < vd ? d : vd;
    if (r <= l || d <= u)
    {
      cr[i] = cr[--nRect];
      continue;
    }
    cr[i].rect.offset.x = l;
    cr[i].rect.offset.y = u;
    cr[i].rect.extent.width = (u32)(r - l);
    cr[i++].rect.extent.height = (u32)(d - u);
  }
  if (nAtt && nRect)
  {
    t->vkCmdClearAttachments(t->cmd, nAtt, att, nRect, cr);
  }
  t->c.clears++;
  if (flags & VK_TARGET_CLEAR_ZBUFFER)
  {
    t->c.clearsZ++; // the engine named D3DCLEAR_ZBUFFER: it, not the pass, owns this frame's depth
    // IW4x-32 framegen: that z IS the engine's far end - the generator reads the convention from
    // it once per frame rather than assuming one (1.0 standard, 0.0 reversed).
    vk_framegen_clear_z(z);
  }
  ok = 1;
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// Sets the viewport dimensions and depth range for the target, and conditionally performs render pass boundary
// setup for frame generation.
void vk_target_viewport(float x, float y, float w, float h, float zNear, float zFar)
{
  struct vk_target* t = &g_t;

  pthread_mutex_lock(&g_lock);
  t->vp.x = x;
  t->vp.y = y;
  t->vp.width = w;
  t->vp.height = h;
  t->vp.minDepth = zNear;
  t->vp.maxDepth = zFar;
  t->vpNamed = 1;
  // IW4x-32 framegen: a full-size viewport that follows a scaled 3D one is the UI boundary. The
  // frame's render pass is broken THERE, the scene copied into the generator's slot (in this very
  // command buffer, between the last 3D draw and the first UI draw - which is what makes the
  // captured picture UI-free by construction), and the pass begun again: the engine never knows,
  // and its 2D draws land on top of the attachment as always. begin_pass re-pushes the viewport
  // and scissor named above, so the first triangle after the copy already draws in the UI view.
  // (The resumed pass LOADS both attachments and its layouts are attachment->attachment, so the break and
  // resume cannot lose a pixel; settle_attachments is once-per-target and does not resubmit here.)
  if (t->rt.kind == VK_TARGET_MAIN && vk_framegen_viewport_is_boundary((u32)w, (u32)h) && t->cmdOpen)
  {
    if (t->inPass)
    {
      t->vkCmdEndRenderPass(t->cmd);
      t->inPass = 0;
    }
    vk_framegen_capture_record(t->cmd);
    begin_pass(t, NULL, 0);
  }
  if (t->inPass)
  {
    const VkViewport vp = shifted_viewport(t);

    t->vkCmdSetViewport(t->cmd, 0, 1, &vp);
  }
  pthread_mutex_unlock(&g_lock);
}

// Sets the scissor rectangle for the current render target, preventing drawing outside the specified bounds.
void vk_target_scissor(long left, long top, long right, long bottom)
{
  struct vk_target* t = &g_t;

  pthread_mutex_lock(&g_lock);
  if (right <= left || bottom <= top)
  {
    // An empty rectangle is not how D3D9 switches the scissor test off (that is a render state); an
    // empty scissor here would mean an empty draw, so this keeps the last area the engine named.
    static int said;

    if (!said)
    {
      said = 1;
      refuse("a scissor of %ld,%ld..%ld,%ld is empty: keeping the last one", left, top, right,
             bottom);
    }
  }
  else
  {
    t->sc.offset.x = (int32_t)left;
    t->sc.offset.y = (int32_t)top;
    t->sc.extent.width = (u32)(right - left);
    t->sc.extent.height = (u32)(bottom - top);
    t->scNamed = 1;
  }
  if (t->inPass && t->scOn)
  {
    t->vkCmdSetScissor(t->cmd, 0, 1, &t->sc);
  }
  pthread_mutex_unlock(&g_lock);
}

// Ends the current render pass if one is open.
int vk_target_end(char* why, size_t whySize)
{
  struct vk_target* t = &g_t;

  (void)why;
  (void)whySize;
  pthread_mutex_lock(&g_lock);
  if (t->inPass)
  {
    t->vkCmdEndRenderPass(t->cmd);
    t->inPass = 0;
    t->c.ends++;
  }
  pthread_mutex_unlock(&g_lock);
  return 1;
}

// Sends the recorded frame to the GPU and starts the next one with a clean depth.
int vk_target_submit(char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  int ok;

  pthread_mutex_lock(&g_lock);
  if (!t->ready)
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  // The frame generator reads this frame from the CPU's side of the timeline: with it on, a frame is
  // finished before Present goes on, as it always was.
  ok = submit_now(t, vk_framegen_enabled(), why, whySize);
  t->depthSeen = 0; // a new frame starts with a clean depth
  vk_rtx_present();
  t->cost.frames++;
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// ---- the frame out to the window (IW4x-32 step 2) ----

// The colour this layer draws in, for src/vkwin_frame.c: a swap chain cannot take a blit between
// different formats, so the window is chosen to match this. 0 when no target is open (the frame
// then refuses with its own reason).
VkFormat vk_target_color_format(void)
{
  struct vk_target* t = &g_t;
  VkFormat f;

  pthread_mutex_lock(&g_lock);
  f = t->ready ? t->colorFormat : (VkFormat)0;
  pthread_mutex_unlock(&g_lock);
  return f;
}

// IW4x-32 framegen: the attachments themselves, read WITHOUT the target lock - every caller is
// inside the target layer already (the UI-boundary capture in vk_target_viewport, the status
// lines), and this file's lock is not recursive. A caller outside it must take g_lock itself.
VkImage vk_target_color_image(void)
{
  return g_t.ready ? g_t.colorImg : VK_NULL_HANDLE;
}

// Returns the depth image handle if it is ready, otherwise it returns a null handle.
VkImage vk_target_depth_image(void)
{
  return g_t.ready ? g_t.depthImg : VK_NULL_HANDLE;
}

// Returns the depth format if the global state is ready, otherwise it returns zero.
VkFormat vk_target_depth_format(void)
{
  return g_t.ready ? g_t.depthFormat : (VkFormat)0;
}

// Sets the FSR1 policy for the rendering target.
void vk_target_set_fsr1_policy(vk_target_fsr1_policy policy)
{
  g_fsr1.policy = policy;
}

// Returns the stored number of frames for the FSR1 target.
unsigned int vk_target_fsr1_frames(void)
{
  return g_fsr1.frames;
}

// The output image for w x h, and the pass pointed at it and at the drawn frame. The queue is idle here.
static int fsr1_open(struct vk_target* t, u32 w, u32 h)
{
  VkImageCreateInfo ii;
  VkImageViewCreateInfo vi;
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;
  char err[200] = "the output image was refused";
  u32 type = 0;

  if (g_fsr1.pass.ready && g_fsr1.pass.dev.device != t->dev)
  {
    memset(&g_fsr1.pass, 0, sizeof(g_fsr1.pass)); // built on a device that is gone, and its objects with it
  }
  if (!g_fsr1.pass.ready)
  {
    struct iw4x32_fsr1_vk_device dev;

    memset(&dev, 0, sizeof(dev));
    dev.gipa = vk_res_instance_proc_addr(t->res);
    dev.instance = vk_res_instance_handle(t->res);
    dev.physical = vk_res_physical_handle(t->res);
    dev.device = t->dev;
    if (!iw4x32_fsr1_vk_init(&g_fsr1.pass, &dev, err, sizeof(err)))
    {
      refuse("FSR 1: %s", err);
      return 0;
    }
  }
  memset(&ii, 0, sizeof(ii));
  ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = IW4X32_FSR1_OUTPUT_FORMAT;
  ii.extent.width = w;
  ii.extent.height = h;
  ii.extent.depth = 1u;
  ii.mipLevels = 1u;
  ii.arrayLayers = 1u;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (t->vkCreateImage(t->dev, &ii, NULL, &g_fsr1.out) != VK_SUCCESS)
  {
    g_fsr1.out = VK_NULL_HANDLE;
    refuse("FSR 1: %s", err);
    return 0;
  }
  t->vkGetImageMemoryRequirements(t->dev, g_fsr1.out, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  if (vk_res_pick_memory(t->res, &req, 0u, &type))
  {
    mai.memoryTypeIndex = type;
    if (t->vkAllocateMemory(t->dev, &mai, NULL, &g_fsr1.mem) != VK_SUCCESS)
    {
      g_fsr1.mem = VK_NULL_HANDLE;
    }
  }
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = g_fsr1.out;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = IW4X32_FSR1_OUTPUT_FORMAT;
  vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  if (!g_fsr1.mem || t->vkBindImageMemory(t->dev, g_fsr1.out, g_fsr1.mem, 0) != VK_SUCCESS ||
      t->vkCreateImageView(t->dev, &vi, NULL, &g_fsr1.view) != VK_SUCCESS)
  {
    refuse("FSR 1: %s", err);
    return 0;
  }
  if (!iw4x32_fsr1_vk_bind(&g_fsr1.pass, t->colorView, t->w, t->h, g_fsr1.view, w, h, err, sizeof(err)))
  {
    refuse("FSR 1: %s", err);
    return 0;
  }
  g_fsr1.w = w;
  g_fsr1.h = h;
  return 1;
}

// Records FSR 1 into t->cmd and answers the enlarged picture (TRANSFER_SRC), or VK_NULL_HANDLE for the
// linear copy. The drawn frame comes in and goes out as COLOR_ATTACHMENT_OPTIMAL.
static VkImage fsr1_record(struct vk_target* t, u32 dstW, u32 dstH)
{
  struct iw4x32_fsr1_con con;

  if (!g_fsr1.policy || g_fsr1.broken || t->w >= dstW || t->h >= dstH ||
      !g_fsr1.policy(&con, t->w, t->h, dstW, dstH))
  {
    return VK_NULL_HANDLE;
  }
  if (!g_fsr1.view || g_fsr1.w != dstW || g_fsr1.h != dstH)
  {
    (void)all_done(t);
    vk_res_queue_idle(t->res);
    fsr1_drop(t);
    if (!fsr1_open(t, dstW, dstH))
    {
      fsr1_drop(t);
      g_fsr1.broken = 1;
      return VK_NULL_HANDLE;
    }
  }
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  barrier_image(t, g_fsr1.out, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
  (void)iw4x32_fsr1_vk_record(&g_fsr1.pass, t->cmd, &con);
  barrier_image(t, g_fsr1.out, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  g_fsr1.frames++;
  return g_fsr1.out;
}

// ---- SMAA and HDR (IW4x-32) ----

// Updates global scene settings for SMAA, paper nits, peak nits, and HDR values.
void vk_target_scene_settings(int smaa, int hdr, float paperNits, float peakNits)
{
  g_sfx.smaa = smaa;
  g_sfx.paper = paperNits;
  g_sfx.peak = peakNits;
  g_sfx.hdr = hdr;
}

// Checks if HDR is desired and if the system is not broken.
int vk_target_hdr_wanted(void)
{
  return g_sfx.hdr && !g_sfx.broken;
}

// Returns the peak value stored in the global structure.
float vk_target_hdr_peak(void)
{
  return g_sfx.peak;
}

// Sets the global state's space variable to the provided integer value.
void vk_target_hdr_space(int space)
{
  g_sfx.space = space;
}

// Copies the current SSAA, HDR, and space settings from the global state to the provided pointers.
void vk_target_scene_counts(unsigned int* smaa, unsigned int* hdr, int* space)
{
  *smaa = g_sfx.smaaFrames;
  *hdr = g_sfx.hdrFrames;
  *space = g_sfx.space;
}

// The passes and their render-size images. 0: refused, once and for good.
static int scenefx_open(struct vk_target* t)
{
  char err[200] = "";

  if (g_sfx.fx.ready && g_sfx.fx.dev.device != t->dev)
  {
    memset(&g_sfx.fx, 0, sizeof(g_sfx.fx)); // built on a device that is gone, and its objects with it
    scenefx_drop();
  }
  if (g_sfx.fx.scene.view)
  {
    return 1; // free_target drops them with the colour they were sized for
  }
  if (!g_sfx.fx.ready)
  {
    struct iw4x32_scenefx_device dev;

    memset(&dev, 0, sizeof(dev));
    dev.gipa = vk_res_instance_proc_addr(t->res);
    dev.instance = vk_res_instance_handle(t->res);
    dev.physical = vk_res_physical_handle(t->res);
    dev.device = t->dev;
    if (!iw4x32_scenefx_init(&g_sfx.fx, &dev, err, sizeof(err)))
    {
      refuse("SMAA/HDR: %s", err);
      g_sfx.broken = 1;
      return 0;
    }
  }
  if (!iw4x32_scenefx_size(&g_sfx.fx, t->colorView, t->w, t->h, err, sizeof(err)))
  {
    refuse("SMAA/HDR: %s", err);
    scenefx_drop();
    g_sfx.broken = 1;
    return 0;
  }
  return 1;
}

// A whole-image copy between two images of the same size, both in their transfer layouts.
static void copy_whole(struct vk_target* t, VkImage src, VkImage dst)
{
  VkImageBlit b;

  memset(&b, 0, sizeof(b));
  b.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  b.srcSubresource.layerCount = 1u;
  b.srcOffsets[1].x = (int32_t)t->w;
  b.srcOffsets[1].y = (int32_t)t->h;
  b.srcOffsets[1].z = 1;
  b.dstSubresource = b.srcSubresource;
  b.dstOffsets[1] = b.srcOffsets[1];
  t->vkCmdBlitImage(t->cmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    1u, &b, VK_FILTER_NEAREST); // red and blue change places by format, not by value
}

// Performs image blitting and synchronization for scene effects when MSAA or HDR is active, otherwise it copies the
// color image to the scene image.
void vk_target_scene_done(void)
{
  struct vk_target* t = &g_t;
  const int smaa = g_sfx.smaa, hdr = g_sfx.space != 0;
  const int postfx = g_postfx.quality || g_postfx.tonemap;

  const u32 wounds = g_wounds.count;
  VkImage scene;

  if (!smaa && !hdr && !postfx && !wounds)
  {
    return;
  }
  pthread_mutex_lock(&g_lock);
  // no command buffer: nothing was drawn
  if (!t->ready || !t->cmdOpen || !t->vkCmdBlitImage)
  {
    pthread_mutex_unlock(&g_lock);
    return;
  }
  if (wounds)
  {
    wounds_draw(t); // first: the grading and SMAA are for the whole picture
  }
  // IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap grade the drawn frame
  // BEFORE SMAA and the HDR output see it, and before the HUD is drawn on top. With both dvars at
  // their defaults (0, 0) this is not reached at all: the frame costs what it cost before.
  if (postfx && !g_postfx.broken)
  {
    if (postfx_open(t))
    {
      struct iw4x32_bloom_policy policy;

      break_pass(t); // the passes below record into the frame's own command buffer
      barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      policy.quality = g_postfx.quality;
      policy.tonemap = g_postfx.tonemap;
      policy.threshold = IW4X32_BLOOM_THRESHOLD;
      policy.knee = IW4X32_BLOOM_KNEE;
      policy.intensity = IW4X32_BLOOM_INTENSITY;
      policy.exposure = IW4X32_BLOOM_EXPOSURE;
      if (iw4x32_bloom_run(&g_postfx.fx, t->cmd, t->colorView, &policy))
      {
        barrier_image(t, g_postfx.fx.out.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                      VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        copy_whole(t, g_postfx.fx.out.image, t->colorImg);
        barrier_image(t, g_postfx.fx.out.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                      VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        g_postfx.frames++;
      }
      else
      {
        refuse("bloom: the chain refused to run");
        g_postfx.broken = 1;
      }
    }
  }
  if (!smaa && !hdr)
  {
    pthread_mutex_unlock(&g_lock);
    return;
  }
  // no command buffer: nothing was drawn. Already done: a second view of the same frame. A refused
  // scenefx stays refused (once and for good, the module's rule) and does not reach the postfx above:
  // SMAA/HDR dying says nothing about the bloom chain's own passes.
  if (g_sfx.broken || g_sfx.sceneFrame == t->cost.frames + 1u || !scenefx_open(t))
  {
    pthread_mutex_unlock(&g_lock);
    return;
  }
  scene = g_sfx.fx.scene.image;
  break_pass(t); // the next draw opens it again and loads what is there
  if (smaa)
  {
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    (void)iw4x32_scenefx_smaa(&g_sfx.fx, t->cmd);
    barrier_image(t, scene, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy_whole(t, scene, t->colorImg);
    barrier_image(t, scene, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    g_sfx.smaaFrames++;
  }
  else
  {
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    barrier_image(t, scene, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copy_whole(t, t->colorImg, scene);
    barrier_image(t, scene, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  }
  g_sfx.sceneFrame = t->cost.frames + 1u;
  g_sfx.sceneRead = 1;
  pthread_mutex_unlock(&g_lock);
}

// Records the HDR pass into t->cmd and answers its picture (TRANSFER_SRC), or VK_NULL_HANDLE when the window
// is SDR or the pass was refused. `big` is FSR 1's picture (TRANSFER_SRC) or none; the drawn frame is a colour
// attachment. Both go back to where they were.
static VkImage hdr_record(struct vk_target* t, VkImage big, u32 dstW, u32 dstH)
{
  const VkImageView picture = big ? g_fsr1.view : t->colorView;
  struct iw4x32_scenefx_hdr how;
  char err[200] = "";

  if (!g_sfx.space || g_sfx.broken || !scenefx_open(t))
  {
    return VK_NULL_HANDLE;
  }
  if (g_sfx.hdrPicture != picture || g_sfx.fx.hdr.w != dstW || g_sfx.fx.hdr.h != dstH)
  {
    (void)all_done(t);
    vk_res_queue_idle(t->res);
    if (!iw4x32_scenefx_hdr_size(&g_sfx.fx, picture, t->colorView, dstW, dstH, err, sizeof(err)))
    {
      refuse("HDR: %s", err);
      g_sfx.broken = 1; // vkwin_frame.c goes back to an SDR window on this
      return VK_NULL_HANDLE;
    }
    g_sfx.hdrPicture = picture;
  }
  how.pq = g_sfx.space == 1;
  how.hasScene = g_sfx.sceneFrame && g_sfx.sceneFrame == t->cost.frames; // the submit counted this frame
  how.paper = g_sfx.paper;
  how.peak = g_sfx.peak;
  if (!g_sfx.sceneRead)
  {
    barrier_image(t, g_sfx.fx.scene.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    g_sfx.sceneRead = 1;
  }
  if (big)
  {
    barrier_image(t, big, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  }
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
  (void)iw4x32_scenefx_hdr_record(&g_sfx.fx, t->cmd, &how);
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  barrier_image(t, g_sfx.fx.hdr.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  g_sfx.hdrFrames++;
  return g_sfx.fx.hdr.image;
}

// The frame into the image named by src/vkwin_frame.c - the swap chain's, on the game's window.
// The same rules as the read-back: the recorded frame is submitted first, so the copy carries every
// draw the engine put up to this Present; the colour attachment moves to TRANSFER_SRC the way the
// shot does; the swap chain image comes from UNDEFINED because the content of an acquired image is
// none of ours; and the blit is ONE scaled copy - the window's extent and the drawn extent differ
// whenever the game resized, and scaling is the window's problem to show, not this layer's to
// refuse. Linear, because a menu drawn at 1280 shown on a 1920 window nearest-neighboured looks
// torn, and B8G8R8A8/UNORM filter is the one thing every driver must have (the format-properties
// rule for UNORM formats). The image is left in PRESENT_SRC_KHR, which is where vkQueuePresentKHR
// of vkwin_frame.c wants it. IW4x-32: the copy is a submission of its own and is not waited for; the
// present waits on `*done`, one semaphore per swap chain image (an image that was acquired again is an
// image whose last present has taken its semaphore back).
int vk_target_blit_to(VkImage dst, u32 index, u32 dstW, u32 dstH, VkSemaphore* done, char* why,
                      size_t whySize)
{
  struct vk_target* t = &g_t;
  struct blit_slot* bs;
  VkCommandBuffer frameCmd;
  VkCommandBufferBeginInfo bi;
  VkSubmitInfo si;
  VkImageBlit blit;
  VkImage big;
  VkResult r;
  int ok = 0;

  *done = VK_NULL_HANDLE;

  if (why && whySize)
  {
    why[0] = 0;
  }
  if (!dst)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "no swap chain image to draw into");
    }
    return 0;
  }
  pthread_mutex_lock(&g_lock);
  if (!t->ready || !t->colorImg)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", t->why[0] ? t->why : "no frame recorded yet");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!t->vkCmdBlitImage)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "this device exports no vkCmdBlitImage");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!submit_now(t, 0, why, whySize))
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  t->blitCur = (t->blitCur + 1u) % VK_TARGET_FRAMES;
  bs = &t->blit[t->blitCur];
  if (!t->pool || !fence_done(t, bs->fence, &bs->pending) || !make_fence(t, &bs->fence))
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "no slot for the copy onto the window");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!bs->cmd)
  {
    VkCommandBufferAllocateInfo ai;

    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    ai.commandPool = t->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    if (t->vkAllocateCommandBuffers(t->dev, &ai, &bs->cmd) != VK_SUCCESS)
    {
      bs->cmd = VK_NULL_HANDLE;
    }
  }
  if (index < VK_TARGET_SWAP_IMAGES && !t->shown[index])
  {
    VkSemaphoreCreateInfo ci;

    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (t->vkCreateSemaphore(t->dev, &ci, NULL, &t->shown[index]) != VK_SUCCESS)
    {
      t->shown[index] = VK_NULL_HANDLE;
    }
  }
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (!bs->cmd || t->vkResetCommandBuffer(bs->cmd, 0) != VK_SUCCESS ||
      t->vkBeginCommandBuffer(bs->cmd, &bi) != VK_SUCCESS)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "the copy onto the window refused to record");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  frameCmd = t->cmd; // barrier_image records into t->cmd; no frame is open here
  t->cmd = bs->cmd;
  big = fsr1_record(t, dstW, dstH);
  {
    VkImage hdr = hdr_record(t, big, dstW, dstH);

    big = hdr ? hdr : big; // window size and TRANSFER_SRC, the same as FSR 1's
  }
  if (!big)
  {
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  }
  barrier_image(t, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
  memset(&blit, 0, sizeof(blit));
  blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  blit.srcSubresource.layerCount = 1u;
  blit.srcOffsets[1].x = (int32_t)(big ? dstW : t->w);
  blit.srcOffsets[1].y = (int32_t)(big ? dstH : t->h);
  blit.srcOffsets[1].z = 1;
  blit.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  blit.dstSubresource.layerCount = 1u;
  blit.dstOffsets[1].x = (int32_t)dstW;
  blit.dstOffsets[1].y = (int32_t)dstH;
  blit.dstOffsets[1].z = 1;
  t->vkCmdBlitImage(t->cmd, big ? big : t->colorImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1u, &blit, VK_FILTER_LINEAR);
  barrier_image(t, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  if (!big)
  {
    barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  }
  t->cmd = frameCmd;
  if (t->vkEndCommandBuffer(bs->cmd) == VK_SUCCESS)
  {
    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &bs->cmd;
    if (index < VK_TARGET_SWAP_IMAGES && t->shown[index])
    {
      si.signalSemaphoreCount = 1;
      si.pSignalSemaphores = &t->shown[index];
    }
    vk_res_queue_lock();
    r = t->vkQueueSubmit(t->queue, 1, &si, bs->fence);
    vk_res_queue_unlock();
    t->c.submits++;
    ok = r == VK_SUCCESS;
    note_lost(r);
    if (ok)
    {
      bs->pending = 1;
      if (si.signalSemaphoreCount)
      {
        *done = t->shown[index];
      }
      else
      {
        ok = fence_done(t, bs->fence, &bs->pending);
      }
    }
    else
    {
      t->c.badSubmits++;
      refuse("vkQueueSubmit answered %d for the copy onto the window", (int)r);
    }
  }
  if (!ok && why && whySize && !why[0])
  {
    snprintf(why, whySize, "the copy onto the window was not submitted");
  }
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// ---- the descriptors ----
// A view for one of the engine's textures, kept against the OBJECT it was made for and the VkImage
// that object held at the time - so a recycled slot or a recreated image cannot hit a stale view.
static VkImageView view_of_object(struct vk_target* t, struct vk_res_slot* s, const void* obj, int srgb,
                                  int* refusedOut)
{
  VkImageViewCreateInfo vi;
  VkImageView view = VK_NULL_HANDLE;
  VkImageAspectFlags aspects = VK_IMAGE_ASPECT_COLOR_BIT;
  VkImageViewType type;
  struct view_ent* e;
  u32 i, bucket;
  int missing = 0;

  *refusedOut = 0;
  srgb = srgb && vk_res_srgb_twin(s->vkformat);
  bucket = view_bucket(obj);
  for (i = g_viewBucket[bucket]; i; i = g_views[i - 1u].next)
  {
    e = &g_views[i - 1u];
    if (e->obj == obj && e->img == s->image && e->srgb == srgb)
    {
      *refusedOut = e->missing;
      return e->view;
    }
  }
  if (!g_viewFree && g_viewCount >= VK_TARGET_VIEWS)
  {
    *refusedOut = 1;
    return VK_NULL_HANDLE;
  }
  if (s->depth)
  {
    type = VK_IMAGE_VIEW_TYPE_3D;
  }
  else if (s->arraySize == 6u)
  {
    type = VK_IMAGE_VIEW_TYPE_CUBE; // the 5.1b layer made these images cube-compatible
  }
  else if (s->arraySize > 1u)
  {
    type = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
  }
  else
  {
    type = VK_IMAGE_VIEW_TYPE_2D;
  }
  if (vk_res_depth_format(s->vkformat))
  {
    aspects = VK_IMAGE_ASPECT_DEPTH_BIT; // a shader reads the depth half
  }
  {
    memset(&vi, 0, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = s->image;
    vi.viewType = type;
    vi.format = srgb ? vk_res_srgb_twin(s->vkformat) : s->vkformat;
    vi.components = vk_res_swizzle(s->format);
    vi.subresourceRange.aspectMask = aspects;
    vi.subresourceRange.levelCount = s->levels ? s->levels : 1u;
    vi.subresourceRange.layerCount = s->arraySize ? s->arraySize : 1u;
    if (t->vkCreateImageView(t->dev, &vi, NULL, &view) != VK_SUCCESS)
    {
      refuse("vkCreateImageView of a %ux%u texture (view type %d, format %d) failed", s->w, s->h,
             (int)type, (int)s->vkformat);
      missing = 1;
      view = VK_NULL_HANDLE;
    }
  }
  if (g_viewFree)
  {
    i = g_viewFree;
    g_viewFree = g_views[i - 1u].next;
  }
  else
  {
    i = ++g_viewCount;
  }
  e = &g_views[i - 1u];
  e->obj = obj;
  e->img = s->image;
  e->view = view;
  e->srgb = srgb;
  e->missing = missing;
  e->next = g_viewBucket[bucket];
  g_viewBucket[bucket] = i;
  if (missing)
  {
    *refusedOut = 1;
    return VK_NULL_HANDLE;
  }
  return view;
}

// The next draw's shortcut: valid while the textures, their images, the target and the frame slot stay.
static void remember_set(struct vk_target* t, const struct vk_draw_bind* b, VkDescriptorSet set)
{
  t->sameSet = set;
  t->sameTex = b->texEpoch;
  t->sameMask = b->samplerMask;
  t->sameShadow = b->shadowMask;
  t->sameImages = vk_res_image_epoch();
  t->sameCur = t->cur;
  t->sameRt = t->rt.slot;
  t->sameDs = t->ds.slot;
}

// The bindings are 5.1c's: 0 = the VS float constants, 1 = the PS's, 2..17 = the pixel shader's
// samplers, 18..21 = the vertex shader's.
//
// A set must not be written again while a command buffer that binds it can still run: the driver reads
// it when the buffer EXECUTES, and one set rewritten between two draws answers the second one's
// textures for both. So a set is written once per frame slot. IW4x-32: it holds textures and samplers
// only - the constants are named by the offsets of the bind - so every draw of the frame with the same
// textures shares it, and most draws write nothing.
static int write_set(struct vk_target* t, const struct vk_draw_bind* b, VkDescriptorSet* setOut,
                     u32 off[2])
{
  struct set_ent key;
  VkDescriptorImageInfo img[VK_DRAW_MAX_SAMPLERS];
  VkDescriptorBufferInfo buf[2];
  VkWriteDescriptorSet w[2 + VK_DRAW_MAX_SAMPLERS];
  u64 h = 0xCBF29CE484222325ull;
  u32 n = 0, i, at;
  int missingHere = 0;
  struct frame_slot* f = &t->slot[t->cur];

  if (slot_full(t))
  {
    t->c.noSlots++;
    refuse("a frame of more than %u draw(s) outgrew this layer's sets and constant slots",
           VK_TARGET_DRAW_SLOTS);
    return 0;
  }
  t->constUsed++;
  // The constant blocks of THIS draw: a new copy when the engine changed them since the last draw.
  for (i = 0; i < 2u; i++)
  {
    // Only the registers this draw's shader can read: the translator accepts no relative addressing, so
    // that is known, and most shaders read a tenth of the block.
    const float* src = i ? b->psConsts : b->vsConsts;
    const u32 bytes = (b->constCount[i] < VK_SPIRV_CONSTS ? b->constCount[i] : VK_SPIRV_CONSTS) * 16u;

    // Nothing written since the last copy (a traced draw's own values go in without a count): the same bytes.
    if (t->constCopies[i] && bytes <= t->constSeenBytes[i] && t->constSeen[i] == b->constsEpoch[i] && !b->rt)
    {
      off[i] = (t->cur * VK_TARGET_DRAW_SLOTS + t->constCopies[i] - 1u) * VK_TARGET_CONST_BYTES;
      continue;
    }
    t->constSeen[i] = b->constsEpoch[i];
    t->constSeenBytes[i] = bytes; // past these the copy may hold values from before the write
    if (!t->constCopies[i] || bytes > t->constLastBytes[i] ||
        (src && bytes && memcmp(t->constLast[i], src, bytes) != 0))
    {
      u32 to = (t->cur * VK_TARGET_DRAW_SLOTS + t->constCopies[i]) * VK_TARGET_CONST_BYTES;

      if (src)
      {
        memcpy(t->constLast[i], src, bytes);
      }
      else
      {
        memset(t->constLast[i], 0, bytes);
      }
      memcpy((char*)t->constMap[i] + to, t->constLast[i], bytes); // coherent memory
      t->constLastBytes[i] = bytes;
      t->constCopies[i]++;
    }
    off[i] = (t->cur * VK_TARGET_DRAW_SLOTS + t->constCopies[i] - 1u) * VK_TARGET_CONST_BYTES;
  }
  if (t->sameSet && t->inPass && t->sameTex == b->texEpoch && t->sameMask == b->samplerMask &&
      t->sameShadow == b->shadowMask && t->sameImages == vk_res_image_epoch() && t->sameCur == t->cur &&
      t->sameRt == t->rt.slot && t->sameDs == t->ds.slot)
  {
    *setOut = t->sameSet;
    return 1;
  }
  t->sameSet = VK_NULL_HANDLE;
  memset(&key, 0, sizeof(key));
  for (i = 0; i < VK_DRAW_MAX_SAMPLERS; i++)
  {
    int compare = i < 16u && (b->shadowMask & (1u << i)) != 0;

    if (!(b->samplerMask & (1u << i))) // no shader of this draw reads it
    {
      key.sampler[i] = t->whiteSampler;
      key.view[i] = t->whiteView;
      continue;
    }
    if (!t->samplerLast[i] || t->samplerSeen[i] != b->ssEpoch[i] || t->samplerCompare[i] != compare)
    {
      t->samplerLast[i] = get_sampler(t, b->ss[i], compare);
      t->samplerSeen[i] = b->ssEpoch[i];
      t->samplerCompare[i] = compare;
    }
    key.sampler[i] = b->tex[i] ? t->samplerLast[i] : t->whiteSampler;
    key.view[i] = t->whiteView; // nothing bound: the honest picture of that is white
    if (b->tex[i])
    {
      // The accessor hands a read-only view of another layer's object; announcing a layout change is
      // the resource layer's own bookkeeping, so this one takes the record itself for it.
      struct vk_res_slot* s = (struct vk_res_slot*)vk_d3d9_res_of(b->tex[i]);
      int refused = 1;

      if (s && s->made && s->isImage && s->image && s != t->rt.slot && s != t->ds.slot)
      {
        VkImageView view;

        // A texture the 5.1b layer left in its upload layout has to be announced as sampleable
        // before a shader may read it - and the layer's record has to say so too, because the next
        // upload of this object starts from the layout this one ends in.
        if (s->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
        {
          if (t->inPass) // a barrier is not allowed inside this pass: break it, keep its depth
          {
            t->vkCmdEndRenderPass(t->cmd);
            t->inPass = 0;
          }
          barrier_image(t, s->image,
                        vk_res_depth_format(s->vkformat) ? aspect_of_format(s->vkformat)
                                                         : VK_IMAGE_ASPECT_COLOR_BIT,
                        s->layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
          vk_res_note_layout(t->res, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        }
        view = view_of_object(t, s, b->tex[i], b->ss[i][SS_SRGBTEXTURE] != 0, &refused);
        if (!refused && view)
        {
          key.view[i] = view;
        }
      }
      missingHere += refused != 0;
    }
    h = (h ^ (u64)(uintptr_t)key.view[i]) * 0x100000001B3ull;
    h = (h ^ (u64)(uintptr_t)key.sampler[i]) * 0x100000001B3ull;
  }
  if (missingHere)
  {
    t->c.missingTex++;
  }
  if (!t->inPass && !begin_pass(t, NULL, 0))
  {
    return 0;
  }
  h ^= h >> 32;
  f = &t->slot[t->cur];
  if (f->setsGone != g_viewsGone) // not while a frame is recorded, but a wrong texture is worse than a slow draw
  {
    f->setsGone = g_viewsGone;
    memset(f->setBucket, 0, sizeof(f->setBucket)); // the sets themselves stay: this frame may use them
  }
  for (at = (u32)h % (VK_TARGET_DRAW_SLOTS * 2u); f->setBucket[at];
       at = (at + 1u) % (VK_TARGET_DRAW_SLOTS * 2u))
  {
    if (memcmp(&f->setKey[f->setBucket[at] - 1u], &key, sizeof(key)) == 0)
    {
      *setOut = f->sets[f->setBucket[at] - 1u];
      remember_set(t, b, missingHere ? VK_NULL_HANDLE : *setOut);
      return 1;
    }
  }
  f->setKey[f->setsUsed] = key;
  *setOut = f->sets[f->setsUsed];
  f->setBucket[at] = ++f->setsUsed; // never more than sets, so the table is at most half full
  remember_set(t, b, missingHere ? VK_NULL_HANDLE : *setOut);
  memset(buf, 0, sizeof(buf));
  memset(w, 0, sizeof(w));
  for (i = 0; i < 2u; i++)
  {
    buf[i].buffer = t->constBuf[i];
    buf[i].range = VK_TARGET_CONST_BYTES;
    w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[n].dstSet = *setOut;
    w[n].dstBinding = i; // VK_SPIRV_BIND_VS_CONST / VK_SPIRV_BIND_PS_CONST
    w[n].descriptorCount = 1;
    w[n].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    w[n].pBufferInfo = &buf[i];
    n++;
  }
  for (i = 0; i < VK_DRAW_MAX_SAMPLERS && i < 16u + VK_SPIRV_VS_SAMPLERS; i++)
  {
    img[i].sampler = key.sampler[i];
    img[i].imageView = key.view[i];
    img[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    w[n].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[n].dstSet = *setOut;
    w[n].dstBinding = i < 16u ? VK_SPIRV_BIND_PS_SAMPLER + i : VK_SPIRV_BIND_VS_SAMPLER + (i - 16u);
    w[n].descriptorCount = 1;
    w[n].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w[n].pImageInfo = &img[i];
    n++;
  }
  t->vkUpdateDescriptorSets(t->dev, n, w, 0, NULL);
  t->c.sets++;
  t->cost.setsMade++;
  return 1;
}

// ---- the UP variants ----
// D3D9 hands an UP draw's vertices and indices as host memory; Vulkan has no such draw. The bytes go
// into a device buffer and the bind record is re-pointed at it.
// IW4x-32: each draw's bytes go after the last one's, in the open slot's own buffer. One buffer
// rewritten from its start gave every UP draw of a frame the LAST one's vertices.
static int stage_up_room(struct vk_target* t, u32 need, char* why, size_t whySize)
{
  struct frame_slot* f;

  if (need > VK_TARGET_UP_MAX)
  {
    refuse("an UP draw of %u byte(s) will not be staged (ceiling %u)", need, VK_TARGET_UP_MAX);
    return 0;
  }
  if (!ensure_cmd(t, why, whySize))
  {
    return 0;
  }
  f = &t->slot[t->cur];
  // The draw must land in the slot that holds its bytes, so a slot out of draws moves on here too.
  if (slot_full(t) || (f->upUsed && f->upUsed + need > f->upBytes))
  {
    t->cost.splits++;
    if (!submit_now(t, 0, why, whySize))
    {
      return 0;
    }
    if (!ensure_cmd(t, why, whySize))
    {
      return 0;
    }
    f = &t->slot[t->cur];
  }
  if (f->upBytes < need) // nothing in the slot reads it yet: its last frame is done, this one is empty
  {
    free_host_buffer(t, &f->up, &f->upMem, &f->upMap);
    f->upBytes = 0;
    need = need < VK_TARGET_UP_MIN ? VK_TARGET_UP_MIN : need;
    if (!make_host_buffer(t, &f->up, &f->upMem, &f->upMap, need, "the UP draws' bytes"))
    {
      return 0;
    }
    f->upBytes = need;
  }
  return 1;
}

// Copies data for this frame into shared memory and returns its offset.
static u32 stage_up_bytes(struct frame_slot* f, const void* src, u32 bytes)
{
  u32 at = f->upUsed;

  memcpy((char*)f->upMap + at, src, bytes); // coherent memory
  f->upUsed = (at + bytes + 15u) & ~15u;
  return at;
}

// Stages vertex and index data for an UP draw, which is needed to prepare drawing resources.
int vk_target_stage_up(const void* verts, u32 vertBytes, const void* indices, u32 indexCount,
                       u32 d3d9IndexFormat, struct vk_draw_bind* b, char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  u32 idxBytes = indexCount * (d3d9IndexFormat == D3DFMT_INDEX32 ? 4u : 2u);

  if (why && whySize)
  {
    why[0] = 0;
  }
  verts = vertBytes ? verts : NULL;
  indices = idxBytes ? indices : NULL;
  pthread_mutex_lock(&g_lock);
  if (!t->ready)
  {
    t->c.noTarget++;
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", t->why[0] ? t->why : "no target yet");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!stage_up_room(t, (verts ? vertBytes + 16u : 0u) + (indices ? idxBytes + 16u : 0u), why, whySize))
  {
    if (why && whySize && !why[0])
    {
      snprintf(why, whySize, "the UP draw's bytes could not be staged");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (verts)
  {
    // Stream 0 of an UP draw IS this array, and 5.1c built the pipeline with stream 0 at the call's
    // stride, so the record names one binding.
    b->bind[0].stream = 0u;
    b->bind[0].buffer = t->slot[t->cur].up;
    b->bind[0].offset = stage_up_bytes(&t->slot[t->cur], verts, vertBytes);
    b->nBind = 1u;
    t->c.upStaged++;
    t->c.upBytes += vertBytes;
  }
  if (indices)
  {
    b->indexBuffer = t->slot[t->cur].up;
    b->indexOffset = stage_up_bytes(&t->slot[t->cur], indices, idxBytes);
    b->indexBytes = idxBytes;
    b->indexFormat = d3d9IndexFormat;
    t->c.upStaged++;
    t->c.upBytes += idxBytes;
  }
  pthread_mutex_unlock(&g_lock);
  return 1;
}

// ---- a draw ----
static u64 depth_pass(const struct vk_target* t) // the depth surface and the part of it being drawn: a shadow map
{
  const float part[4] = { t->vp.x, t->vp.y, t->vp.width, t->vp.height };
  u64 h = ((u64)(uintptr_t)t->ds.slot ^ ((u64)t->ds.layer << 8) ^ t->ds.level) * 1099511628211ull;
  u32 bits[4], i;

  memcpy(bits, part, sizeof(bits));
  for (i = 0; i < 4u; i++)
  {
    h = (h ^ bits[i]) * 1099511628211ull;
  }
  return h | 1u;
}

// Records and executes a draw call by binding necessary resources and issuing the appropriate Vulkan draw command.
int vk_target_draw(const struct vk_draw_bind* b, int indexed, u32 baseVertex, u32 startIndex,
                   u32 primCount, char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  VkBuffer buffers[VK_DRAW_MAX_STREAMS];
  VkDeviceSize offsets[VK_DRAW_MAX_STREAMS];
  u32 size = prim_size(b ? b->topology : D3DPT_TRIANGLELIST);
  VkDescriptorSet set = VK_NULL_HANDLE;
  u32 count, i, off[2] = {0u, 0u};
  static u32 turn; // the clock costs as much as a small draw: one draw in sixteen is timed, for all of them
  const int timed = (++turn & 15u) == 0u;
  const u64 from = timed ? vk_target_now_us() : 0u;
  int occ = -1;
  int ok = 0;

  if (why && whySize)
  {
    why[0] = 0;
  }
  pthread_mutex_lock(&g_lock);
  t->c.draws++;
  if (!t->ready)
  {
    t->c.noTarget++;
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", t->why[0] ? t->why : "no target yet");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!b || !b->pipeline)
  {
    t->c.noPipeline++;
    if (why && whySize)
    {
      snprintf(why, whySize, "this state has no pipeline (the pipeline layer names why)");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!primCount)
  {
    pthread_mutex_unlock(&g_lock);
    return 0; // a draw of nothing draws nothing
  }
  count = primCount * size;
  if (slot_full(t) && t->cmdOpen)
  {
    // IW4x-32: this command buffer has no room left. Run what is recorded, and the draw goes on in the
    // next slot, in a pass that keeps the colour AND the depth the earlier draws wrote.
    t->cost.splits++;
    if (!submit_now(t, 0, why, whySize))
    {
      t->c.drawsRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
  }
  if (t->ds.kind == VK_TARGET_SURFACE && (t->rt.kind != VK_TARGET_MAIN || !b->writeMask) && !b->rt)
  {
    vk_rtx_caster(b, depth_pass(t), indexed, baseVertex, startIndex, primCount); // a shadow map's draw, perhaps
  }
  if (b->rt)
  {
    if (!vk_rtx_built() && ensure_cmd(t, why, whySize))
    {
      break_pass(t); // the frame's first lit draw: its shadow maps are drawn, so all that moves is known
      vk_rtx_build(t->cmd, t->tw, t->th);
    }
    if (!vk_rtx_live()) // it could not be built: the next draw's pipeline does without
    {
      t->c.drawsRefused++;
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    const VkViewport vp = shifted_viewport(t); // the rays start where the pixels are drawn

    vk_rtx_constants(b, &vp);
  }
  if (g_wounds.count)
  {
    wounds_watch(t, b);
  }
  write_srgb(t, b->srgbWrite);
  scissor_test(t, b->scissorTest);
  if (!begin_pass(t, why, whySize))
  {
    t->c.drawsRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (!write_set(t, b, &set, off))
  {
    t->c.drawsRefused++;
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  if (t->boundPipe != b->pipeline)
  {
    t->vkCmdBindPipeline(t->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b->pipeline);
    t->boundPipe = b->pipeline;
  }
  if (t->boundSet != set || t->boundOff[0] != off[0] || t->boundOff[1] != off[1])
  {
    t->vkCmdBindDescriptorSets(t->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_draw_pipeline_layout(), 0, 1,
                              &set, 2, off);
    t->boundSet = set;
    t->boundOff[0] = off[0];
    t->boundOff[1] = off[1];
  }
  if (b->rt && t->boundScene != vk_rtx_set())
  {
    t->boundScene = vk_rtx_set();
    t->vkCmdBindDescriptorSets(t->cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_draw_pipeline_layout(), 1, 1,
                              &t->boundScene, 0, NULL);
  }
  // The streams the pipeline's vertex layout names. A stream it names with no buffer behind it binds
  // the zeroed stand-in: the geometry keeps its shape and the counter says it happened.
  for (i = 0; i < b->nBind && i < VK_DRAW_MAX_STREAMS; i++)
  {
    if (b->bind[i].buffer)
    {
      if (b->bind[i].slot)
      {
        const u64 lo = b->bind[i].offset + (u64)b->firstVertex * b->bind[i].stride;

        note_used(t, b->bind[i].slot, lo, lo + (u64)b->numVertices * b->bind[i].stride);
      }
      buffers[i] = b->bind[i].buffer;
      offsets[i] = (VkDeviceSize)b->bind[i].offset;
    }
    else
    {
      buffers[i] = t->dummy;
      offsets[i] = 0u;
      t->c.noBuffers++;
    }
  }
  if (b->nBind > t->boundVb || memcmp(t->boundBuf, buffers, b->nBind * sizeof(buffers[0])) != 0 ||
      memcmp(t->boundBufAt, offsets, b->nBind * sizeof(offsets[0])) != 0)
  {
    t->vkCmdBindVertexBuffers(t->cmd, 0, b->nBind, buffers, offsets);
    memcpy(t->boundBuf, buffers, b->nBind * sizeof(buffers[0]));
    memcpy(t->boundBufAt, offsets, b->nBind * sizeof(offsets[0]));
    t->boundVb = b->nBind; // of the ones past these, nothing is known
  }
  if (!t->boundDyn || memcmp(t->boundBlend, b->blendConst, sizeof(t->boundBlend)) != 0)
  {
    t->vkCmdSetBlendConstants(t->cmd, b->blendConst);
    memcpy(t->boundBlend, b->blendConst, sizeof(t->boundBlend));
  }
  if (!t->boundDyn || t->boundStencil != b->stencilRef)
  {
    t->vkCmdSetStencilReference(t->cmd, VK_STENCIL_FRONT_AND_BACK, b->stencilRef);
    t->boundStencil = b->stencilRef;
  }
  // D3D9 names the bias as a depth, Vulkan as a count of the smallest steps of the format (2^-24 near
  // the far end, for the 24-bit and the float formats alike).
  if (!t->boundDyn || t->boundBias[0] != b->depthBias || t->boundBias[1] != b->slopeBias)
  {
    t->vkCmdSetDepthBias(t->cmd, b->depthBias * 16777216.0f, 0.0f, b->slopeBias);
    t->boundBias[0] = b->depthBias;
    t->boundBias[1] = b->slopeBias;
  }
  if (!t->boundDyn)
  {
    push_viewport_scissor(t); // later changes are recorded where the engine makes them
    t->boundDyn = 1;
  }
  if (indexed)
  {
    VkIndexType type;

    if (!b->indexBuffer)
    {
      t->c.noBuffers++;
      t->c.drawsRefused++;
      if (why && whySize)
      {
        snprintf(why, whySize, "an indexed draw with no index buffer behind SetIndices");
      }
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    if (b->indexSlot)
    {
      const u64 lo = b->indexOffset + (u64)startIndex * (b->indexFormat == D3DFMT_INDEX32 ? 4u : 2u);

      note_used(t, b->indexSlot, lo, lo + (u64)count * (b->indexFormat == D3DFMT_INDEX32 ? 4u : 2u));
    }
    if (b->indexFormat == D3DFMT_INDEX32)
    {
      type = VK_INDEX_TYPE_UINT32;
    }
    else if (b->indexFormat == D3DFMT_INDEX16)
    {
      type = VK_INDEX_TYPE_UINT16;
    }
    else
    {
      t->c.drawsRefused++;
      refuse("an index buffer whose D3D9 format is %u: not INDEX16 or INDEX32", b->indexFormat);
      if (why && whySize)
      {
        snprintf(why, whySize, "the index buffer's format is %u", b->indexFormat);
      }
      pthread_mutex_unlock(&g_lock);
      return 0;
    }
    // The draw's index range against the buffer's own byte count: a draw past the end is the
    // engine's bug, but a layer that names it is a layer a run can be read.
    if (b->indexBytes && (u64)startIndex + count > (u64)b->indexBytes / (type == VK_INDEX_TYPE_UINT32 ? 4u : 2u))
    {
      refuse("a draw of %u index(es) from %u in a %u byte index buffer", count, startIndex,
             b->indexBytes);
    }
    if (t->boundIndex != b->indexBuffer || t->boundIndexOffset != b->indexOffset ||
        t->boundIndexType != type)
    {
      t->vkCmdBindIndexBuffer(t->cmd, b->indexBuffer, b->indexOffset, type);
      t->boundIndex = b->indexBuffer;
      t->boundIndexOffset = b->indexOffset;
      t->boundIndexType = type;
    }
    occ = occ_begin(t);
    t->vkCmdDrawIndexed(t->cmd, count, 1, (int32_t)startIndex, (int32_t)baseVertex, 0);
  }
  else
  {
    occ = occ_begin(t);
    t->vkCmdDraw(t->cmd, count, 1, (int32_t)baseVertex, 0);
  }
  if (occ >= 0)
  {
    t->vkCmdEndQuery(t->cmd, t->slot[t->cur].occ, (u32)occ);
  }
  t->c.verts += count;
  /* IW4x-32: the draw count the IW4X32_VK line prints - bumped at the real vkCmdDrawIndexed /
   * vkCmdDraw above and nowhere else, as an atomic read-modify-write (vk_sys_bump). */
  vk_sys_bump(&t->c.drawsDrawn);
  if (timed)
  {
    t->cost.drawUs += (vk_target_now_us() - from) * 16u;
  }
  ok = 1;
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// ---- the frame back out to the host ----
// The render target's bytes, the way the DLL's shot channel and the frame gates ask for them:
// image -> staging buffer -> host, submitted and waited for, and the target put back into the layout
// its pass names. `dst` answers B8G8R8A8 bytes, which is what D3D9's A8R8G8B8 is in memory.
int vk_target_pixels(void* dst, u32 dstBytes, u32* got, char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  VkBufferImageCopy copy;
  VkImageSubresourceLayers sub;
  u32 need;
  int ok = 0;

  if (got)
  {
    *got = 0;
  }
  if (why && whySize)
  {
    why[0] = 0;
  }
  pthread_mutex_lock(&g_lock);
  if (!t->ready || !t->stage || !t->stageMap)
  {
    t->c.noTarget++;
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", t->why[0] ? t->why : "no target to read back");
    }
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  need = t->w * t->h * 4u;
  if (dstBytes > need)
  {
    dstBytes = need; // a surface bigger than the back buffer is not bigger than the back buffer
  }
  // The open frame is submitted first: the shot is taken inside RB_SwapBuffers, after EndScene and
  // before Present, so the frame the DLL asks for is the one that has just been recorded.
  if (!submit_now(t, 0, why, whySize) || !ensure_cmd(t, why, whySize))
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  // Poison the window the copy is about to write, so a copy that lands nothing is a fact the run can
  // see (the marker comes back) rather than a plausible-looking answer.
  memset(t->stageMap, VK_TARGET_MARKER, t->stageBytes);
  memset(&sub, 0, sizeof(sub));
  sub.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  sub.layerCount = 1;
  memset(&copy, 0, sizeof(copy));
  copy.imageSubresource = sub;
  copy.imageExtent.width = t->w;
  copy.imageExtent.height = t->h;
  copy.imageExtent.depth = 1u;
  t->vkCmdCopyImageToBuffer(t->cmd, t->colorImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, t->stage, 1,
                            &copy);
  barrier_image(t, t->colorImg, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  if (!submit_now(t, 1, why, whySize)) // waited: the CPU reads the copy on the next line
  {
    pthread_mutex_unlock(&g_lock);
    return 0;
  }
  flush_range(t, t->stageMem, 0, t->stageBytes);
  if (dst && dstBytes)
  {
    memcpy(dst, t->stageMap, dstBytes);
  }
  if (got)
  {
    *got = dstBytes;
  }
  t->c.readbacks++;
  t->c.readbackBytes += dstBytes;
  {
    int stillMarker = 1, i;

    for (i = 0; i < 64 && (u32)i < dstBytes; i++)
    {
      if (((const unsigned char*)t->stageMap)[i] != VK_TARGET_MARKER)
      {
        stillMarker = 0;
        break;
      }
    }
    if (stillMarker && dstBytes >= 64u)
    {
      t->c.readbackEmpty++; // every byte still the marker: the copy brought nothing back
    }
  }
  ok = 1;
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// IW4x-32: the picture as the window would show it: enlarged or shrunk by the very step a window with a swap chain
// gets (FSR 1 or the linear copy), then read back. Without it such a window got the small frame, scaled by Windows.
int vk_target_window_pixels(void* dst, u32 w, u32 h, char* why, size_t whySize)
{
  struct vk_target* t = &g_t;
  VkSemaphore done = VK_NULL_HANDLE;
  VkBufferImageCopy copy;
  int ok = 0;

  pthread_mutex_lock(&g_lock);
  if (t->ready && (g_win.w != w || g_win.h != h))
  {
    (void)all_done(t);
    vk_res_queue_idle(t->res);
    window_drop(t);
    if (make_image(t, w, h, &g_win.img, &g_win.mem, &g_win.view, VK_FORMAT_B8G8R8A8_UNORM,
                   VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT) &&
        make_host_buffer(t, &g_win.buf, &g_win.bufMem, &g_win.map, w * h * 4u, "the window's picture"))
    {
      g_win.w = w;
      g_win.h = h;
    }
    else
    {
      window_drop(t);
    }
  }
  pthread_mutex_unlock(&g_lock);
  if (!g_win.w || !vk_target_blit_to(g_win.img, VK_TARGET_SWAP_IMAGES, w, h, &done, why, whySize)) // waits for it
  {
    return 0;
  }
  pthread_mutex_lock(&g_lock);
  if (g_win.w == w && ensure_cmd(t, why, whySize))
  {
    barrier_image(t, g_win.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                  VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    memset(&copy, 0, sizeof(copy));
    copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    copy.imageSubresource.layerCount = 1;
    copy.imageExtent.width = w;
    copy.imageExtent.height = h;
    copy.imageExtent.depth = 1u;
    t->vkCmdCopyImageToBuffer(t->cmd, g_win.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_win.buf, 1, &copy);
    if (submit_now(t, 1, why, whySize))
    {
      flush_range(t, g_win.bufMem, 0, VK_WHOLE_SIZE);
      memcpy(dst, g_win.map, (size_t)w * h * 4u);
      ok = 1;
    }
  }
  pthread_mutex_unlock(&g_lock);
  return ok;
}

// ---- the report ----
// IW4x-32: an occlusion query of the engine: its number (+ 1; 0 = no room), where it begins and ends,
// and the pixels it last counted. The answer is a frame or two old and never waits for the GPU.
u32 vk_target_occ_new(void)
{
  u32 i = 0;

  pthread_mutex_lock(&g_lock);
  while (i < VK_TARGET_OCC_IDS && g_t.occTaken[i])
  {
    i++;
  }
  if (i < VK_TARGET_OCC_IDS)
  {
    g_t.occTaken[i] = 1;
    g_t.occPixels[i] = 0;
    g_t.occCount = g_t.occCount > i ? g_t.occCount : i + 1u;
  }
  pthread_mutex_unlock(&g_lock);
  return i < VK_TARGET_OCC_IDS ? i + 1u : 0u;
}

// Resets the occupancy status for a given target ID, ensuring thread safety during the process.
void vk_target_occ_free(u32 id)
{
  if (!id || id > VK_TARGET_OCC_IDS)
  {
    return;
  }
  pthread_mutex_lock(&g_lock);
  g_t.occTaken[id - 1u] = 0;
  if (g_t.occOpen == id)
  {
    g_t.occOpen = 0;
  }
  pthread_mutex_unlock(&g_lock);
}

// Manages the state of an occupied target ID, ensuring thread safety via a mutex.
void vk_target_occ_issue(u32 id, int begin)
{
  if (!id || id > VK_TARGET_OCC_IDS)
  {
    return;
  }
  pthread_mutex_lock(&g_lock);
  if (begin)
  {
    g_t.occOpen = id;
  }
  else
  {
    if (g_t.occOpen == id)
    {
      g_t.occOpen = 0;
    }
    g_t.slot[g_t.cur].occEnded[id - 1u] = 1;
  }
  pthread_mutex_unlock(&g_lock);
}

// Retrieves the occupied pixel count for a given target ID, using a mutex to ensure thread safety.
u32 vk_target_occ_pixels(u32 id)
{
  u32 n;

  pthread_mutex_lock(&g_lock);
  n = id && id <= VK_TARGET_OCC_IDS ? g_t.occPixels[id - 1u] : 0u;
  pthread_mutex_unlock(&g_lock);
  return n;
}

// Prints a detailed report of the current state of the rendering target using global statistics.
void vk_target_report(void)
{
  struct vk_target* t = &g_t;
  const struct vk_target_counts* c = &t->c;

  pthread_mutex_lock(&g_lock);
  printf("vkdev target %s %ux%u: opens %u refused %u resizes %u | passes %u/%u clears %u (z %u) | "
         "draws "
         "%u drawn %u refused %u (no target %u, no pipeline %u, no buffer %u, no slots %u) verts %u "
         "| submits %u "
         "bad %u | read-backs %u bytes %u empty %u | up %u staged %u byte(s) | samplers %u sets %u "
         "white %u | entry points %u/%u",
         t->ready ? "live" : "NOT MADE", t->w, t->h, c->opens, c->openRefused, c->resizes,
         c->begins, c->ends, c->clears, c->clearsZ, c->draws, c->drawsDrawn, c->drawsRefused,
         c->noTarget,
         c->noPipeline, c->noBuffers, c->noSlots, c->verts, c->submits, c->badSubmits, c->readbacks,
         c->readbackBytes, c->readbackEmpty, c->upStaged, c->upBytes, c->samplers, c->sets,
         c->missingTex, t->resolved, t->wanted);
  if (t->why[0])
  {
    printf(" why \"%s\"", t->why);
  }
  printf("\n");
  fflush(stdout);
  pthread_mutex_unlock(&g_lock);
}

// Copies the global target cost value into the provided output structure.
void vk_target_cost(struct vk_target_cost* out)
{
  pthread_mutex_lock(&g_lock);
  *out = g_t.cost;
  pthread_mutex_unlock(&g_lock);
}

// Copies the global target count to the provided output structure.
void vk_target_counts(struct vk_target_counts* out)
{
  pthread_mutex_lock(&g_lock);
  if (out)
  {
    *out = g_t.c;
  }
  pthread_mutex_unlock(&g_lock);
}

// Reads the value of a shared ready flag protected by a mutex.
int vk_target_ready(void)
{
  int r;

  pthread_mutex_lock(&g_lock);
  r = g_t.ready;
  pthread_mutex_unlock(&g_lock);
  return r;
}

// Returns the string stored in the global structure member why.
const char* vk_target_why(void)
{
  return g_t.why;
}

// Retrieves the current width of the target using a mutex to prevent race conditions.
u32 vk_target_width(void)
{
  u32 w;

  pthread_mutex_lock(&g_lock);
  w = g_t.w;
  pthread_mutex_unlock(&g_lock);
  return w;
}

// Retrieves the current target height using a mutex to protect shared data access.
u32 vk_target_height(void)
{
  u32 h;

  pthread_mutex_lock(&g_lock);
  h = g_t.h;
  pthread_mutex_unlock(&g_lock);
  return h;
}
