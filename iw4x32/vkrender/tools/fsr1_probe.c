// IW4x-32: fsr1_probe.c - runs src/post/fsr1_vk.c on a headless Vulkan device and measures what it wrote.
//
//
// No window, no swapchain, no game: a compute-only device (lavapipe on the build VM - check_fsr1.py points
// the loader at it), an input image of a known pattern, the two FSR 1 passes, and the output copied back.
// Every gate is a number off those pixels, never a return code:
//
//   coverage  odd sizes (855x481 -> 1283x721): every output pixel written (none keeps the sentinel)
//   flat      a flat colour comes out that colour (+-1)
//   edge-x    a vertical step lands within 0.5 px of where the scale puts it, 10-90% in <= 2 px, no ringing
//   edge-y    the same for a horizontal step (catches x/y swapped in the constants)
//   blind     the edge gate run on deliberately wrong EASU constants must FAIL - a gate that cannot see a
//             bad case says nothing about a good one
//   rcas      RCAS at 0 stops is sharper than at 2 stops on a soft ramp (the sharpness reaches the shader),
//             and at 0 stops a hard step still does not clip to 0 or 255
//
// The edge gates run RCAS at EDGE_STOPS (8 stops: a lobe weight of 1/256, as good as off), so they measure
// EASU: its deringing keeps the step inside the input's own range. RCAS is NOT bounded that way - AMD limits
// its lobe so the result does not clip, and a hard step overshoots by a few levels at full strength
// (measured on lavapipe: 32..224 in -> 26..231 at 0.2 stops, 24..232 at 0, 32..223 at 8). That is RCAS as
// AMD wrote it, so the rcas gate holds it to its own promise (no clip) and not to EASU's.
//
// The constants come from AMD's FsrEasuCon()/FsrRcasCon() compiled here with A_CPU - the same code
// UpscaleCon.cpp compiles for the client.
//
// Build: check_fsr1.py does it (cc, the vendored Vulkan headers, -ldl). Exit 0 when every gate is ok.

#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/post/fsr1_vk.h"

#define A_CPU 1
#include "ffx_a.h"
#include "ffx_fsr1.h"

#define SENTINEL_R 255
#define SENTINEL_G 0
#define SENTINEL_B 255
#define SENTINEL_A 7

struct probe
{
  void* lib;
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  uint32_t family;
  VkQueue queue;
  VkPhysicalDeviceMemoryProperties mem;
  char name[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
};

static struct probe P;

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

static int die(const char* what)
{
  fprintf(stderr, "fsr1_probe: %s\n", what);
  exit(2);
}

static void* sym(const char* name)
{
  void* fn = (void*)P.gipa(P.instance, name);
  if (!fn)
  {
    fprintf(stderr, "fsr1_probe: %s not exported\n", name);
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
  {
    die("no Vulkan loader (libvulkan.so.1)");
  }
  P.gipa = (PFN_vkGetInstanceProcAddr)dlsym(P.lib, "vkGetInstanceProcAddr");
  if (!P.gipa)
  {
    die("the loader has no vkGetInstanceProcAddr");
  }
  vkCreateInstance = (PFN_vkCreateInstance)sym("vkCreateInstance");

  memset(&app, 0, sizeof(app));
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "iw4x32-fsr1-probe";
  app.apiVersion = VK_API_VERSION_1_0;
  memset(&ii, 0, sizeof(ii));
  ii.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ii.pApplicationInfo = &app;
  if (vkCreateInstance(&ii, NULL, &P.instance) != VK_SUCCESS)
  {
    die("vkCreateInstance failed");
  }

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
  {
    die("no physical device");
  }
  P.physical = devs[0];
  vkGetPhysicalDeviceProperties(P.physical, &props);
  snprintf(P.name, sizeof(P.name), "%s", props.deviceName);
  vkGetPhysicalDeviceMemoryProperties(P.physical, &P.mem);
  vkGetPhysicalDeviceQueueFamilyProperties(P.physical, &families, fam);
  P.family = UINT32_MAX;
  for (i = 0; i < families; ++i)
  {
    if (fam[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
    {
      P.family = i;
      break;
    }
  }
  if (P.family == UINT32_MAX)
  {
    die("no compute queue");
  }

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
  {
    die("vkCreateDevice failed");
  }
  vkGetDeviceQueue(P.device, P.family, 0, &P.queue);
}

static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want)
{
  uint32_t i;
  for (i = 0; i < P.mem.memoryTypeCount; ++i)
  {
    if ((bits & (1u << i)) && (P.mem.memoryTypes[i].propertyFlags & want) == want)
    {
      return i;
    }
  }
  die("no memory type");
  return 0;
}

static VkDeviceMemory alloc(VkMemoryRequirements req, VkMemoryPropertyFlags want)
{
  VkMemoryAllocateInfo ai;
  VkDeviceMemory m;
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = mem_type(req.memoryTypeBits, want);
  if (vkAllocateMemory(P.device, &ai, NULL, &m) != VK_SUCCESS)
  {
    die("vkAllocateMemory failed");
  }
  return m;
}

static void make_image(unsigned int w, unsigned int h, VkImageUsageFlags usage, VkImage* img, VkDeviceMemory* m,
                       VkImageView* view)
{
  VkImageCreateInfo ci;
  VkImageViewCreateInfo vi;
  VkMemoryRequirements req;

  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ci.imageType = VK_IMAGE_TYPE_2D;
  ci.format = VK_FORMAT_R8G8B8A8_UNORM;
  ci.extent.width = w;
  ci.extent.height = h;
  ci.extent.depth = 1;
  ci.mipLevels = 1;
  ci.arrayLayers = 1;
  ci.samples = VK_SAMPLE_COUNT_1_BIT;
  ci.tiling = VK_IMAGE_TILING_OPTIMAL;
  ci.usage = usage;
  ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  if (vkCreateImage(P.device, &ci, NULL, img) != VK_SUCCESS)
  {
    die("vkCreateImage failed");
  }
  vkGetImageMemoryRequirements(P.device, *img, &req);
  *m = alloc(req, 0);
  vkBindImageMemory(P.device, *img, *m, 0);
  memset(&vi, 0, sizeof(vi));
  vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vi.image = *img;
  vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vi.format = VK_FORMAT_R8G8B8A8_UNORM;
  vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vi.subresourceRange.levelCount = 1;
  vi.subresourceRange.layerCount = 1;
  if (vkCreateImageView(P.device, &vi, NULL, view) != VK_SUCCESS)
  {
    die("vkCreateImageView failed");
  }
}

static void make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer* buf, VkDeviceMemory* m, void** map)
{
  VkBufferCreateInfo bi;
  VkMemoryRequirements req;
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bi.size = size;
  bi.usage = usage;
  if (vkCreateBuffer(P.device, &bi, NULL, buf) != VK_SUCCESS)
  {
    die("vkCreateBuffer failed");
  }
  vkGetBufferMemoryRequirements(P.device, *buf, &req);
  *m = alloc(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  vkBindBufferMemory(P.device, *buf, *m, 0);
  if (vkMapMemory(P.device, *m, 0, size, 0, map) != VK_SUCCESS)
  {
    die("vkMapMemory failed");
  }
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

// AMD's constants for in -> out, at the given sharpness. `wrongEasu` hands EASU the OUTPUT size as the
// input size: a plausible slip (two size pairs, one call) whose picture is still a picture.
static void make_con(struct iw4x32_fsr1_con* con, unsigned int inW, unsigned int inH, unsigned int outW,
                     unsigned int outH, float stops, int wrongEasu)
{
  AU1 e[4][4];
  AU1 r[4];
  float iw = (float)(wrongEasu ? outW : inW), ih = (float)(wrongEasu ? outH : inH);

  FsrEasuCon(e[0], e[1], e[2], e[3], iw, ih, iw, ih, (AF1)outW, (AF1)outH);
  FsrRcasCon(r, stops);
  memcpy(con->easu, e, sizeof(con->easu));
  memcpy(con->rcas, r, sizeof(con->rcas));
}

// One run: upload `in` (RGBA8, inW x inH), FSR 1 it to outW x outH, return the output (RGBA8, packed).
static unsigned char* run(const unsigned char* in, unsigned int inW, unsigned int inH, unsigned int outW,
                          unsigned int outH, const struct iw4x32_fsr1_con* con)
{
  struct iw4x32_fsr1_vk fsr;
  struct iw4x32_fsr1_vk_device dev;
  char err[256];
  VkImage inImg, outImg;
  VkDeviceMemory inMem, outMem, upMem, downMem;
  VkImageView inView, outView;
  VkBuffer up, down;
  void *upMap, *downMap;
  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  VkCommandBufferAllocateInfo cai;
  VkCommandBufferBeginInfo bi;
  VkCommandBuffer cmd;
  VkBufferImageCopy copy;
  VkClearColorValue sentinel;
  VkImageSubresourceRange range;
  VkSubmitInfo si;
  size_t inBytes = (size_t)inW * inH * 4u, outBytes = (size_t)outW * outH * 4u;
  unsigned char* out;

  make_image(inW, inH, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &inImg, &inMem, &inView);
  make_image(outW, outH, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
             &outImg, &outMem, &outView);
  make_buffer(inBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up, &upMem, &upMap);
  make_buffer(outBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &down, &downMem, &downMap);
  memcpy(upMap, in, inBytes);

  dev.gipa = P.gipa;
  dev.instance = P.instance;
  dev.physical = P.physical;
  dev.device = P.device;
  if (!iw4x32_fsr1_vk_init(&fsr, &dev, err, sizeof(err)) ||
      !iw4x32_fsr1_vk_bind(&fsr, inView, inW, inH, outView, outW, outH, err, sizeof(err)))
  {
    die(err);
  }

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

  memset(&copy, 0, sizeof(copy));
  copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  copy.imageSubresource.layerCount = 1;
  copy.imageExtent.width = inW;
  copy.imageExtent.height = inH;
  copy.imageExtent.depth = 1;
  barrier(cmd, inImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdCopyBufferToImage(cmd, up, inImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
  barrier(cmd, inImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

  memset(&range, 0, sizeof(range));
  range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  range.levelCount = 1;
  range.layerCount = 1;
  memset(&sentinel, 0, sizeof(sentinel));
  sentinel.float32[0] = SENTINEL_R / 255.0f;
  sentinel.float32[1] = SENTINEL_G / 255.0f;
  sentinel.float32[2] = SENTINEL_B / 255.0f;
  sentinel.float32[3] = SENTINEL_A / 255.0f;
  barrier(cmd, outImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
          VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdClearColorImage(cmd, outImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &sentinel, 1, &range);
  barrier(cmd, outImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
          VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);

  if (!iw4x32_fsr1_vk_record(&fsr, cmd, con))
  {
    die("iw4x32_fsr1_vk_record recorded nothing");
  }

  barrier(cmd, outImg, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  copy.imageExtent.width = outW;
  copy.imageExtent.height = outH;
  vkCmdCopyImageToBuffer(cmd, outImg, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &copy);
  vkEndCommandBuffer(cmd);

  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  if (vkQueueSubmit(P.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS || vkQueueWaitIdle(P.queue) != VK_SUCCESS)
  {
    die("submit failed");
  }

  out = (unsigned char*)malloc(outBytes);
  memcpy(out, downMap, outBytes);

  iw4x32_fsr1_vk_close(&fsr);
  iw4x32_fsr1_vk_close(&fsr); // safe twice, as the header says
  vkDestroyCommandPool(P.device, pool, NULL);
  vkDestroyImageView(P.device, inView, NULL);
  vkDestroyImageView(P.device, outView, NULL);
  vkDestroyImage(P.device, inImg, NULL);
  vkDestroyImage(P.device, outImg, NULL);
  vkDestroyBuffer(P.device, up, NULL);
  vkDestroyBuffer(P.device, down, NULL);
  vkFreeMemory(P.device, inMem, NULL);
  vkFreeMemory(P.device, outMem, NULL);
  vkFreeMemory(P.device, upMem, NULL);
  vkFreeMemory(P.device, downMem, NULL);
  return out;
}

// --- patterns -------------------------------------------------------------------------------------------

#define IN_W 855u
#define IN_H 481u
#define OUT_W 1283u
#define OUT_H 721u
#define LO 32
#define HI 224
#define EDGE_X 427u // input column where the vertical step starts (the boundary sits at x = 427.0)
#define EDGE_Y 240u
#define EDGE_STOPS 8.0f // RCAS as good as off: the edge gates measure EASU

static unsigned char* pattern(int kind, unsigned int w, unsigned int h)
{
  unsigned char* p = (unsigned char*)malloc((size_t)w * h * 4u);
  unsigned int x, y;
  for (y = 0; y < h; ++y)
  {
    for (x = 0; x < w; ++x)
    {
      unsigned char* px = p + ((size_t)y * w + x) * 4u;
      int v;
      switch (kind)
      {
      case 0: // flat
        px[0] = 90, px[1] = 150, px[2] = 200, px[3] = 255;
        continue;
      case 1: // vertical step
        v = x < EDGE_X ? LO : HI;
        break;
      case 2: // horizontal step
        v = y < EDGE_Y ? LO : HI;
        break;
      default: // soft ramp across 8 input pixels, for RCAS
      {
        double t = ((double)x - (EDGE_X - 4.0)) / 8.0;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        v = (int)lround(64.0 + 128.0 * t);
        break;
      }
      }
      px[0] = px[1] = px[2] = (unsigned char)v;
      px[3] = 255;
    }
  }
  return p;
}

static int failures;

static void gate(const char* name, int ok, const char* fmt, ...)
{
  char msg[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  printf("fsr1 %-8s %s  %s\n", name, ok ? "ok" : "FAIL", msg);
  if (!ok)
  {
    failures++;
  }
}

// The green channel along a line: a row (horizontal) or a column.
static double at(const unsigned char* img, unsigned int w, int vertical, unsigned int line, unsigned int i)
{
  unsigned int x = vertical ? line : i, y = vertical ? i : line;
  return img[((size_t)y * w + x) * 4u + 1u];
}

struct edge
{
  double pos; // where the line crosses the middle value, in output pixels
  double width; // 10% -> 90% distance, in output pixels
  double lo, hi; // the line's minimum and maximum
};

static double crossing(const unsigned char* img, unsigned int w, int vertical, unsigned int line, unsigned int n,
                       double level)
{
  unsigned int i;
  for (i = 0; i + 1 < n; ++i)
  {
    double a = at(img, w, vertical, line, i), b = at(img, w, vertical, line, i + 1);
    if (a < level && b >= level)
    {
      return i + (level - a) / (b - a);
    }
  }
  return -1.0;
}

static struct edge measure(const unsigned char* img, unsigned int w, int vertical, unsigned int line, unsigned int n)
{
  struct edge e;
  unsigned int i;
  double span = HI - LO;
  e.lo = 1e9;
  e.hi = -1e9;
  for (i = 0; i < n; ++i)
  {
    double v = at(img, w, vertical, line, i);
    e.lo = v < e.lo ? v : e.lo;
    e.hi = v > e.hi ? v : e.hi;
  }
  e.pos = crossing(img, w, vertical, line, n, LO + span * 0.5);
  e.width = crossing(img, w, vertical, line, n, LO + span * 0.9) - crossing(img, w, vertical, line, n, LO + span * 0.1);
  return e;
}

// FSR's pixel centres: output pixel j samples input x = (j + 0.5) * in / out, so the boundary at input
// coordinate b is crossed at j = b * out / in - 0.5.
static double expected_edge(double boundary, unsigned int in, unsigned int out)
{
  return boundary * (double)out / (double)in - 0.5;
}

static int edge_ok(const struct edge* e, double want)
{
  return e->pos >= 0 && fabs(e->pos - want) <= 0.5 && e->width > 0 && e->width <= 2.0 && e->lo >= LO - 1 &&
         e->hi <= HI + 1;
}

static double max_step(const unsigned char* img, unsigned int w, unsigned int line, unsigned int n)
{
  double best = 0;
  unsigned int i;
  for (i = 0; i + 1 < n; ++i)
  {
    double d = fabs(at(img, w, 0, line, i + 1) - at(img, w, 0, line, i));
    best = d > best ? d : best;
  }
  return best;
}

int main(void)
{
  struct iw4x32_fsr1_con con;
  unsigned char *in, *out;
  unsigned int gx, gy;
  size_t i, n = (size_t)OUT_W * OUT_H, missed = 0, badAlpha = 0, flatOff = 0;
  int maxDiff = 0;
  struct edge e;
  double want;

  probe_open();
  iw4x32_fsr1_vk_groups(OUT_W, OUT_H, &gx, &gy);
  printf("fsr1 device   %s, %ux%u -> %ux%u, %ux%u groups a pass\n", P.name, IN_W, IN_H, OUT_W, OUT_H, gx, gy);

  // coverage + flat: one run of the flat colour answers both
  make_con(&con, IN_W, IN_H, OUT_W, OUT_H, 0.2f, 0);
  in = pattern(0, IN_W, IN_H);
  out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
  for (i = 0; i < n; ++i)
  {
    const unsigned char* px = out + i * 4u;
    int c, d;
    if (px[0] == SENTINEL_R && px[1] == SENTINEL_G && px[2] == SENTINEL_B && px[3] == SENTINEL_A)
    {
      missed++;
      continue;
    }
    if (px[3] != 255)
    {
      badAlpha++;
    }
    for (c = 0; c < 3; ++c)
    {
      static const int want3[3] = {90, 150, 200};
      d = abs((int)px[c] - want3[c]);
      maxDiff = d > maxDiff ? d : maxDiff;
      flatOff += d > 1;
    }
  }
  gate("coverage", missed == 0 && badAlpha == 0, "%zu of %zu pixels unwritten, %zu with alpha != 255", missed, n,
       badAlpha);
  gate("flat", flatOff == 0, "max channel error %d (90,150,200 in), %zu channels off by more than 1", maxDiff,
       flatOff);
  free(in);
  free(out);

  // edge-x
  make_con(&con, IN_W, IN_H, OUT_W, OUT_H, EDGE_STOPS, 0);
  want = expected_edge(EDGE_X, IN_W, OUT_W);
  in = pattern(1, IN_W, IN_H);
  out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
  e = measure(out, OUT_W, 0, OUT_H / 2u, OUT_W);
  gate("edge-x", edge_ok(&e, want), "crosses at %.2f (want %.2f), 10-90%% in %.2f px, range %.0f..%.0f", e.pos, want,
       e.width, e.lo, e.hi);
  free(out);

  // blind: the same edge through constants made for the wrong input size must fail the same gate
  make_con(&con, IN_W, IN_H, OUT_W, OUT_H, EDGE_STOPS, 1);
  out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
  e = measure(out, OUT_W, 0, OUT_H / 2u, OUT_W);
  gate("blind", !edge_ok(&e, want), "wrong constants cross at %.2f (want %.2f) - the edge gate %s them", e.pos, want,
       edge_ok(&e, want) ? "PASSES" : "refuses");
  free(in);
  free(out);

  // edge-y
  make_con(&con, IN_W, IN_H, OUT_W, OUT_H, EDGE_STOPS, 0);
  want = expected_edge(EDGE_Y, IN_H, OUT_H);
  in = pattern(2, IN_W, IN_H);
  out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
  e = measure(out, OUT_W, 1, OUT_W / 2u, OUT_H);
  gate("edge-y", edge_ok(&e, want), "crosses at %.2f (want %.2f), 10-90%% in %.2f px, range %.0f..%.0f", e.pos, want,
       e.width, e.lo, e.hi);
  free(in);
  free(out);

  // rcas: sharper at 0 stops than at 2, and no clip at 0 on a hard step
  {
    double s0, s2;
    struct edge hard;
    in = pattern(1, IN_W, IN_H);
    make_con(&con, IN_W, IN_H, OUT_W, OUT_H, 0.0f, 0);
    out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
    hard = measure(out, OUT_W, 0, OUT_H / 2u, OUT_W);
    free(out);
    free(in);
    gate("rcas-clip", hard.lo > 0 && hard.hi < 255, "hard step at 0 stops spans %.0f..%.0f (input %d..%d)", hard.lo,
         hard.hi, LO, HI);
    in = pattern(3, IN_W, IN_H);
    make_con(&con, IN_W, IN_H, OUT_W, OUT_H, 0.0f, 0);
    out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
    s0 = max_step(out, OUT_W, OUT_H / 2u, OUT_W);
    free(out);
    make_con(&con, IN_W, IN_H, OUT_W, OUT_H, 2.0f, 0);
    out = run(in, IN_W, IN_H, OUT_W, OUT_H, &con);
    s2 = max_step(out, OUT_W, OUT_H / 2u, OUT_W);
    free(out);
    free(in);
    gate("rcas", s0 > s2, "steepest step %.0f at 0 stops, %.0f at 2 stops", s0, s2);
  }

  vkDestroyDevice(P.device, NULL);
  vkDestroyInstance(P.instance, NULL);
  printf("fsr1 %s\n", failures ? "FAIL" : "ok");
  return failures ? 1 : 0;
}
