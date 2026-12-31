// IW4x-32: vk_present_framegen.c - the MVFG slot pair, the scene capture, and the ordered present.
// vk_present_framegen.h is the contract; this file is the machine that keeps it.
//

#include "vk_present_framegen.h"

#include "backend/vk_res.h"
#include "backend/vk_target.h"
#include "post/mvfg_vk.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

// IW4x-32: the signed word of VkOffset2D/VkImageBlit. win32.h gives this tree u8/u16 and vk_win32.h
// u32/u64, and the x64 build died on "'s32': undeclared identifier" for the blit regions (the C17
// MSVC pass, task-runs fgen p2 round 1); the loader's Linux header has its own s32, the Windows
// line was left without one. Spelled here, by the only unit that asks for it, rather than in the
// shared header every other source reads.
typedef int32_t s32;

// Every entry point this file calls, resolved against the device the resource layer owns under the
// name the driver exports it - the list-and-count discipline vk_target.c uses, so a driver that
// does not answer a call names itself here instead of at the first blit.
#define VK_FG_COMMANDS(V)                                                                                      \
  V(vkCreateImage) V(vkDestroyImage) V(vkGetImageMemoryRequirements) V(vkAllocateMemory) V(vkFreeMemory)       \
  V(vkBindImageMemory) V(vkCreateImageView) V(vkDestroyImageView) V(vkCmdPipelineBarrier)                      \
  V(vkCmdBlitImage) V(vkCreateCommandPool) V(vkDestroyCommandPool) V(vkAllocateCommandBuffers)                 \
  V(vkFreeCommandBuffers) V(vkBeginCommandBuffer) V(vkResetCommandBuffer) V(vkEndCommandBuffer)                 \
  V(vkQueueSubmit) V(vkQueueWaitIdle) V(vkQueuePresentKHR)

struct vk_fg_fn
{
#define VK_FG_FIELD(V) PFN_##V V;
  VK_FG_COMMANDS(VK_FG_FIELD)
#undef VK_FG_FIELD
};

// One scene target set: the picture, its depth and its motion, in SHADER_READ_ONLY_OPTIMAL once
// filled (mvfg_vk.h's input contract). The picture and the motion view are TWO VIEWS OF ONE IMAGE
// - mvfg samples the picture filtered and fetches the vectors unfiltered - and the capture is one
// blit of the 3D pixels, not two.
struct vk_fg_side
{
  VkImage pic;
  VkDeviceMemory picMem;
  VkImageView picSrgb; // what frameA/frameB sample
  VkImageView picVec;  // the same texels UNORM-read: the colour-as-vectors source
  VkImage dep;
  VkDeviceMemory depMem;
  VkImageView depView; // DEPTH aspect, sampled without comparison: .x is the depth
  int filled;          // a capture has landed in it (and every read of it has been waited for)
};

struct vk_fg
{
  struct vk_fg_fn fn;

  int enabled;   // r_framegen mvfg, told to us by SceneUpscale::SyncFrameGenScene
  int pairReady; // two scene sets, the output and the generator stand for the current extent
  char why[200]; // what stopped pairReady, in the words the status line carries

  u32 w, h; // the target extent the pair was built for
  VkFormat depthFormat;

  struct vk_fg_side side[2];
  VkImage out; // the generated frame: RGBA8 storage, output size
  VkDeviceMemory outMem;
  VkImageView outView;

  struct iw4x32_mvfg_vk mvfg;
  int mvfgReady;

  // one command buffer of our own, submitted and waited inside this file, never held across an
  // engine call. The swap-chain image the generated frame goes onto is acquired and passed in by
  // vkwin_frame.c - the swap chain and its image list are that file's, and an image is only ours
  // to write once the acquire of it has been waited (the discipline vkwin_frame follows).
  VkCommandPool cmdPool;
  VkCommandBuffer cmd;

  // the per-frame latches (reset in begin())
  int sceneW, sceneH; // the last viewport smaller than the target this frame
  int pendCap;        // a scaled 3D view was seen and not captured yet
  int capThisFrame;   // this frame's scene was captured (it is a candidate B of a pair)
  int clearZ1;        // a depth Clear of EXACTLY the engine's 1.0 was seen this frame

  // the pair bookkeeping: captures are captureSeq 1, 2, 3... and capture k went into slot k % 2.
  // capFrame/capFramePrev are the engine frame numbers the two most recent captures landed on:
  // a pair is fresh only when they are consecutive (the cut check, header).
  u64 captureSeq;
  u64 capFrame;
  u64 capFramePrev;

  u64 presented; // engine frames that reached Present with a target (the generator's clock)
  int pendWanted; // pre_submit answered 1 for this present
  u64 intervalMs; // the engine's rendered-frame interval, smoothed, between its presents
  u64 lastPresentMs; // the clock's own last sample (fg_clock)
  int clearZ0;     // a depth Clear of EXACTLY 0.0 was seen this frame: the engine's far end is 0,
                   // which is a reversed range - mvfg's F_DEPTH_INVERTED
  u32 gens, resets, refuses;
  u32 capW, capH; // the last capture's scene rect, for the status line
};

static struct vk_fg g;

// The pair itself is only built and torn down at CreateDevice/Reset, on the thread the engine
// draws on; the settings side asks pair_ready from anywhere. One lock over both, never taken
// across anything but this file's Vulkan calls.
static SRWLOCK g_fgLock = SRWLOCK_INIT;

#define VK_FG_WAIT_NS 1000000000ull // one second: no acquire or fence wait of ours may hang the render thread

// Formats and writes a string to the why field of the vk_fg structure using variable arguments.
static void fg_say(struct vk_fg* f, const char* fmt, ...)
{
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(f->why, sizeof(f->why), fmt, ap);
  va_end(ap);
}

// ---- the ring ----

// Cleans up allocated Vulkan image views, images, and memory associated with a side structure.
static void fg_drop_side(struct vk_fg* f, VkDevice dev, struct vk_fg_side* s)
{
  if (s->picVec)
  {
    f->fn.vkDestroyImageView(dev, s->picVec, VK_NULL_HANDLE);
  }
  if (s->picSrgb)
  {
    f->fn.vkDestroyImageView(dev, s->picSrgb, VK_NULL_HANDLE);
  }
  if (s->pic)
  {
    f->fn.vkDestroyImage(dev, s->pic, VK_NULL_HANDLE);
  }
  if (s->picMem)
  {
    f->fn.vkFreeMemory(dev, s->picMem, VK_NULL_HANDLE);
  }
  if (s->depView)
  {
    f->fn.vkDestroyImageView(dev, s->depView, VK_NULL_HANDLE);
  }
  if (s->dep)
  {
    f->fn.vkDestroyImage(dev, s->dep, VK_NULL_HANDLE);
  }
  if (s->depMem)
  {
    f->fn.vkFreeMemory(dev, s->depMem, VK_NULL_HANDLE);
  }
  memset(s, 0, sizeof(*s));
}

// Everything the ring owns, freed (safe before anything was built, safe twice). Called with the
// ring's lock held and after the entry points were resolved.
static void fg_close_ring(struct vk_fg* f)
{
  struct vk_res* res = vk_res_existing();
  VkDevice dev = res ? vk_res_device_handle(res) : VK_NULL_HANDLE;

  if (!dev || !f->fn.vkDestroyImage)
  {
    memset(&f->mvfg, 0, sizeof(f->mvfg));
    memset(f->side, 0, sizeof(f->side));
    f->mvfgReady = 0;
    f->pairReady = 0;
    return;
  }
  // everything the generator may still be reading must be idle here: every record of ours is
  // submitted AND waited inside vk_framegen_show, and the engine's submit is waited too, so by the
  // time a Reset reaches this point the queue holds nothing of ours.
  if (f->fn.vkQueueWaitIdle)
  {
    // IW4x-32 (mvfg p3): a breadcrumb before a wait that can outlive its reason - if a first mvfg
    // run ever sits in this QueueWaitIdle, the console says so instead of stopping mid-sentence.
    printf("vkframegen: closing the ring, waiting the queue\n");
    fflush(stdout);
    vk_res_queue_idle(res);
  }
  if (f->mvfgReady)
  {
    iw4x32_mvfg_vk_close(&f->mvfg);
    f->mvfgReady = 0;
  }
  if (f->cmd && f->cmdPool)
  {
    f->fn.vkFreeCommandBuffers(dev, f->cmdPool, 1u, &f->cmd);
    f->cmd = VK_NULL_HANDLE;
  }
  if (f->cmdPool)
  {
    f->fn.vkDestroyCommandPool(dev, f->cmdPool, VK_NULL_HANDLE);
    f->cmdPool = VK_NULL_HANDLE;
  }
  if (f->outView)
  {
    f->fn.vkDestroyImageView(dev, f->outView, VK_NULL_HANDLE);
  }
  if (f->out)
  {
    f->fn.vkDestroyImage(dev, f->out, VK_NULL_HANDLE);
  }
  if (f->outMem)
  {
    f->fn.vkFreeMemory(dev, f->outMem, VK_NULL_HANDLE);
  }
  fg_drop_side(f, dev, &f->side[0]);
  fg_drop_side(f, dev, &f->side[1]);
  f->outView = VK_NULL_HANDLE;
  f->out = VK_NULL_HANDLE;
  f->outMem = VK_NULL_HANDLE;
  f->pairReady = 0;
  f->pendWanted = 0;
}

// One extent-sized image + memory + one or two views. `usage` says what it is for; `v1` (with
// `format1`) adds the second view of the same texels - the UNORM read the colour-as-vectors
// capture and the motion binding share.
static int fg_make_image(struct vk_fg* f, struct vk_res* res, VkImage* img, VkDeviceMemory* mem, VkFormat format,
                         VkImageUsageFlags usage, VkImageAspectFlags aspect0, VkImageView* v0, VkFormat format1,
                         VkImageView* v1, const char* what)
{
  VkImageCreateInfo ii;
  VkImageViewCreateInfo vi;
  VkMemoryRequirements req;
  VkMemoryAllocateInfo mai;
  u32 type = 0;

  memset(&ii, 0, sizeof(ii));
  ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ii.imageType = VK_IMAGE_TYPE_2D;
  ii.format = format;
  ii.extent.width = f->w;
  ii.extent.height = f->h;
  ii.extent.depth = 1u;
  ii.mipLevels = 1u;
  ii.arrayLayers = 1u;
  ii.samples = VK_SAMPLE_COUNT_1_BIT;
  ii.tiling = VK_IMAGE_TILING_OPTIMAL;
  ii.usage = usage;
  ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (f->fn.vkCreateImage(vk_res_device_handle(res), &ii, VK_NULL_HANDLE, img) != VK_SUCCESS)
  {
    fg_say(f, "the device refused an image for %s at %ux%u", what, f->w, f->h);
    return 0;
  }
  f->fn.vkGetImageMemoryRequirements(vk_res_device_handle(res), *img, &req);
  memset(&mai, 0, sizeof(mai));
  mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  mai.allocationSize = req.size;
  if (!vk_res_pick_memory(res, &req, 0u, &type) ||
      f->fn.vkAllocateMemory(vk_res_device_handle(res), &mai, VK_NULL_HANDLE, mem) != VK_SUCCESS ||
      f->fn.vkBindImageMemory(vk_res_device_handle(res), *img, *mem, 0) != VK_SUCCESS)
  {
    fg_say(f, "the device has no memory for %s at %ux%u", what, f->w, f->h);
    f->fn.vkDestroyImage(vk_res_device_handle(res), *img, VK_NULL_HANDLE);
    *img = VK_NULL_HANDLE;
    *mem = VK_NULL_HANDLE;
    return 0;
  }
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = *img;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange.aspectMask = aspect0;
  vi.subresourceRange.levelCount = 1u;
  vi.subresourceRange.layerCount = 1u;
  if (f->fn.vkCreateImageView(vk_res_device_handle(res), &vi, VK_NULL_HANDLE, v0) != VK_SUCCESS)
  {
    fg_say(f, "the device refused the first view of %s", what);
    return 0;
  }
  if (v1)
  {
    vi.format = format1;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    if (f->fn.vkCreateImageView(vk_res_device_handle(res), &vi, VK_NULL_HANDLE, v1) != VK_SUCCESS)
    {
      fg_say(f, "the device refused the motion view of %s", what);
      return 0;
    }
  }
  return 1;
}

// Build (or rebuild for a new extent) everything the pair owns. Lock NOT held: the one place the
// ring is created, from vk_framegen_scene_open (the engine's CreateDevice/Reset, with the extent)
// and from vk_framegen_set_enabled (a r_framegen mvfg that arrived after the device came up - on
// the extent scene_open recorded then).
static int fg_try_open(u32 width, u32 height, char* why, size_t whySize)
{
  struct vk_fg* f = &g;
  struct vk_res* res = vk_res_existing();
  VkFormatProperties props;
  struct iw4x32_mvfg_vk_device dev;
  char err[200] = "";
  int ok = 0;

  if (why && whySize)
  {
    why[0] = 0;
  }
  if (!res)
  {
    fg_say(f, "no Vulkan device yet (the resource layer never came up)");
    return 0;
  }

  AcquireSRWLockExclusive(&g_fgLock);

#define VK_FG_ASK(V)                                                                                           \
  f->fn.V = (PFN_##V) vk_res_device_proc_addr(res)(vk_res_device_handle(res), #V);                             \
  if (!f->fn.V)                                                                                                \
  {                                                                                                            \
    fg_say(f, "the device answers no %s", #V);                                                                 \
    goto done;                                                                                                 \
  }
  VK_FG_COMMANDS(VK_FG_ASK)
#undef VK_FG_ASK

  if (!width || !height)
  {
    fg_say(f, "the target extent is 0");
    goto done;
  }
  if (f->pairReady && f->w == width && f->h == height)
  {
    ok = 1; // the same extent: the pair it has
    goto done;
  }
  // A new extent is vid_restart's own cut: the ring is rebuilt, the history dies with it.
  fg_close_ring(f);
  f->w = width;
  f->h = height;
  f->depthFormat = vk_target_depth_format();
  if (!f->depthFormat)
  {
    fg_say(f, "the target layer names no depth format");
    goto done;
  }
  // The depth format must be blittable AND sampleable (the slot's depth view); the picture and the
  // output must take their usage. Both questions asked, both answered out loud if refused.
  if (!vk_res_format_properties(res, f->depthFormat, &props) ||
      !(props.optimalTilingFeatures & (VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)))
  {
    fg_say(f, "the scene depth cannot be blitted and sampled at the same time");
    goto done;
  }

  // Two sets (mvfg_vk.h: two of each kind cover every frame with no history copies) and one output.
  if (!fg_make_image(f, res, &f->side[0].pic, &f->side[0].picMem, VK_FORMAT_B8G8R8A8_SRGB,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &f->side[0].picSrgb, VK_FORMAT_R8G8B8A8_UNORM, &f->side[0].picVec,
                     "scene picture A"))
  {
    goto done;
  }
  if (!fg_make_image(f, res, &f->side[0].dep, &f->side[0].depMem, f->depthFormat,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &f->side[0].depView, (VkFormat)0, VK_NULL_HANDLE, "scene depth A"))
  {
    goto done;
  }
  if (!fg_make_image(f, res, &f->side[1].pic, &f->side[1].picMem, VK_FORMAT_B8G8R8A8_SRGB,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, &f->side[1].picSrgb, VK_FORMAT_R8G8B8A8_UNORM, &f->side[1].picVec,
                     "scene picture B"))
  {
    goto done;
  }
  if (!fg_make_image(f, res, &f->side[1].dep, &f->side[1].depMem, f->depthFormat,
                     VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, &f->side[1].depView, (VkFormat)0, VK_NULL_HANDLE, "scene depth B"))
  {
    goto done;
  }
  if (!fg_make_image(f, res, &f->out, &f->outMem, IW4X32_MVFG_OUTPUT_FORMAT,
                     VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                     &f->outView, (VkFormat)0, VK_NULL_HANDLE, "the generated frame"))
  {
    goto done;
  }

  memset(&dev, 0, sizeof(dev));
  dev.gipa = vk_res_instance_proc_addr(res);
  dev.instance = vk_res_instance_handle(res);
  dev.physical = vk_res_physical_handle(res);
  dev.device = vk_res_device_handle(res);
  if (!iw4x32_mvfg_vk_init(&f->mvfg, &dev, width, height, width, height, err, sizeof(err)))
  {
    fg_say(f, "the generator refused this machine: %s", err[0] ? err : "no reason named");
    goto done;
  }
  if (!iw4x32_mvfg_vk_output(&f->mvfg, 0, f->outView, err, sizeof(err)))
  {
    fg_say(f, "the generator refused its output: %s", err[0] ? err : "no reason named");
    goto done;
  }
  f->mvfgReady = 1;
  f->pairReady = 1;
  f->why[0] = 0;
  f->captureSeq = 0ull;
  f->capFrame = 0ull;
  f->capFramePrev = 0ull;
  f->pendWanted = 0;
  printf("vkframegen pair ready at %ux%u: two scene sets, colour-as-vectors, one generated frame\n", width, height);
  fflush(stdout);
  ok = 1;

done:
  if (!ok)
  {
    // IW4x-32 (mvfg p3): the refusal must reach the console even when nothing asks the status line
    // afterwards - it names the stage the pair died in, which is the question of the first hang.
    printf("vkframegen refused: %s\n", f->why[0] ? f->why : "nothing named");
    fflush(stdout);
    // a half-built ring is worse than none: whatever stands must be freeable by the next open
    if (f->fn.vkDestroyImage)
    {
      fg_close_ring(f);
    }
    if (why && whySize)
    {
      snprintf(why, whySize, "%s", f->why);
    }
  }
  ReleaseSRWLockExclusive(&g_fgLock);
  return ok;
}

// Initializes the frame generation system, printing status and setting dimensions if the feature is disabled.
int vk_framegen_scene_open(u32 width, u32 height, char* why, size_t whySize)
{
  if (why && whySize)
  {
    why[0] = 0;
  }
  // IW4x-32 (mvfg p3): CreateDevice/Reset are rare and the first mvfg run hung among them - say
  // the visit and the extent out loud, off or not.
  printf("vkframegen scene_open %ux%u (%s)\n", width, height, g.enabled ? "on" : "off");
  fflush(stdout);
  if (!g.enabled)
  {
    // r_framegen off costs NO Vulkan object (task item 1). The extent is still recorded, off or
    // not: the engine is the only source of it, and a player who turns the generator on between
    // two CreateDevice calls gets the pair at once instead of at the next vid_restart.
    AcquireSRWLockExclusive(&g_fgLock);
    if (!g.pairReady)
    {
      g.w = width;
      g.h = height;
    }
    fg_say(&g, "off");
    ReleaseSRWLockExclusive(&g_fgLock);
    return 0;
  }
  return fg_try_open(width, height, why, whySize);
}

// ---- the setting ----

// Sets the frame generation state, calling fg_close_ring if disabling and attempting to open the generator if
// enabling after device setup.
void vk_framegen_set_enabled(int want)
{
  want = want ? 1 : 0;

  AcquireSRWLockExclusive(&g_fgLock);
  if (want == g.enabled)
  {
    ReleaseSRWLockExclusive(&g_fgLock);
    return;
  }
  g.enabled = want;
  if (!want && g.pairReady)
  {
    // off means off: nothing of the generator's stands on the device while it is (fg_close_ring
    // waits the queue first; every record of ours is submitted AND waited inside vk_framegen_show,
    // so this only ever waits the engine's own work).
    fg_close_ring(&g);
  }
  ReleaseSRWLockExclusive(&g_fgLock);
  if (want && !g.pairReady && g.w && g.h)
  {
    // turned on after the device came up: scene_open ran disabled and left the extent behind.
    // Built here, once, on the settings path - never per frame.
    fg_try_open(g.w, g.h, NULL, 0);
  }
}

// Returns the boolean state indicating whether frame generation is enabled.
int vk_framegen_enabled(void)
{
  return g.enabled;
}

// Returns the boolean state indicating if a pair is ready for frame generation.
int vk_framegen_pair_ready(void)
{
  return g.pairReady;
}

// Returns why frame generation is not running.
const char* vk_framegen_why(void)
{
  return g.why;
}

// ---- the frame's latches ----

// Resets capture state variables if the number of submits changes from the last call.
void vk_framegen_begin(u32 submits)
{
  // submits moves at Present, so a change means a new engine frame; a second or third BeginScene
  // inside one frame (the engine opens several scenes) must NOT reset a capture already recorded.
  static u32 lastSubmits;

  if (submits == lastSubmits)
  {
    return;
  }
  lastSubmits = submits;
  g.pendCap = 0;
  g.capThisFrame = 0;
  g.clearZ1 = 0;
  g.clearZ0 = 0;
}

// Sets global flags based on whether the provided depth value is one or zero.
void vk_framegen_clear_z(float z)
{
  // The engine's Clear z IS its far end: 1.0 is a standard D3D9 depth range (mvfg reads it as
  // rz = 1 - depth, its own rz_of does that for !F_DEPTH_INVERTED), 0.0 is a reversed one. Read,
  // never assumed - and re-read every frame, so a mode change lands on the very next pair.
  if (z == 1.0f)
  {
    g.clearZ1 = 1;
  }
  if (z == 0.0f)
  {
    g.clearZ0 = 1;
  }
}

// Checks if the given viewport dimensions are within the valid boundaries for frame generation processing.
int vk_framegen_viewport_is_boundary(u32 w, u32 h)
{
  struct vk_fg* f = &g;

  if (!f->enabled || !f->pairReady || !f->w)
  {
    return 0;
  }
  if (w && h && w < f->w && h < f->h)
  {
    // The scaled 3D view. Remember the LAST one: the engine runs other passes at other sizes too
    // (bloom composites full-frame on the RX 9070 trace), and the one right before the UI
    // boundary is the scene that goes to the window.
    f->sceneW = (int)w;
    f->sceneH = (int)h;
    f->pendCap = 1;
    return 0;
  }
  return f->pendCap && !f->capThisFrame && (w >= f->w || h >= f->h);
}

// ---- the capture ----

// Inserts a pipeline barrier to synchronize image layout and access between rendering stages.
static void fg_barrier(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect, VkImageLayout from,
                       VkImageLayout to, VkAccessFlags srcAccess, VkAccessFlags dstAccess,
                       VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
{
  VkImageMemoryBarrier b;

  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = srcAccess;
  b.dstAccessMask = dstAccess;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange.aspectMask = aspect;
  b.subresourceRange.levelCount = 1u;
  b.subresourceRange.layerCount = 1u;
  g.fn.vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, 1u, &b);
}

// Records the current frame's color and depth attachments into a capture structure for later use.
int vk_framegen_capture_record(void* cmd_)
{
  struct vk_fg* f = &g;
  VkCommandBuffer cmd = (VkCommandBuffer)cmd_;
  struct vk_fg_side* s;
  VkImage color = vk_target_color_image();
  VkImage depth = vk_target_depth_image();
  VkImageBlit region;
  unsigned int slot;
  u32 rx, ry, mx, my;

  if (!f->enabled || !f->pairReady || !cmd || !color || !depth || !f->pendCap || f->capThisFrame || f->sceneW <= 0 ||
      f->sceneH <= 0)
  {
    return 0;
  }
  rx = (f->w - (u32)f->sceneW) / 2u;
  ry = (f->h - (u32)f->sceneH) / 2u;
  mx = f->w - (u32)f->sceneW - rx; // the right margin: the engine shrinks about the centre, so the
  my = f->h - (u32)f->sceneH - ry;  // margins are equal to the rounding pixel the scale introduces
  if (rx > mx + 1u || mx > rx + 1u || ry > my + 1u || my > ry + 1u)
  {
    // A view that is not centred cannot carry the scale-origin trick (and we have never seen one:
    // r_scaleViewport grows about the centre). This frame is simply not a pair; the reason stands
    // in vk_framegen_why for the status line.
    f->refuses++;
    fg_say(f, "the scaled view is not centred: no colour-as-vectors capture of it");
    f->pendCap = 0;
    return 0;
  }

  slot = (unsigned int)(f->captureSeq & 1ull);
  s = &f->side[slot];

  // The picture: attachment -> TRANSFER_SRC -> back; the slot's own layout -> TRANSFER_DST ->
  // SHADER_READ_ONLY (where mvfg's contract says the inputs live, and where they stay until the
  // next capture of this slot asks for TRANSFER_DST again).
  //
  // The destination is the SCALE ORIGIN: the view's top-left becomes texel (0,0), the margins
  // hang off both sides equally (1/256-texel fixed point), so a point that moved across the
  // scaled view carries its colour across the ring with the same displacement - which is the
  // whole colour-as-vectors rule (header), true at the edges too.
  fg_barrier(cmd, color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  memset(&region, 0, sizeof(region));
  region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.srcSubresource.layerCount = 1u;
  region.srcOffsets[0].x = (s32)rx;
  region.srcOffsets[0].y = (s32)ry;
  region.srcOffsets[1].x = (s32)(rx + (u32)f->sceneW);
  region.srcOffsets[1].y = (s32)(ry + (u32)f->sceneH);
  region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.dstSubresource.layerCount = 1u;
  region.dstOffsets[0].x = -((s32)rx << 8);
  region.dstOffsets[0].y = -((s32)ry << 8);
  region.dstOffsets[1].x = ((s32)((u32)f->sceneW + rx)) << 8;
  region.dstOffsets[1].y = ((s32)((u32)f->sceneH + ry)) << 8;
  if (s->filled)
  {
    fg_barrier(cmd, s->pic, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  }
  else
  {
    fg_barrier(cmd, s->pic, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               0u, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  }
  f->fn.vkCmdBlitImage(cmd, color, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->pic, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1u, &region, VK_FILTER_NEAREST);
  fg_barrier(cmd, s->pic, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

  // The depth: the whole extent at its natural position. mvfg fetches depth by render-pixel
  // coordinate and the scene's depth already lives at its natural attachment texels; coords the
  // 3D view never wrote hold the cleared far value, which every one of mvfg's depth rules already
  // treats as "no data" - never as a fake near.
  fg_barrier(cmd, depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
             VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
             VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  memset(&region, 0, sizeof(region));
  region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
  region.srcSubresource.layerCount = 1u;
  region.srcOffsets[1].x = (s32)f->w;
  region.srcOffsets[1].y = (s32)f->h;
  region.dstSubresource = region.srcSubresource;
  region.dstOffsets[1] = region.srcOffsets[1];
  if (s->filled)
  {
    fg_barrier(cmd, s->dep, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  }
  else
  {
    fg_barrier(cmd, s->dep, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               0u, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  }
  f->fn.vkCmdBlitImage(cmd, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s->dep, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1u, &region, VK_FILTER_NEAREST);
  fg_barrier(cmd, s->dep, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
             VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);

  // the attachments go back to exactly the layouts the engine's next draw expects
  fg_barrier(cmd, color, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
             VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  fg_barrier(cmd, depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
             VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
             VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
             VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT);

  s->filled = 1;
  f->capFramePrev = f->capFrame;
  f->capFrame = f->presented + 1ull; // the engine frame being presented is the next one counted
  f->captureSeq++;
  f->capThisFrame = 1;
  f->pendCap = 0;
  f->capW = (u32)f->sceneW;
  f->capH = (u32)f->sceneH;
  return 1;
}

// ---- the present ----

// The engine's clock: a smoothed interval between its presents (measured in pre_submit, so it
// includes whatever the present path did between the engine's own frames). One sample is no
// interval; a four-second pause is not a frame time either.
static void fg_clock(struct vk_fg* f)
{
  u64 now = GetTickCount64();

  if (f->lastPresentMs && now > f->lastPresentMs)
  {
    u64 d = now - f->lastPresentMs;

    if (d > 4000ull)
    {
      d = 4000ull;
    }
    f->intervalMs = f->intervalMs ? (f->intervalMs + d) / 2ull : d;
  }
  f->lastPresentMs = now;
}

// Checks if frame generation is active and if a capture occurred to determine if a frame should be presented for
// generation.
int vk_framegen_pre_submit(void)
{
  struct vk_fg* f = &g;

  if (!f->enabled || !f->pairReady)
  {
    return 0;
  }
  // A frame ends without a capture while the previous one had it: the 3D view was hidden (a map
  // load's black frames, a killcam's or spectator's switch, the menu between rounds). Count the
  // cut; the pair it broke is simply never recorded, and the next consecutive pair carries
  // noHistory so the first generated frame after the cut is B as-is (mvfg's show-b case).
  if (!f->capThisFrame && f->presented == f->capFrame)
  {
    f->resets++;
  }
  f->pendWanted = f->capThisFrame && f->captureSeq >= 2ull;
  f->presented++; // the engine's clock: one more frame reached Present with a target
  fg_clock(f);
  return f->pendWanted;
}

// Allocates and initializes a command pool and a primary command buffer if they do not already exist.
static int fg_ensure_cmd(struct vk_fg* f, struct vk_res* res, char* why, size_t whySize)
{
  VkCommandBufferAllocateInfo ai;

  if (f->cmd)
  {
    return 1;
  }
  if (!f->cmdPool)
  {
    VkCommandPoolCreateInfo ci;

    memset(&ci, 0, sizeof(ci));
    ci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = vk_res_queue_family(res);
    if (f->fn.vkCreateCommandPool(vk_res_device_handle(res), &ci, VK_NULL_HANDLE, &f->cmdPool) != VK_SUCCESS)
    {
      if (why && whySize)
      {
        snprintf(why, whySize, "the device refused the generator's command pool");
      }
      return 0;
    }
  }
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = f->cmdPool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1u;
  if (f->fn.vkAllocateCommandBuffers(vk_res_device_handle(res), &ai, &f->cmd) != VK_SUCCESS)
  {
    f->cmd = VK_NULL_HANDLE;
    if (why && whySize)
    {
      snprintf(why, whySize, "the device refused the generator's command buffer");
    }
    return 0;
  }
  return 1;
}

// One-shot: begin a fresh command buffer into `out` or say why not.
static int fg_begin_cmd(struct vk_fg* f, struct vk_res* res, const char* what, char* why, size_t whySize)
{
  VkCommandBufferBeginInfo bi;

  if (!fg_ensure_cmd(f, res, why, whySize))
  {
    return 0;
  }
  if (f->fn.vkResetCommandBuffer(f->cmd, 0u) != VK_SUCCESS)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "%s refused to reset", what);
    }
    return 0;
  }
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (f->fn.vkBeginCommandBuffer(f->cmd, &bi) != VK_SUCCESS)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "%s refused to begin", what);
    }
    return 0;
  }
  return 1;
}

// Submits the command buffer, waits for the queue to idle, and returns success status, which is needed to finalize
// frame generation submission.
static int fg_end_submit_wait(struct vk_fg* f, struct vk_res* res, const char* what, char* why, size_t whySize)
{
  VkQueue queue;
  VkSubmitInfo si;
  int ok;

  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1u;
  si.pCommandBuffers = &f->cmd;
  queue = vk_res_queue_handle(res); // before the lock: it takes the resource lock (see vkwin_frame.c)
  vk_res_queue_lock(); // IW4x-32: the loading thread submits on this queue too
  ok = f->fn.vkEndCommandBuffer(f->cmd) == VK_SUCCESS &&
       f->fn.vkQueueSubmit(queue, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS &&
       f->fn.vkQueueWaitIdle(queue) == VK_SUCCESS;
  vk_res_queue_unlock();
  if (!ok)
  {
    if (why && whySize)
    {
      snprintf(why, whySize, "%s did not complete", what);
    }
    return 0;
  }
  return 1;
}

// The blit of the generated frame onto an acquired swap-chain image, ending that image in
// PRESENT_SRC_KHR and the output back in GENERAL for the next record. Separate command buffer
// pass from the record so the output's TRANSFER_SRC layout is the one this queue last wrote.
static int fg_blit_out(struct vk_fg* f, struct vk_res* res, VkImage dst, u32 dstW, u32 dstH, char* why,
                       size_t whySize)
{
  VkImageBlit region;

  if (!fg_begin_cmd(f, res, "the generated frame's blit buffer", why, whySize))
  {
    return 0;
  }
  memset(&region, 0, sizeof(region));
  region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  region.srcSubresource.layerCount = 1u;
  region.srcOffsets[1].x = (s32)f->w;
  region.srcOffsets[1].y = (s32)f->h;
  region.dstSubresource = region.srcSubresource;
  region.dstOffsets[1].x = (s32)dstW;
  region.dstOffsets[1].y = (s32)dstH;
  f->fn.vkCmdBlitImage(f->cmd, f->out, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1u, &region, VK_FILTER_LINEAR);
  fg_barrier(f->cmd, f->out, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
             VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
             VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  fg_barrier(f->cmd, dst, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
             VK_ACCESS_TRANSFER_WRITE_BIT, 0u, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  return fg_end_submit_wait(f, res, "the generated frame's blit", why, whySize);
}

// Returns a value indicating if a frame generation pair is ready or if a pending wanted signal is set.
int vk_framegen_show_wanted(void)
{
  return g.pairReady ? g.pendWanted : 0;
}

// Presents a generated frame to the swapchain after recording the necessary commands for the generation process.
int vk_framegen_show(int wanted, VkImage genDst, u32 extentW, u32 extentH, VkQueue queue, VkSwapchainKHR swap,
                     unsigned int genIndex)
{
  struct vk_fg* f = &g;
  struct vk_res* res = vk_res_existing();
  struct iw4x32_mvfg_side a, b;
  struct iw4x32_mvfg_params p;
  struct iw4x32_mvfg_vk* m = &f->mvfg;
  unsigned int bSlot, aSlot;
  int noHistory;
  char why[200] = "";
  char why2[200] = "";

  if (!wanted || !f->pairReady || !res || !f->mvfgReady || !genDst)
  {
    return 0;
  }
  f->pendWanted = 0; // wanted this present or not, the flag is consumed with the present
  if (f->captureSeq < 2ull)
  {
    return 0;
  }
  bSlot = (unsigned int)((f->captureSeq - 1ull) & 1ull); // capture k went into slot k % 2
  aSlot = (unsigned int)(bSlot ^ 1u);
  if (!f->side[bSlot].filled || !f->side[aSlot].filled)
  {
    f->refuses++;
    return 0;
  }
  // Fresh pair: the two captures landed on consecutive engine frames. Anything else crossed a cut
  // (or a stall): mvfg's noHistory - the generated frame is B as-is, the probe's show-b case.
  noHistory = (f->capFrame != f->capFramePrev + 1ull);

  // The pair. Sizes: the ring is the whole extent; coords outside the 3D view hold the cleared
  // far depth and mvfg's rules reject them (the note at the capture). vectorScale 255: one render
  // pixel per unit of red - the colour-as-vectors rule, header, stated where it is bound.
  memset(&a, 0, sizeof(a));
  memset(&b, 0, sizeof(b));
  a.picture = f->side[aSlot].picSrgb;
  a.depth = f->side[aSlot].depView;
  a.vectors = f->side[aSlot].picVec;
  a.renderW = f->w;
  a.renderH = f->h;
  a.vectorScale[0] = 255.0f;
  a.vectorScale[1] = 255.0f;
  b = a;
  b.picture = f->side[bSlot].picSrgb;
  b.depth = f->side[bSlot].depView;
  b.vectors = f->side[bSlot].picVec;

  if (!iw4x32_mvfg_vk_inputs(m, bSlot, &a, &b, why, sizeof(why)))
  {
    f->refuses++;
    printf("vkframegen refused: %s\n", why);
    fflush(stdout);
    return 0;
  }

  memset(&p, 0, sizeof(p));
  p.nearPlane = 1.0f;
  p.farPlane = 1.0e7f; // the planes are the engine's and unexported; mvfg's meters() only COMPARES
                       // them, and a near-only infinite-far mapping keeps that comparison monotonic
  p.depthInverted = f->clearZ1 ? 0 : (f->clearZ0 ? 1 : 0); // the far value this frame's Clear
                                                           // named: 1.0 standard, 0.0 reversed;
                                                           // no Clear seen = standard
  p.noHistory = noHistory;
  p.rulesOff = 0;
  if (noHistory)
  {
    f->resets++;
  }

  if (!fg_begin_cmd(f, res, "the generator's command buffer", why, sizeof(why)))
  {
    f->refuses++;
    printf("vkframegen refused: %s\n", why);
    fflush(stdout);
    return 0;
  }
  // mvfg's layout contract: the inputs are in SHADER_READ_ONLY with their writes visible to
  // compute (the capture ended them there), the output is GENERAL and nothing reads it (record's
  // first barrier orders this record after any earlier one on this queue).
  if (!iw4x32_mvfg_vk_record(m, f->cmd, bSlot, 1u, &p))
  {
    f->fn.vkEndCommandBuffer(f->cmd);
    f->refuses++;
    printf("vkframegen refused: the generator refused to record the pair\n");
    fflush(stdout);
    return 0;
  }
  fg_barrier(f->cmd, f->out, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
             VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
             VK_PIPELINE_STAGE_TRANSFER_BIT);
  if (!fg_end_submit_wait(f, res, "the generator's record", why, sizeof(why)))
  {
    f->refuses++;
    printf("vkframegen refused: %s\n", why);
    fflush(stdout);
    return 0;
  }

  // The generated frame goes up on the image the caller acquired for it (the rendered frame holds
  // the index this present took for itself). FIFO keeps the two presents in order; the pacing
  // wait below puts the rendered one half a rendered frame later.
  {
    VkPresentInfoKHR pi;
    u64 showAt, now;

    if (!fg_blit_out(f, res, genDst, extentW, extentH, why2, sizeof(why2)))
    {
      printf("vkframegen refused: %s\n", why2[0] ? why2 : "the generated frame did not reach the swap chain");
      fflush(stdout);
      return 0;
    }
    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.swapchainCount = 1u;
    pi.pSwapchains = &swap;
    pi.pImageIndices = &genIndex;
    VkResult shown;

    vk_res_queue_lock();
    shown = f->fn.vkQueuePresentKHR(queue, &pi);
    vk_res_queue_unlock();
    if (shown != VK_SUCCESS)
    {
      return 0;
    }
    // Even pacing: the rendered frame of this present may not go up before the generated frame
    // has had its half of the interval. Measured from this present (pre_submit timed it) and
    // bounded at 50 ms so a stalling engine never stalls the window - a 20 fps engine paces at
    // 25 ms, not at whatever its interval grew to during a hitch.
    if (f->intervalMs)
    {
      showAt = f->lastPresentMs + (f->intervalMs + 1ull) / 2ull;
      if (showAt - f->lastPresentMs > 50ull)
      {
        showAt = f->lastPresentMs + 50ull;
      }
      now = GetTickCount64();
      if (now < showAt)
      {
        Sleep((DWORD)(showAt - now));
      }
    }
    // IW4x-32 (mvfg p3): one line for the first generated frame that reaches the window - the
    // breadcrumb that says the whole chain (capture, pair, record, present) really ran.
    if (f->gens == 0u)
    {
      printf("vkframegen first generated frame shown\n");
      fflush(stdout);
    }
    f->gens++;
    return 1;
  }
}

// Formats a string describing the frame generation status based on the structure's enabled and readiness flags.
void vk_framegen_line(char* out, size_t outSize)
{
  struct vk_fg* f = &g;

  if (!out || !outSize)
  {
    return;
  }
  if (!f->enabled)
  {
    snprintf(out, outSize, "off");
    return;
  }
  if (!f->pairReady)
  {
    snprintf(out, outSize, "asked, no pair (%s)", f->why[0] ? f->why : "nothing named");
    return;
  }
  snprintf(out, outSize, "mvfg gen %u resets %u refused %u scene %ux%u clock %ums", f->gens, f->resets, f->refuses,
           f->capW, f->capH, (unsigned)(f->intervalMs > 60000ull ? 60000ull : f->intervalMs));
}
