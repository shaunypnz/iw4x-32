// IW4x-32: scenefx_probe.c - runs src/post/scenefx_vk.c on a headless Vulkan device and measures what it wrote.
//
// SMAA, against the picture a perfect anti-aliaser would draw (each pixel's exact coverage, mixed in linear light):
//   flat      a flat colour, and a straight edge along the pixel grid, come out untouched (alpha too)
//   slope     an edge at slopes 1/3 .. 1/20: the error against exact coverage drops to less than half
//   turned    the same picture mirrored and turned by 90 degrees gives the same result, mirrored and turned
//   corner    a square's corners stay square
//   blind     the unfiltered picture, and a picture blurred all over, must FAIL the slope or the flat gate
// HDR, in nits read back from the output:
//   paper     white with no scene known is paper white, in HDR10 and in scRGB
//   peak      white in the scene reaches the screen's peak; mid grey is not lifted
//   hud       white the HUD drew over the scene stays at paper white
//   order     a brighter input is never darker on the screen, and nothing passes the peak
//   colour    pure red keeps its BT.2020 coordinates
//   blind     the hud gate must FAIL when the pass is told the frame IS the scene
//
// Build and run: check_scenefx.py. Exit 0 when every gate is ok.

#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/post/scenefx_vk.h"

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
  fprintf(stderr, "scenefx_probe: %s\n", what);
  exit(2);
}

static void* sym(const char* name)
{
  void* fn = (void*)P.gipa(P.instance, name);
  if (!fn)
  {
    fprintf(stderr, "scenefx_probe: %s not exported\n", name);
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
  app.pApplicationName = "iw4x32-scenefx-probe";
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


#define W 203u // not a multiple of the shaders' 8x8 groups
#define H 149u

static int g_failed;

static void gate(const char* name, int ok, const char* fmt, double a, double b)
{
  char text[200];
  snprintf(text, sizeof(text), fmt, a, b);
  printf("scenefx %-7s %s  %s\n", name, ok ? "ok" : "FAIL", text);
  g_failed += !ok;
}

// One run. scene, frame: RGBA8 W x H. hdr NULL: SMAA of `scene` into out8. Else the HDR pass into outF (RGBA).
static void run(const unsigned char* scene, const unsigned char* frame, const struct iw4x32_scenefx_hdr* hdr,
                unsigned char* out8, float* outF)
{
  struct iw4x32_scenefx fx;
  struct iw4x32_scenefx_device dev;
  char err[256] = "";
  VkImage img[2];
  VkDeviceMemory mem[2], upMem[2], downMem;
  VkImageView view[2];
  VkBuffer up[2], down;
  void *upMap[2], *downMap;
  VkCommandPool pool;
  VkCommandPoolCreateInfo pci;
  VkCommandBufferAllocateInfo cai;
  VkCommandBufferBeginInfo bi;
  VkCommandBuffer cmd;
  VkBufferImageCopy copy;
  VkSubmitInfo si;
  VkImage from;
  const unsigned char* in[2];
  size_t i, n = (size_t)W * H;

  in[0] = scene;
  in[1] = frame ? frame : scene;
  dev.gipa = P.gipa;
  dev.instance = P.instance;
  dev.physical = P.physical;
  dev.device = P.device;
  for (i = 0; i < 2; ++i)
  {
    make_image(W, H, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &img[i], &mem[i], &view[i]);
    make_buffer(n * 4u, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up[i], &upMem[i], &upMap[i]);
    memcpy(upMap[i], in[i], n * 4u);
  }
  make_buffer(n * 8u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &down, &downMem, &downMap);
  if (!iw4x32_scenefx_init(&fx, &dev, err, sizeof(err)) ||
      !iw4x32_scenefx_size(&fx, view[0], W, H, err, sizeof(err)) ||
      (hdr && !iw4x32_scenefx_hdr_size(&fx, view[1], view[1], W, H, err, sizeof(err))))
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
  cai.commandBufferCount = 1;
  vkAllocateCommandBuffers(P.device, &cai, &cmd);
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  vkBeginCommandBuffer(cmd, &bi);
  memset(&copy, 0, sizeof(copy));
  copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  copy.imageSubresource.layerCount = 1;
  copy.imageExtent.width = W;
  copy.imageExtent.height = H;
  copy.imageExtent.depth = 1;
  for (i = 0; i < 2; ++i)
  {
    barrier(cmd, img[i], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    vkCmdCopyBufferToImage(cmd, up[i], img[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    barrier(cmd, img[i], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
  }
  if (!iw4x32_scenefx_smaa(&fx, cmd))
  {
    die("smaa recorded nothing");
  }
  from = fx.scene.image;
  if (hdr)
  {
    barrier(cmd, fx.scene.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    if (!iw4x32_scenefx_hdr_record(&fx, cmd, hdr))
    {
      die("hdr recorded nothing");
    }
    from = fx.hdr.image;
  }
  barrier(cmd, from, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT,
          VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
  vkCmdCopyImageToBuffer(cmd, from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &copy);
  vkEndCommandBuffer(cmd);
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  if (vkQueueSubmit(P.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS || vkQueueWaitIdle(P.queue) != VK_SUCCESS)
  {
    die("submit failed");
  }
  if (hdr)
  {
    const uint16_t* half = (const uint16_t*)downMap;
    for (i = 0; i < n * 4u; ++i)
    {
      int e = (half[i] >> 10) & 31, m = half[i] & 1023;
      double v = e ? ldexp(1.0 + m / 1024.0, e - 15) : ldexp(m / 1024.0, -14);
      outF[i] = (float)(half[i] & 0x8000 ? -v : v);
    }
  }
  else
  {
    memcpy(out8, downMap, n * 4u);
  }
  iw4x32_scenefx_close(&fx);
  iw4x32_scenefx_close(&fx); // safe twice
  vkDestroyCommandPool(P.device, pool, NULL);
  for (i = 0; i < 2; ++i)
  {
    vkDestroyImageView(P.device, view[i], NULL);
    vkDestroyImage(P.device, img[i], NULL);
    vkFreeMemory(P.device, mem[i], NULL);
    vkDestroyBuffer(P.device, up[i], NULL);
    vkFreeMemory(P.device, upMem[i], NULL);
  }
  vkDestroyBuffer(P.device, down, NULL);
  vkFreeMemory(P.device, downMem, NULL);
}

static double lin(double c)
{
  return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double srgb(double c)
{
  return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

#define LO 40
#define HI 215

static unsigned char g_a[W * H * 4u], g_b[W * H * 4u], g_c[W * H * 4u], g_d[W * H * 4u];
static float g_f[W * H * 4u];

static void put(unsigned char* p, unsigned int x, unsigned int y, int v)
{
  unsigned char* q = p + ((size_t)y * W + x) * 4u;
  q[0] = q[1] = q[2] = (unsigned char)v;
  q[3] = 77;
}

// Below y = 40.3 + k x (turned: the axes change places) is HI. jag: the pixel's centre decides; full: its coverage.
static void slope(double k, int turned, unsigned char* jag, unsigned char* full)
{
  unsigned int x, y, i;
  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      double u = turned ? y : x, v = turned ? x : y, cover = 0.0;
      for (i = 0; i < 64u; ++i)
      {
        double d = v + 1.0 - (40.3 + k * (u + (i + 0.5) / 64.0));
        cover += (d < 0.0 ? 0.0 : d > 1.0 ? 1.0 : d) / 64.0;
      }
      put(jag, x, y, v + 0.5 > 40.3 + k * (u + 0.5) ? HI : LO);
      put(full, x, y, (int)lround(255.0 * srgb(lin(LO / 255.0) + (lin(HI / 255.0) - lin(LO / 255.0)) * cover)));
    }
  }
}

static double error_of(const unsigned char* a, const unsigned char* b)
{
  double sum = 0.0;
  unsigned int x, y;
  for (y = 8; y < H - 8; ++y)
  {
    for (x = 8; x < W - 8; ++x)
    {
      size_t i = ((size_t)y * W + x) * 4u;
      double d = lin(a[i] / 255.0) - lin(b[i] / 255.0);
      sum += d * d;
    }
  }
  return sqrt(sum);
}

static int worst_diff(const unsigned char* a, const unsigned char* b)
{
  size_t i;
  int worst = 0;
  for (i = 0; i < sizeof(g_a); ++i)
  {
    int d = abs((int)a[i] - (int)b[i]);
    worst = d > worst ? d : worst;
  }
  return worst;
}

static void smaa_gates(void)
{
  static const double ks[] = {1.0 / 3.0, 1.0 / 5.0, 1.0 / 8.0, 1.0 / 13.0, 1.0 / 20.0};
  double worst = 0.0, ratio;
  unsigned int x, y, i;
  int turned, flat, diff = 0;

  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      put(g_a, x, y, x < 60 ? LO : y < 70 ? 120 : HI);
    }
  }
  // the T where the two edges meet is a corner: the gate below has those. Here, away from it
  run(g_a, NULL, NULL, g_b, NULL);
  flat = 0;
  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      size_t at = ((size_t)y * W + x) * 4u;
      if (!(abs((int)x - 60) < 36 && abs((int)y - 70) < 36))
      {
        for (i = 0; i < 4u; ++i)
        {
          int d = abs((int)g_a[at + i] - (int)g_b[at + i]);
          flat = d > flat ? d : flat;
        }
      }
    }
  }
  gate("flat", flat <= 1, "largest change %.0f of 255 on flat colour and straight edges", flat, 0);

  for (turned = 0; turned < 2; ++turned)
  {
    for (i = 0; i < sizeof(ks) / sizeof(ks[0]); ++i)
    {
      slope(ks[i], turned, g_a, g_c);
      run(g_a, NULL, NULL, g_b, NULL);
      ratio = error_of(g_b, g_c) / error_of(g_a, g_c);
      printf("scenefx         1/%.0f%s: error %.3f -> %.3f\n", 1.0 / ks[i], turned ? " turned" : "",
             error_of(g_a, g_c), error_of(g_b, g_c));
      worst = ratio > worst ? ratio : worst;
    }
  }
  gate("slope", worst < 0.5, "worst slope keeps %.0f%% of the jagged error", worst * 100.0, 0);

  // mirrored left-right and upside down, then back: the same picture
  slope(1.0 / 5.0, 0, g_a, g_c);
  run(g_a, NULL, NULL, g_b, NULL);
  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      memcpy(g_c + ((size_t)y * W + x) * 4u, g_a + ((size_t)(H - 1 - y) * W + (W - 1 - x)) * 4u, 4);
    }
  }
  run(g_c, NULL, NULL, g_d, NULL);
  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      int d = abs((int)g_b[((size_t)y * W + x) * 4u] - (int)g_d[((size_t)(H - 1 - y) * W + (W - 1 - x)) * 4u]);
      diff = d > diff ? d : diff;
    }
  }
  gate("turned", diff <= 2, "mirrored picture differs by at most %.0f of 255", diff, 0);

  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      put(g_a, x, y, x >= 50 && x < 120 && y >= 40 && y < 110 ? HI : LO);
    }
  }
  run(g_a, NULL, NULL, g_b, NULL);
  diff = worst_diff(g_a, g_b);
  gate("corner", diff <= 30, "a square's corner moves by at most %.0f of 255", diff, 0);

  slope(1.0 / 8.0, 0, g_a, g_c);
  ratio = error_of(g_a, g_c) / error_of(g_a, g_c);
  for (y = 0; y < H; ++y) // a picture blurred all over: smooth slopes, but its straight edges move
  {
    for (x = 0; x < W; ++x)
    {
      put(g_d, x, y, x < 60 ? LO : HI);
      put(g_b, x, y, x < 59 ? LO : x < 61 ? (LO + HI) / 2 : HI);
    }
  }
  gate("blind", ratio >= 0.5 && worst_diff(g_d, g_b) > 1, "unfiltered keeps %.0f%%, a blur moves %.0f: both refused",
       ratio * 100.0, worst_diff(g_d, g_b));
}

static double from_pq(double e)
{
  double p = pow(e, 1.0 / 78.84375), t = p - 0.8359375;
  return 10000.0 * pow((t > 0.0 ? t : 0.0) / (18.8515625 - 18.6875 * p), 1.0 / 0.1593017578125);
}

static double nits_at(unsigned int x, unsigned int y, int c)
{
  return from_pq(g_f[((size_t)y * W + x) * 4u + (unsigned int)c]);
}

static void hdr_gates(void)
{
  struct iw4x32_scenefx_hdr how = {1, 0, 200.0f, 1000.0f};
  unsigned int x, y;
  double a, b, last, top;
  int falls = 0;

  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      int v = (int)(x * 255u / (W - 1u)); // 0..255 across; the scene has it everywhere
      put(g_a, x, y, y < 100 ? v : 60);
      put(g_b, x, y, y < 100 ? v : (x < 100 ? 255 : 60)); // the frame: a white HUD box over dark scene
    }
  }
  run(g_a, g_b, &how, NULL, g_f);
  a = nits_at(W - 1, 40, 0);
  how.pq = 0;
  run(g_a, g_b, &how, NULL, g_f);
  b = g_f[((size_t)40 * W + W - 1) * 4u] * 80.0;
  gate("paper", fabs(a - 200.0) < 4.0 && fabs(b - 200.0) < 1.0, "white is %.1f nits (HDR10), %.1f (scRGB)", a, b);

  how.pq = 1;
  how.hasScene = 1;
  run(g_a, g_b, &how, NULL, g_f);
  a = nits_at(W - 1, 40, 0);
  b = nits_at(W / 2, 40, 0) / (200.0 * lin((double)((W / 2) * 255u / (W - 1u)) / 255.0));
  gate("peak", fabs(a - 1000.0) < 20.0 && fabs(b - 1.0) < 0.03, "scene white is %.0f nits, mid grey is x%.3f", a, b);
  a = nits_at(50, 125, 0);
  gate("hud", fabs(a - 200.0) < 4.0, "HUD white is %.1f nits", a, 0);
  last = top = 0.0;
  for (x = 0; x < W; ++x)
  {
    double v = nits_at(x, 40, 1);
    falls += v < last * 0.985 - 0.02; // the dither is +-0.5 of a 10-bit step
    last = v;
    top = v > top ? v : top;
  }
  gate("order", !falls && top < 1020.0, "%.0f steps down over the ramp, brightest %.0f nits", falls, top);

  run(g_b, g_b, &how, NULL, g_f);
  a = nits_at(50, 125, 0);
  gate("blind", !(fabs(a - 200.0) < 4.0), "told the frame is the scene, HUD white is %.0f nits: refused", a, 0);

  for (y = 0; y < H; ++y)
  {
    for (x = 0; x < W; ++x)
    {
      size_t i = ((size_t)y * W + x) * 4u;
      g_a[i] = 255;
      g_a[i + 1] = g_a[i + 2] = 0;
      g_a[i + 3] = 255;
    }
  }
  how.hasScene = 0;
  run(g_a, NULL, &how, NULL, g_f);
  a = nits_at(20, 20, 0) / 200.0;
  b = nits_at(20, 20, 1) / 200.0;
  gate("colour", fabs(a - 0.6274) < 0.012 && fabs(b - 0.0691) < 0.003, "red is %.4f, %.4f of white in BT.2020", a, b);
}

int main(void)
{
  probe_open();
  printf("scenefx device  %s\n", P.name);
  smaa_gates();
  hdr_gates();
  vkDestroyDevice(P.device, NULL);
  vkDestroyInstance(P.instance, NULL);
  return g_failed ? 1 : 0;
}
