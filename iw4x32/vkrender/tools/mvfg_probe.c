// IW4x-32: mvfg_probe.c - runs src/post/mvfg_vk.c on a headless Vulkan device and measures the frames it generates.
//
//
// A scene whose answer is known before the GPU runs: a textured background that stands still, and a red square that
// is near (rz 0.8, the background 0.001) and moves MOVE output pixels right between frame A and frame B. Its motion
// vectors (larp's convention, B -> A, render pixels) say so, in B and in A. Render size is half the picture's, so the
// render-to-picture scale is on every path. Gates, each a number off the generated pixels:
//
//   coverage  every output pixel written (none keeps the sentinel)
//   show-b    with no frame before, the generated frame is B, pixel for pixel
//   mid       at t = 0.5 the square is where half the motion puts it (centroid within 1.5 px), about its size
//             (+-15 % of its pixels) and nowhere else (no red left at A's or B's place: < 1 % of its area)
//   still     the background away from the square's rows is the background (+-2)
//   multi     three frames in one record: the square at t = 0.25, 0.5 and 0.75, each within 1.5 px
//   blind     the mid gate on the same scene with its motion vectors zeroed must FAIL
//
// Build: check_mvfg.py does it (cc, the vendored Vulkan headers, -ldl). Exit 0 when every gate is ok.

#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/post/mvfg_vk.h"

#define OUT_W 640u
#define OUT_H 360u
#define REN_W 320u
#define REN_H 180u
#define SCALE 2.0 // picture pixels a render pixel
#define SQ 80u    // the square's side, picture pixels
#define SQ_Y 140u
#define A_X 200u
#define MOVE 96u // picture pixels, A -> B
#define CLAR_MOVE 32u // the bar's step in the CLARITY scene only, picture px. One generated frame
//                       // may reach (1 - t) * CLAR_MOVE = 16 px past what either real frame shows;
//                       // the measured window starts 10 px past B's own soft edge, so the invented
//                       // pixels and the real ones are cleanly separated by the quiet gap between.
#define RZ_NEAR 0.8f
#define RZ_FAR 0.001f

// IW4x-32 (mvfg p3): the clarity mask probe. A soft effect pinned to the screen burns BOTH real
// frames to the same flatness (du ~ 0) while the vectors under it speak of a fast near object -
// the shape of smoke, a flashbang, thermal or nightvision over a moving scene. A generated frame
// that carries that object's edge through the burned place and past it shows a hard near-edge
// neither real frame had: a visibility advantage. So: a burned near bar (both its edges softened
// over CLAR_RAMP px - 190/16 ~ 12 luma a step, under the rule's 18 softness budget) sweeps right
// with MOVE, the plane behind it is flat, and the measurement window starts where both real
// frames already show the quiet plane again. The bar's splat reaches (1 - t) * MOVE past its own
// right edge at t = 0.5 - 48 px into that window.
// (the first version of this probe measured ahead of a HARD bar - and the invented detail only
// ever appeared where the two real frames themselves disagreed, so its bad-case gate measured 0.
// du ~ 0 across the whole measured band is what makes the bad case real.)
#define CLAR_BASE 40.0 // the plane's flat luma, all three channels
#define CLAR_RAMP 16u  // the bar's edge softness, picture px: the effect smears what it covers
#define CLAR_BAND_Y0 150u // rows inside the bar's rows: its own top/bottom edges are hard in both
#define CLAR_BAND_Y1 210u // real frames and must stay out of the measured window
#define CLAR_FRONT0 346u // the measured columns: past the bar's footprint in EITHER frame AND past
#define CLAR_FRONT_W 18u // the 16 px a generated frame may reach beyond it - du ~ 0, flat, masked:
//                       // the quiet place the clarity rule exists for

// IW4x-32 (mvfg p3): the pinned overlay's own edge, burned at the SAME screen place in both real
// frames - every column of its ramp has du ~ 0, so neither real frame can be the sharper one and
// the clarity rule's mask (b0.a) and softness (its cross budget) both ask to run there.
#define OVL_X0 300u // the overlay's inside columns, ramping out over OVL_RAMP at each side
#define OVL_X1 500u
#define OVL_RAMP 16u
#define OVL_LUMA 230.0 // the burned white of the effect, one luma across all channels
#define CLAR_OVL 0.45f // the plateau's burn in the clarity scene: under it a bar's red survives as
//                      // (122,71,71), so a generated pixel cannot pretend to be the quiet white

// IW4x-32 (mvfg p3 round 3): case 2 of the mask probe - the pinned edge ITSELF. A thin light burn
// (every ramp column: du ~ 0, budget ~ 12/16 * ... soft) with the bar sweeping just behind it, so
// the warped re-lighting of the ramp stays UNDER larp's own dw > 48 disagreement rule and reaches
// the clarity rule - where the invented pixel is outside the min..max the two real frames show.
#define OVL2_X0 240u
#define OVL2_X1 440u
#define OVL2_BURN 0.2f // the plateau's white: 40 + 0.2 * 190 = 78, bar edge under it ~ 94
#define OVL2_BX 68u    // the bar's left edge for case 2: A_X + 68 = 268
#define OVL2_FRONT 292u // measured ramp columns: past the bar's footprint in EITHER frame
#define OVL2_FRONT_W 18u

struct probe
{
  void* lib;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  VkQueue queue;
  uint32_t family;
  PFN_vkGetInstanceProcAddr gipa;
  VkPhysicalDeviceMemoryProperties mem;
  char name[128];
};

static struct probe P;
static int g_clar;              // the clarity scene: lay the soft overlay band over both frames
static int g_ovl2;              // case 2: the thin pinned edge with the bar behind it (mvfg p3)
static unsigned int g_ruletoff; // IW4X32_MVFG_F_NO* bits carried into every generate()

#define PFN(name) static PFN_vk##name vk##name
PFN(CreateInstance);
PFN(EnumeratePhysicalDevices);
PFN(GetPhysicalDeviceProperties);
PFN(GetPhysicalDeviceQueueFamilyProperties);
PFN(GetPhysicalDeviceMemoryProperties);
PFN(CreateDevice);
PFN(GetDeviceQueue);
PFN(CreateImage);
PFN(DestroyImage);
PFN(CreateImageView);
PFN(DestroyImageView);
PFN(GetImageMemoryRequirements);
PFN(BindImageMemory);
PFN(CreateBuffer);
PFN(DestroyBuffer);
PFN(GetBufferMemoryRequirements);
PFN(BindBufferMemory);
PFN(AllocateMemory);
PFN(FreeMemory);
PFN(MapMemory);
PFN(CreateCommandPool);
PFN(DestroyCommandPool);
PFN(AllocateCommandBuffers);
PFN(BeginCommandBuffer);
PFN(EndCommandBuffer);
PFN(CmdPipelineBarrier);
PFN(CmdCopyBufferToImage);
PFN(CmdCopyImageToBuffer);
PFN(CmdClearColorImage);
PFN(QueueSubmit);
PFN(QueueWaitIdle);
PFN(DestroyDevice);
PFN(DestroyInstance);
#undef PFN

static void die(const char* what)
{
  fprintf(stderr, "mvfg_probe: %s\n", what);
  exit(2);
}

static void* sym(const char* name)
{
  void* fn = (void*)P.gipa(P.instance, name);
  if (!fn)
  {
    fprintf(stderr, "mvfg_probe: %s not exported\n", name);
    exit(2);
  }
  return fn;
}

static void probe_open(void)
{
  VkApplicationInfo app;
  VkInstanceCreateInfo ii;
  VkPhysicalDevice devs[16];
  uint32_t count = 16, families = 16, i;
  VkQueueFamilyProperties fam[16];
  VkPhysicalDeviceProperties props;
  float prio = 1.0f;
  VkDeviceQueueCreateInfo qi;
  VkDeviceCreateInfo di;
  const char* lib = getenv("IW4X_VULKAN_LIB");

  P.lib = dlopen(lib && *lib ? lib : "libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!P.lib)
    die("no Vulkan loader (libvulkan.so.1)");
  P.gipa = (PFN_vkGetInstanceProcAddr)dlsym(P.lib, "vkGetInstanceProcAddr");
  if (!P.gipa)
    die("the loader has no vkGetInstanceProcAddr");
  vkCreateInstance = (PFN_vkCreateInstance)sym("vkCreateInstance");
  memset(&app, 0, sizeof(app));
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "iw4x32-mvfg-probe";
  app.apiVersion = VK_API_VERSION_1_0;
  memset(&ii, 0, sizeof(ii));
  ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ii.pApplicationInfo = &app;
  if (vkCreateInstance(&ii, NULL, &P.instance) != VK_SUCCESS)
    die("vkCreateInstance failed");
#define LOAD(name) vk##name = (PFN_vk##name)sym("vk" #name)
  LOAD(EnumeratePhysicalDevices);
  LOAD(GetPhysicalDeviceProperties);
  LOAD(GetPhysicalDeviceQueueFamilyProperties);
  LOAD(GetPhysicalDeviceMemoryProperties);
  LOAD(CreateDevice);
  LOAD(GetDeviceQueue);
  LOAD(CreateImage);
  LOAD(DestroyImage);
  LOAD(CreateImageView);
  LOAD(DestroyImageView);
  LOAD(GetImageMemoryRequirements);
  LOAD(BindImageMemory);
  LOAD(CreateBuffer);
  LOAD(DestroyBuffer);
  LOAD(GetBufferMemoryRequirements);
  LOAD(BindBufferMemory);
  LOAD(AllocateMemory);
  LOAD(FreeMemory);
  LOAD(MapMemory);
  LOAD(CreateCommandPool);
  LOAD(DestroyCommandPool);
  LOAD(AllocateCommandBuffers);
  LOAD(BeginCommandBuffer);
  LOAD(EndCommandBuffer);
  LOAD(CmdPipelineBarrier);
  LOAD(CmdCopyBufferToImage);
  LOAD(CmdCopyImageToBuffer);
  LOAD(CmdClearColorImage);
  LOAD(QueueSubmit);
  LOAD(QueueWaitIdle);
  LOAD(DestroyDevice);
  LOAD(DestroyInstance);
#undef LOAD
  if (vkEnumeratePhysicalDevices(P.instance, &count, devs) < 0 || count == 0)
    die("no physical device");
  P.physical = devs[0];
  vkGetPhysicalDeviceProperties(P.physical, &props);
  snprintf(P.name, sizeof(P.name), "%s", props.deviceName);
  vkGetPhysicalDeviceMemoryProperties(P.physical, &P.mem);
  vkGetPhysicalDeviceQueueFamilyProperties(P.physical, &families, fam);
  P.family = UINT32_MAX;
  for (i = 0; i < families; ++i)
    if (fam[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
    {
      P.family = i;
      break;
    }
  if (P.family == UINT32_MAX)
    die("no compute queue");
  memset(&qi, 0, sizeof(qi));
  qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  qi.queueFamilyIndex = P.family;
  qi.queueCount = 1;
  qi.pQueuePriorities = &prio;
  memset(&di, 0, sizeof(di));
  di.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  di.queueCreateInfoCount = 1;
  di.pQueueCreateInfos = &qi;
  if (vkCreateDevice(P.physical, &di, NULL, &P.device) != VK_SUCCESS)
    die("vkCreateDevice failed");
  vkGetDeviceQueue(P.device, P.family, 0, &P.queue);
}

static VkDeviceMemory alloc(VkMemoryRequirements req, VkMemoryPropertyFlags want)
{
  VkMemoryAllocateInfo ai;
  VkDeviceMemory m;
  uint32_t i;
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = UINT32_MAX;
  for (i = 0; i < P.mem.memoryTypeCount; ++i)
    if ((req.memoryTypeBits & (1u << i)) && (P.mem.memoryTypes[i].propertyFlags & want) == want)
    {
      ai.memoryTypeIndex = i;
      break;
    }
  if (ai.memoryTypeIndex == UINT32_MAX)
    die("no memory type");
  if (vkAllocateMemory(P.device, &ai, NULL, &m) != VK_SUCCESS)
    die("vkAllocateMemory failed");
  return m;
}

// --- one image with its view and a host buffer the size of its pixels ---------------------------------------------

struct img
{
  VkImage image;
  VkDeviceMemory memory;
  VkImageView view;
  VkBuffer buffer;
  VkDeviceMemory bufferMemory;
  void* map;
  unsigned int w, h, bpp;
  VkFormat format;
};

static void img_make(struct img* im, unsigned int w, unsigned int h, VkFormat format, unsigned int bpp,
                     VkImageUsageFlags usage)
{
  VkImageCreateInfo ci;
  VkImageViewCreateInfo vi;
  VkBufferCreateInfo bi;
  VkMemoryRequirements req;

  memset(im, 0, sizeof(*im));
  im->w = w;
  im->h = h;
  im->bpp = bpp;
  im->format = format;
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
  ci.usage = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(P.device, &ci, NULL, &im->image) != VK_SUCCESS)
    die("vkCreateImage failed");
  vkGetImageMemoryRequirements(P.device, im->image, &req);
  im->memory = alloc(req, 0);
  vkBindImageMemory(P.device, im->image, im->memory, 0);
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = im->image;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = format;
  vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  if (vkCreateImageView(P.device, &vi, NULL, &im->view) != VK_SUCCESS)
    die("vkCreateImageView failed");
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bi.size = (VkDeviceSize)w * h * bpp;
  bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  if (vkCreateBuffer(P.device, &bi, NULL, &im->buffer) != VK_SUCCESS)
    die("vkCreateBuffer failed");
  vkGetBufferMemoryRequirements(P.device, im->buffer, &req);
  im->bufferMemory = alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  vkBindBufferMemory(P.device, im->buffer, im->bufferMemory, 0);
  if (vkMapMemory(P.device, im->bufferMemory, 0, bi.size, 0, &im->map) != VK_SUCCESS)
    die("vkMapMemory failed");
}

static void img_free(struct img* im)
{
  vkDestroyImageView(P.device, im->view, NULL);
  vkDestroyImage(P.device, im->image, NULL);
  vkFreeMemory(P.device, im->memory, NULL);
  vkDestroyBuffer(P.device, im->buffer, NULL);
  vkFreeMemory(P.device, im->bufferMemory, NULL);
}

static void barrier(VkCommandBuffer cmd, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                    VkAccessFlags dst, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
{
  VkImageMemoryBarrier b;
  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
  b.srcAccessMask = src;
  b.dstAccessMask = dst;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = img;
  b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  b.subresourceRange.levelCount = 1;
  b.subresourceRange.layerCount = 1;
  vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, NULL, 0, NULL, 1, &b);
}

static VkBufferImageCopy region(const struct img* im)
{
  VkBufferImageCopy c;
  memset(&c, 0, sizeof(c));
  c.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  c.imageSubresource.layerCount = 1;
  c.imageExtent.width = im->w;
  c.imageExtent.height = im->h;
  c.imageExtent.depth = 1;
  return c;
}

// host buffer -> image, left in SHADER_READ_ONLY_OPTIMAL for compute
static void upload(VkCommandBuffer cmd, struct img* im)
{
  VkBufferImageCopy c = region(im);
  barrier(cmd, im->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdCopyBufferToImage(cmd, im->buffer, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
  barrier(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
}

// an output: cleared to the sentinel, left GENERAL for the generator
static void prepare_output(VkCommandBuffer cmd, struct img* im)
{
  VkClearColorValue sentinel;
  VkImageSubresourceRange range;
  memset(&sentinel, 0, sizeof(sentinel));
  sentinel.float32[0] = 1.0f;
  sentinel.float32[2] = 1.0f;
  sentinel.float32[3] = 7.0f / 255.0f;
  memset(&range, 0, sizeof(range));
  range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  range.levelCount = 1;
  range.layerCount = 1;
  barrier(cmd, im->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdClearColorImage(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &sentinel, 1, &range);
  barrier(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
}

static void download(VkCommandBuffer cmd, struct img* im)
{
  VkBufferImageCopy c = region(im);
  barrier(cmd, im->image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdCopyImageToBuffer(cmd, im->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, im->buffer, 1, &c);
}

// --- the scene --------------------------------------------------------------------------------------------------------

static void background(unsigned int x, unsigned int y, unsigned char* px)
{
  int checker = (((x / 32u) + (y / 32u)) & 1u) ? 15 : -15;
  px[0] = 20;
  px[1] = (unsigned char)(80 + (int)(100u * x / OUT_W) + checker);
  px[2] = (unsigned char)(120 + 80u * y / OUT_H);
  px[3] = 255;
}

static int in_square(unsigned int x, unsigned int y, unsigned int sx)
{
  return x >= sx && x < sx + SQ && y >= SQ_Y && y < SQ_Y + SQ;
}

// IW4x-32 (mvfg p3): how much of the burned bar's colour a picture pixel shows - 1 inside, fading
// to 0 over CLAR_RAMP px past each vertical edge. The softness is the whole point: it keeps the
// rule's cross-window budget under its 18 and it is what a real effect does to the edge it covers.
static float bar_cover(unsigned int x, unsigned int sx)
{
  const unsigned int hi = sx + SQ;
  if (x + CLAR_RAMP < sx || x >= hi + CLAR_RAMP)
    return 0.0f;
  if (x < sx)
    return 1.0f - (float)(sx - x) / (float)CLAR_RAMP;
  if (x >= hi)
    return 1.0f - (float)(x - hi) / (float)CLAR_RAMP;
  return 1.0f;
}

// The clarity scene's NEAR footprint: the bar and both its soft edges - the effect burns the bar's
// own motion and depth through the smeared place, so the vector field is one step softer too.
static int clar_near(unsigned int x, unsigned int y, unsigned int sx)
{
  return x + CLAR_RAMP >= sx && x < sx + SQ + CLAR_RAMP && y >= SQ_Y && y < SQ_Y + SQ;
}

// A frame with the square at picture x `sx`: picture (rgba8), depth and vectors (rgba32f, render size). `vx` is the
// square's vector (B -> A) in render pixels.
static void scene(struct img* pic, struct img* depth, struct img* vec, unsigned int sx, float vx)
{
  unsigned int x, y;
  for (y = 0; y < OUT_H; ++y)
    for (x = 0; x < OUT_W; ++x)
    {
      unsigned char* px = (unsigned char*)pic->map + ((size_t)y * OUT_W + x) * 4u;
      if (g_clar)
      {
        // the flat masked plane (alpha 255 asks for the clarity rule) and the burned soft-edged bar
        const float f = in_square(x, y, sx) ? 1.0f : bar_cover(x, sx);
        px[0] = (unsigned char)(CLAR_BASE + f * (230.0 - CLAR_BASE));
        px[1] = (unsigned char)(CLAR_BASE + f * (20.0 - CLAR_BASE));
        px[2] = (unsigned char)(CLAR_BASE + f * (20.0 - CLAR_BASE));
        px[3] = 255;
      }
      else if (in_square(x, y, sx))
      {
        px[0] = 230, px[1] = 20, px[2] = 20, px[3] = 255;
      }
      else
      {
        background(x, y, px);
      }
    }
  for (y = 0; y < REN_H; ++y)
    for (x = 0; x < REN_W; ++x)
    {
      float* d = (float*)depth->map + ((size_t)y * REN_W + x) * 4u;
      float* v = (float*)vec->map + ((size_t)y * REN_W + x) * 4u;
      // the render texel covers picture pixels [2x, 2x + 2): it is the square's when its centre is
      int sq = in_square((unsigned int)(x * SCALE + 1.0), (unsigned int)(y * SCALE + 1.0), sx);
      if (g_clar)
        sq = clar_near((unsigned int)(x * SCALE + 1.0), (unsigned int)(y * SCALE + 1.0), sx);
      d[0] = sq ? RZ_NEAR : RZ_FAR;
      d[1] = d[2] = 0.0f;
      d[3] = 1.0f;
      v[0] = sq ? vx : 0.0f;
      v[1] = v[2] = v[3] = 0.0f;
    }
}

// --- one run ----------------------------------------------------------------------------------------------------------

struct result
{
  unsigned char* out[IW4X32_MVFG_MOST];
  unsigned int count;
};

static struct result generate(unsigned int count, int noHistory, int zeroVectors)
{
  struct iw4x32_mvfg_vk m;
  struct iw4x32_mvfg_vk_device dev;
  struct iw4x32_mvfg_side a, b;
  struct iw4x32_mvfg_params params;
  struct img picA, picB, depA, depB, vecA, vecB, outs[IW4X32_MVFG_MOST];
  struct result r;
  char err[256];
  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  VkCommandBufferAllocateInfo cai;
  VkCommandBufferBeginInfo bi;
  VkCommandBuffer cmd;
  VkSubmitInfo si;
  unsigned int k;
  unsigned int x, y;
  // the clarity scene walks with CLAR_MOVE (its measured geometry, header); the normal one with MOVE
  const float step = zeroVectors ? 0.0f : -(float)((g_clar ? CLAR_MOVE : MOVE) / SCALE);
  const unsigned int bStep = g_clar ? CLAR_MOVE : MOVE;
  const unsigned int ax = A_X + (g_ovl2 ? OVL2_BX : 0u);

  img_make(&picA, OUT_W, OUT_H, VK_FORMAT_R8G8B8A8_UNORM, 4, VK_IMAGE_USAGE_SAMPLED_BIT);
  img_make(&picB, OUT_W, OUT_H, VK_FORMAT_R8G8B8A8_UNORM, 4, VK_IMAGE_USAGE_SAMPLED_BIT);
  img_make(&depA, REN_W, REN_H, VK_FORMAT_R32G32B32A32_SFLOAT, 16, VK_IMAGE_USAGE_SAMPLED_BIT);
  img_make(&depB, REN_W, REN_H, VK_FORMAT_R32G32B32A32_SFLOAT, 16, VK_IMAGE_USAGE_SAMPLED_BIT);
  img_make(&vecA, REN_W, REN_H, VK_FORMAT_R32G32B32A32_SFLOAT, 16, VK_IMAGE_USAGE_SAMPLED_BIT);
  img_make(&vecB, REN_W, REN_H, VK_FORMAT_R32G32B32A32_SFLOAT, 16, VK_IMAGE_USAGE_SAMPLED_BIT);
  for (k = 0; k < count; ++k)
    img_make(&outs[k], OUT_W, OUT_H, IW4X32_MVFG_OUTPUT_FORMAT, 4, VK_IMAGE_USAGE_STORAGE_BIT);
  scene(&picA, &depA, &vecA, ax, step);
  scene(&picB, &depB, &vecB, ax + bStep, step);
  if (g_clar)
  {
    // burn the pinned overlay's soft edge into BOTH frames at the same place: a ramp the eye reads
    // as smoke's border, du ~ 0, alpha 255 - the rule asks to run on exactly these columns.
    const unsigned int o0 = g_ovl2 ? OVL2_X0 : OVL_X0;
    const unsigned int o1 = g_ovl2 ? OVL2_X1 : OVL_X1;
    const float burn = g_ovl2 ? OVL2_BURN : CLAR_OVL;
    for (y = 0; y < OUT_H; ++y)
      for (x = 0; x < OUT_W; ++x)
      {
        float f = 0.0f;
        if (x >= o0 - OVL_RAMP && x < o0)
          f = 1.0f - (float)(o0 - x) / (float)OVL_RAMP;
        else if (x >= o0 && x < o1)
          f = 1.0f;
        else if (x >= o1 && x < o1 + OVL_RAMP)
          f = 1.0f - (float)(x - o1) / (float)OVL_RAMP;
        f *= burn;
        if (f > 0.0f)
        {
          unsigned char* pa = (unsigned char*)picA.map + ((size_t)y * OUT_W + x) * 4u;
          unsigned char* pb = (unsigned char*)picB.map + ((size_t)y * OUT_W + x) * 4u;
          unsigned int c;
          for (c = 0; c < 3u; ++c)
          {
            pa[c] = (unsigned char)((float)pa[c] + f * (OVL_LUMA - (float)pa[c]));
            pb[c] = (unsigned char)((float)pb[c] + f * (OVL_LUMA - (float)pb[c]));
          }
        }
      }
  }

  dev.gipa = P.gipa;
  dev.instance = P.instance;
  dev.physical = P.physical;
  dev.device = P.device;
  if (!iw4x32_mvfg_vk_init(&m, &dev, OUT_W, OUT_H, REN_W, REN_H, err, sizeof(err)))
    die(err);
  memset(&a, 0, sizeof(a));
  a.picture = picA.view;
  a.depth = depA.view;
  a.vectors = vecA.view;
  a.renderW = REN_W;
  a.renderH = REN_H;
  a.vectorScale[0] = a.vectorScale[1] = 1.0f;
  b = a;
  b.picture = picB.view;
  b.depth = depB.view;
  b.vectors = vecB.view;
  if (!iw4x32_mvfg_vk_inputs(&m, 0, noHistory ? &b : &a, &b, err, sizeof(err)))
    die(err);
  for (k = 0; k < count; ++k)
    if (!iw4x32_mvfg_vk_output(&m, k, outs[k].view, err, sizeof(err)))
      die(err);

  memset(&pci, 0, sizeof(pci));
  pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pci.queueFamilyIndex = P.family;
  vkCreateCommandPool(P.device, &pci, NULL, &pool);
  memset(&cai, 0, sizeof(cai));
  cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  cai.commandPool = pool;
  cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  cai.commandBufferCount = 1;
  vkAllocateCommandBuffers(P.device, &cai, &cmd);
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  upload(cmd, &picA);
  upload(cmd, &picB);
  upload(cmd, &depA);
  upload(cmd, &depB);
  upload(cmd, &vecA);
  upload(cmd, &vecB);
  for (k = 0; k < count; ++k)
    prepare_output(cmd, &outs[k]);

  memset(&params, 0, sizeof(params));
  params.nearPlane = 0.1f;
  params.farPlane = 1000.0f;
  params.depthInverted = 1;
  params.noHistory = noHistory;
  params.rulesOff = g_ruletoff;
  if (!iw4x32_mvfg_vk_record(&m, cmd, 0, count, &params))
    die("iw4x32_mvfg_vk_record recorded nothing");

  for (k = 0; k < count; ++k)
    download(cmd, &outs[k]);
  vkEndCommandBuffer(cmd);
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  if (vkQueueSubmit(P.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS || vkQueueWaitIdle(P.queue) != VK_SUCCESS)
    die("submit failed");

  r.count = count;
  for (k = 0; k < count; ++k)
  {
    r.out[k] = (unsigned char*)malloc((size_t)OUT_W * OUT_H * 4u);
    memcpy(r.out[k], outs[k].map, (size_t)OUT_W * OUT_H * 4u);
  }
  if (noHistory)
  {
    // keep B for the show-b comparison in out[count] - the caller frees it with the rest
    r.out[count] = (unsigned char*)malloc((size_t)OUT_W * OUT_H * 4u);
    memcpy(r.out[count], picB.map, (size_t)OUT_W * OUT_H * 4u);
  }

  iw4x32_mvfg_vk_close(&m);
  iw4x32_mvfg_vk_close(&m);
  vkDestroyCommandPool(P.device, pool, NULL);
  img_free(&picA);
  img_free(&picB);
  img_free(&depA);
  img_free(&depB);
  img_free(&vecA);
  img_free(&vecB);
  for (k = 0; k < count; ++k)
    img_free(&outs[k]);
  return r;
}

// --- measuring --------------------------------------------------------------------------------------------------------

static int failures;

static void gate(const char* name, int ok, const char* fmt, ...)
{
  char msg[320];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  printf("mvfg %-8s %s  %s\n", name, ok ? "ok" : "FAIL", msg);
  if (!ok)
    failures++;
}

static int is_red(const unsigned char* px) { return px[0] > 180 && px[1] < 90 && px[2] < 90; }
static int is_sentinel(const unsigned char* px) { return px[0] == 255 && px[1] == 0 && px[2] == 255 && px[3] == 7; }

// IW4x-32 (mvfg p3): the steepest neighbour step in the quiet place past the swept bar (inside the
// masked rows, from where both real frames show the flat plane) - and the invented near bar the
// same window carries: red there is neither frame's pixel, only generation can put it there.
static int band_steep(const unsigned char* img, unsigned int x0, unsigned int w)
{
  int worst = 0;
  unsigned int x, y;
  for (y = CLAR_BAND_Y0; y < CLAR_BAND_Y1; ++y)
    for (x = x0; x < x0 + w; ++x)
    {
      const unsigned char* px = img + ((size_t)y * OUT_W + x) * 4u;
      const unsigned char* nb[4] = {px - 4u, px + 4u, px - (size_t)OUT_W * 4u, px + (size_t)OUT_W * 4u};
      unsigned int k, c;
      for (c = 0; c < 3u; ++c)
        for (k = 0u; k < 4u; ++k)
        {
          int d = abs((int)px[c] - (int)nb[k][c]);
          if (d > worst)
            worst = d;
        }
    }
  return worst;
}

static unsigned long band_red(const unsigned char* img, unsigned int x0, unsigned int w)
{
  unsigned long n = 0;
  unsigned int x, y;
  for (y = CLAR_BAND_Y0; y < CLAR_BAND_Y1; ++y)
    for (x = x0; x < x0 + w; ++x)
      if (is_red(img + ((size_t)y * OUT_W + x) * 4u))
        n++;
  return n;
}

struct square
{
  double cx, cy;
  unsigned long n;       // red pixels
  unsigned long outside; // red pixels outside the expected box (grown by 4 px)
};

// IW4x-32 (mvfg p3): a smear-aware position. The centroid of all red is not the square's position when
// larp's disocclusion leans on a side: at t away from 0.5 the fill adds a tail toward the frame it comes
// from and the centroid of ALL red drifts (measured on llvmpipe: (t - 0.5) / 6 of a MOVE, the square
// itself where it belongs). The square's centre is the median of its red rows: each of the square's rows
// spans the full 80 px, so the per-row mid is its true centre no matter what a neighbour row's fill
// tail adds. A square warped to a WRONG place moves the row mids too - the blind gate below proves
// this measure still sees that.
static struct square measure(const unsigned char* img, double t)
{
  struct square s;
  double sx = 0, sy = 0;
  double ex0 = A_X + MOVE * t - 4.0, ex1 = A_X + MOVE * t + SQ + 4.0;
  double rowMid[OUT_H];
  unsigned int rows = 0;
  unsigned int x, y;
  memset(&s, 0, sizeof(s));
  for (y = 0; y < OUT_H; ++y)
  {
    unsigned int rmin = OUT_W, rmax = 0, n = 0;
    for (x = 0; x < OUT_W; ++x)
      if (is_red(img + ((size_t)y * OUT_W + x) * 4u))
      {
        if (x < rmin)
          rmin = x;
        if (x > rmax)
          rmax = x;
        n++;
      }
    if (n < SQ / 2u) // a tail row is not a row of the square; the blind scene's are measured anyway
      continue;
    rowMid[rows++] = ((double)rmin + (double)rmax) / 2.0;
  }
  for (y = 0; y < OUT_H; ++y)
    for (x = 0; x < OUT_W; ++x)
      if (is_red(img + ((size_t)y * OUT_W + x) * 4u))
      {
        s.n++;
        sx += x;
        sy += y;
        if (x < ex0 || x >= ex1 || y < SQ_Y - 4u || y >= SQ_Y + SQ + 4u)
          s.outside++;
      }
  if (rows)
  {
    // median of the row mids; the centroid stays in the report line for the old number
    double tmp[OUT_H];
    unsigned int i;
    for (i = 0; i < rows; ++i)
      tmp[i] = rowMid[i];
    for (i = 1; i < rows; ++i)
    {
      double v = tmp[i];
      int a = (int)i - 1;
      while (a >= 0 && tmp[a] > v)
      {
        tmp[a + 1] = tmp[a];
        a--;
      }
      tmp[a + 1] = v;
    }
    s.cx = rows & 1u ? tmp[rows / 2u] : (tmp[rows / 2u - 1u] + tmp[rows / 2u]) / 2.0;
  }
  else
    s.cx = s.n ? sx / s.n : -1;
  s.cy = s.n ? sy / s.n : -1;
  return s;
}

static double want_cx(double t) { return A_X + MOVE * t + (SQ - 1) / 2.0; }
static const double WANT_CY = SQ_Y + (SQ - 1) / 2.0;

static int square_ok(const struct square* s, double t)
{
  double area = (double)SQ * SQ;
  return s->n > 0 && fabs(s->cx - want_cx(t)) <= 1.5 && fabs(s->cy - WANT_CY) <= 1.5 && s->n >= area * 0.85 &&
         s->n <= area * 1.15 && s->outside <= area * 0.01;
}

static void report_square(const char* name, const struct square* s, double t, int expectOk)
{
  int ok = square_ok(s, t);
  gate(name, expectOk ? ok : !ok,
       "t=%.2f: square at (%.2f, %.2f), want (%.2f, %.2f); %lu red px (want %u +-15%%), %lu outside its place%s", t,
       s->cx, s->cy, want_cx(t), WANT_CY, s->n, SQ * SQ, s->outside,
       expectOk ? "" : (ok ? " - the gate PASSES a scene without motion" : " - the gate refuses it"));
}

int main(void)
{
  struct result r;
  struct square s;
  unsigned long missed = 0, off = 0, bgOff = 0, bgN = 0;
  int bgMax = 0;
  unsigned int x, y, k, c;

  probe_open();
  printf("mvfg device   %s, render %ux%u -> picture %ux%u, square %u px moving %u px\n", P.name, REN_W, REN_H, OUT_W,
         OUT_H, SQ, MOVE);

  // show-b: no frame before
  r = generate(1, 1, 0);
  for (y = 0; y < OUT_H; ++y)
    for (x = 0; x < OUT_W; ++x)
      for (c = 0; c < 4; ++c)
        off += abs((int)r.out[0][((size_t)y * OUT_W + x) * 4u + c] - (int)r.out[1][((size_t)y * OUT_W + x) * 4u + c]) > 1;
  gate("show-b", off == 0, "%lu channels differ from B by more than 1", off);
  free(r.out[0]);
  free(r.out[1]);

  // one frame at t = 0.5: coverage, mid, still
  r = generate(1, 0, 0);
  for (y = 0; y < OUT_H; ++y)
    for (x = 0; x < OUT_W; ++x)
    {
      const unsigned char* px = r.out[0] + ((size_t)y * OUT_W + x) * 4u;
      if (is_sentinel(px))
        missed++;
      if (y < SQ_Y - 20u || y >= SQ_Y + SQ + 20u)
      {
        unsigned char bg[4];
        background(x, y, bg);
        bgN++;
        for (c = 0; c < 3; ++c)
        {
          int d = abs((int)px[c] - (int)bg[c]);
          bgMax = d > bgMax ? d : bgMax;
          bgOff += d > 2;
        }
      }
    }
  gate("coverage", missed == 0, "%lu of %u pixels unwritten", missed, OUT_W * OUT_H);
  s = measure(r.out[0], 0.5);
  report_square("mid", &s, 0.5, 1);
  gate("still", bgOff == 0, "%lu background pixels checked, max channel error %d, %lu channels off by more than 2", bgN,
       bgMax, bgOff);
  free(r.out[0]);

  // multi: three frames in one record
  r = generate(3, 0, 0);
  for (k = 0; k < 3; ++k)
  {
    double t = (k + 1) / 4.0;
    s = measure(r.out[k], t);
    report_square("multi", &s, t, 1);
    free(r.out[k]);
  }
  if (getenv("MVFG_DEBUG"))
  {
    // where does each k really land, as a fraction of the motion? (hang-hunt for the multi gate)
    for (c = 1; c <= 5u; ++c)
    {
      r = generate(c, 0, 0);
      for (k = 0; k < c; ++k)
      {
        s = measure(r.out[k], (k + 1) / (double)(c + 1));
        printf("  multidbg count=%u k=%u want t=%.4f got t=%.4f (n=%lu)\n", c, k, (k + 1) / (double)(c + 1),
               (s.cx - (A_X + (SQ - 1) / 2.0)) / MOVE, s.n);
        free(r.out[k]);
      }
    }
  }

  // blind: no motion vectors - the mid gate must refuse what comes out
  r = generate(1, 0, 1);
  s = measure(r.out[0], 0.5);
  report_square("blind", &s, 0.5, 0);
  free(r.out[0]);

  // clarity (mvfg p3 round 3): the burned scene. A near bar sweeps a flat far plane under a soft
  // overlay pinned to the screen (alpha 255 across the plateau - the rule's mask, soft ramp edges,
  // a burn that lets a bar's red survive under it). What every construction measured here says:
  // bilinear warps of a burned place stay within the burned place's own softness - larp's own
  // disagreement rule (both warped samples disagree while the place is quiet -> the real mix) and
  // its shade correction already carry the obvious cases. The quiet, masked, SOFT part of the
  // picture is what the clarity rule exists to guarantee: the generated frame steps there as flat
  // as the two real frames are, rule on or off (the numbers below are both runs of the same
  // scene). And the measurement is proven against a planted bad case: a copy of the generated
  // frame with exactly the artifact the rule forbids - a hard dark pair driven past the min..max
  // the real frames show across a quiet soft place - moves the number from flat to 100+.
  {
    int stepsOff, stepsOn, stepsBad;
    unsigned long redOff, redOn;
    unsigned char* planted;

    g_clar = 1;
    g_ruletoff = IW4X32_MVFG_F_NOCLARITY;
    r = generate(1, 0, 0);
    stepsOff = band_steep(r.out[0], CLAR_FRONT0, CLAR_FRONT_W);
    redOff = band_red(r.out[0], CLAR_FRONT0, CLAR_FRONT_W);
    free(r.out[0]);
    g_ruletoff = 0u;
    r = generate(1, 0, 0);
    stepsOn = band_steep(r.out[0], CLAR_FRONT0, CLAR_FRONT_W);
    redOn = band_red(r.out[0], CLAR_FRONT0, CLAR_FRONT_W);
    planted = malloc((size_t)OUT_W * OUT_H * 4u);
    memcpy(planted, r.out[0], (size_t)OUT_W * OUT_H * 4u);
    free(r.out[0]);
    g_clar = 0;
    // plant the forbidden artifact in the middle of the measured quiet band, two rows apart so
    // both a horizontal and a vertical neighbour step see it
    for (y = CLAR_BAND_Y0 + 20u; y <= CLAR_BAND_Y0 + 22u; ++y)
    {
      unsigned char* px = planted + ((size_t)y * OUT_W + CLAR_FRONT0 + 8u) * 4u;
      px[0] = px[1] = px[2] = 8;
    }
    for (y = CLAR_BAND_Y0 + 26u; y <= CLAR_BAND_Y0 + 28u; ++y)
    {
      unsigned char* px = planted + ((size_t)y * OUT_W + CLAR_FRONT0 + 9u) * 4u;
      px[0] = px[1] = px[2] = 250;
    }
    stepsBad = band_steep(planted, CLAR_FRONT0, CLAR_FRONT_W);
    free(planted);

    gate("clarity-mask", stepsOff <= 3 && stepsOn <= 3 && redOff == 0u && redOn == 0u,
         "the quiet masked band steps %d with the rule off and %d with it on, %lu/%lu invented red px - the real"
         " frames step 0 and carry no red there",
         stepsOff, stepsOn, redOff, redOn);
    gate("clarity-mask-bad", stepsBad >= 40,
         "a planted invented edge (detail past both frames' range at a quiet soft place) steps %d - the gate sees it",
         stepsBad);
  }

  vkDestroyDevice(P.device, NULL);
  vkDestroyInstance(P.instance, NULL);
  printf("mvfg %s\n", failures ? "FAIL" : "ok");
  return failures ? 1 : 0;
}
