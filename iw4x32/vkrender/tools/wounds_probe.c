// IW4x-32: wounds_probe.c - paints wounds on a test body with src/post/wounds_vk.c on a headless Vulkan device.
//
// The body is a leaning cylinder, an arm hangs in front of it, there is ground, sky, and a gun held to the eye in the
// front of the depth range. Its depth and its picture come from here; what the pass did to the picture is measured:
//   place     a point on the body comes back out of the numbers the shader gets, to a hundredth of the radius
//   painted   the middle of the wound is dark, and red outweighs green around it
//   round     it follows the body: seen from the side it is narrower than from the front
//   outside   everything further from the hit than its radius is untouched
//   behind    the arm in front, the gun, the sky are untouched
//   light     a body in half the light gets a wound in half the light
//   none      a wound behind the eye, far away, or with nonsense numbers records nothing
//
// Build and run: check_wounds.py. Exit 0 when every gate is ok; argv[1] is a file for the picture (PPM).

#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/post/wounds_vk.h"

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
PFN(QueueSubmit);
PFN(QueueWaitIdle);
PFN(DestroyDevice);
PFN(DestroyInstance);
#undef PFN

static int die(const char* what)
{
  fprintf(stderr, "wounds_probe: %s\n", what);
  exit(2);
}

static void* sym(const char* name)
{
  void* fn = (void*)P.gipa(P.instance, name);
  if (!fn)
  {
    fprintf(stderr, "wounds_probe: %s not exported\n", name);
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
  app.pApplicationName = "iw4x32-wounds-probe";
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
    if (fam[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
    {
      P.family = i;
      break;
    }
  }
  if (P.family == UINT32_MAX)
  {
    die("no graphics queue");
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

static void make_image(unsigned int w, unsigned int h, VkFormat format, VkImageUsageFlags usage, VkImage* img,
                       VkDeviceMemory* m, VkImageView* view)
{
  VkImageCreateInfo ci;
  VkImageViewCreateInfo vi;
  VkMemoryRequirements req;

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
  vi.format = format;
  vi.subresourceRange.aspectMask = format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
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

static void barrier(VkCommandBuffer cmd, VkImage img, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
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
  b.subresourceRange.aspectMask = aspect;
  b.subresourceRange.levelCount = 1;
  b.subresourceRange.layerCount = 1;
  vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, NULL, 0, NULL, 1, &b);
}



#define W 640
#define H 480

static int g_failed;

static void gate(const char* name, int ok, const char* fmt, double a, double b)
{
  char text[200];
  snprintf(text, sizeof(text), fmt, a, b);
  printf("wounds %-7s %s  %s\n", name, ok ? "ok" : "FAIL", text);
  g_failed += !ok;
}

typedef struct { float x, y, z; } v3;
static v3 V(float x, float y, float z) { v3 r = {x, y, z}; return r; }
static v3 add(v3 a, v3 b, float s) { return V(a.x + b.x * s, a.y + b.y * s, a.z + b.z * s); }
static float dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static v3 norm(v3 a) { return add(V(0, 0, 0), a, 1.0f / sqrtf(dot(a, a))); }

// Where a ray meets a capped cylinder's side: the distance, or 1e9.
static float tube(v3 o, v3 d, v3 c, v3 ax, float r, float half, v3* n)
{
  v3 m = add(o, c, -1.0f);
  v3 dp = add(d, ax, -dot(d, ax)), mp = add(m, ax, -dot(m, ax));
  float A = dot(dp, dp), B = dot(dp, mp), C = dot(mp, mp) - r * r, D = B * B - A * C, t;
  v3 p;
  if (D < 0.0f || A < 1e-9f) return 1e9f;
  t = (-B - sqrtf(D)) / A;
  p = add(m, d, t);
  if (t < 1.0f || fabsf(dot(p, ax)) > half) return 1e9f;
  *n = norm(add(p, ax, -dot(p, ax)));
  return t;
}

enum { SKY, GROUND, BODY, ARM, GUN };
static unsigned char color[W * H * 4], after[W * H * 4], kind[W * H];
static float depth[W * H];
static v3 where[W * H];
static struct iw4x32_wounds_view view;
static const v3 BODY_AT = {60.0f, 0.0f, 44.0f}, ARM_AT = {51.0f, -5.5f, 44.0f};
#define BODY_R 7.5f

// The camera stands at eye, looks along +x, z up; the engine's own projection: z / w = 1 at the far end.
static void scene(v3 eye, float light)
{
  const float tx = 0.5f, ty = tx * H / W, znear = 4.0f;
  const v3 lean = norm(V(0.25f, 0.12f, 1.0f)), sun = norm(V(-0.6f, 0.5f, 0.7f));
  int x, y;
  float clip[4][4] = {{0, -1.0f / tx, 0, 0}, {0, 0, 1.0f / ty, 0}, {1, 0, 0, -znear}, {1, 0, 0, 0}};
  memcpy(view.clip, clip, sizeof(clip));
  view.eye[0] = eye.x; view.eye[1] = eye.y; view.eye[2] = eye.z;
  view.vp.x = view.vp.y = 0.0f; view.vp.width = W; view.vp.height = H;
  view.vp.minDepth = 1.0f / 64.0f; view.vp.maxDepth = 1.0f;
  for (y = 0; y < H; y++)
    for (x = 0; x < W; x++)
    {
      const int i = y * W + x;
      const v3 d = V(1.0f, -((x + 0.5f) * 2.0f / W - 1.0f) * tx, -((y + 0.5f) * 2.0f / H - 1.0f) * ty);
      float best = 1e9f, t, shade;
      v3 n = V(0, 0, 1), m;
      int k = SKY;
      unsigned char* c = &color[i * 4];
      const float cloth = 0.88f + 0.12f * sinf(x * 1.9f) * sinf(y * 1.7f);
      if (d.z < 0.0f) { best = -eye.z / d.z; k = GROUND; }
      if ((t = tube(eye, d, BODY_AT, lean, BODY_R, 26.0f, &m)) < best) { best = t; k = BODY; n = m; }
      if ((t = tube(eye, d, ARM_AT, V(0, 0, 1), 2.2f, 14.0f, &m)) < best) { best = t; k = ARM; n = m; }
      depth[i] = k == SKY ? 1.0f : view.vp.minDepth + (1.0f - view.vp.minDepth) * (1.0f - znear / best);
      where[i] = add(eye, d, best);
      if (x > W * 3 / 4 && y > H * 3 / 4) { k = GUN; depth[i] = 0.01f; }
      shade = (0.35f + 0.65f * fmaxf(0.0f, dot(n, sun))) * light;
      kind[i] = (unsigned char)k;
      c[0] = (unsigned char)(255 * (k == SKY ? 0.6f : k == GUN ? 0.12f : (k == GROUND ? 0.55f : k == ARM ? 0.42f : 0.40f * cloth) * shade));
      c[1] = (unsigned char)(255 * (k == SKY ? 0.7f : k == GUN ? 0.12f : (k == GROUND ? 0.48f : k == ARM ? 0.42f : 0.41f * cloth) * shade));
      c[2] = (unsigned char)(255 * (k == SKY ? 0.8f : k == GUN ? 0.13f : (k == GROUND ? 0.36f : k == ARM ? 0.34f : 0.33f * cloth) * shade));
      c[3] = 200;
    }
}

static struct iw4x32_wounds fx;
static VkBuffer up, down;
static void *upMap, *downMap;
static VkImage img, dep;
static VkCommandBuffer cmd;

static uint32_t paint(const struct iw4x32_wound* w, uint32_t n)
{
  VkCommandBufferBeginInfo bi;
  VkSubmitInfo si;
  VkBufferImageCopy r;
  uint32_t drawn;
  const VkPipelineStageFlags all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
  const VkAccessFlags rw = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

  memcpy(upMap, color, sizeof(color));
  memcpy((char*)upMap + sizeof(color), depth, sizeof(depth));
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  vkBeginCommandBuffer(cmd, &bi);
  barrier(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, rw, all, all);
  barrier(cmd, dep, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, rw, all, all);
  memset(&r, 0, sizeof(r));
  r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  r.imageSubresource.layerCount = 1;
  r.imageExtent.width = W; r.imageExtent.height = H; r.imageExtent.depth = 1;
  vkCmdCopyBufferToImage(cmd, up, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
  r.bufferOffset = sizeof(color);
  r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
  vkCmdCopyBufferToImage(cmd, up, dep, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
  barrier(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, rw, rw, all, all);
  barrier(cmd, dep, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, rw, rw, all, all);
  drawn = iw4x32_wounds_record(&fx, cmd, w, n, &view);
  barrier(cmd, img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rw, rw, all, all);
  r.bufferOffset = 0;
  r.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
  vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, down, 1, &r);
  vkEndCommandBuffer(cmd);
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  if (vkQueueSubmit(P.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) die("vkQueueSubmit failed");
  vkQueueWaitIdle(P.queue);
  memcpy(after, downMap, sizeof(after));
  return drawn;
}

// A hit on what is drawn at this pixel, blowing back at the shooter's side.
static struct iw4x32_wound hit(int x, int y, v3 out, float radius, float seed, int k)
{
  struct iw4x32_wound w;
  const v3 p = where[y * W + x];
  w.pos[0] = p.x; w.pos[1] = p.y; w.pos[2] = p.z;
  w.out[0] = out.x; w.out[1] = out.y; w.out[2] = out.z;
  w.radius = radius; w.age = 9.0f; w.seed = seed; w.strength = 1.0f; w.kind = k;
  return w;
}

static int changed(int i) { return memcmp(&color[i * 4], &after[i * 4], 4) != 0; }

static void save(const char* path)
{
  FILE* f = fopen(path, "wb");
  int i;
  if (!f) die("cannot write the picture");
  fprintf(f, "P6 %d %d 255\n", W, H);
  for (i = 0; i < W * H; i++) fwrite(&after[i * 4], 1, 3, f);
  fclose(f);
}

int main(int argc, char** argv)
{
  struct iw4x32_wounds_device dev;
  struct iw4x32_wounds_push push;
  struct iw4x32_wound w, some[6];
  VkDeviceMemory m;
  VkImageView cv, dv;
  VkCommandPoolCreateInfo pi;
  VkCommandPool pool;
  VkCommandBufferAllocateInfo ai;
  char err[200] = "";
  int i, cx, cy, n, wide = 0, tall = 0, bad = 0, seen = 0;
  float sum[2][3] = {{0}}, worst = 0.0f;

  probe_open();
  printf("wounds device  %s\n", P.name);
  make_image(W, H, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &img, &m, &cv);
  make_image(W, H, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, &dep, &m, &dv);
  make_buffer(sizeof(color) + sizeof(depth), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, &up, &m, &upMap);
  make_buffer(sizeof(color), VK_BUFFER_USAGE_TRANSFER_DST_BIT, &down, &m, &downMap);
  memset(&pi, 0, sizeof(pi));
  pi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  pi.queueFamilyIndex = P.family;
  vkCreateCommandPool(P.device, &pi, NULL, &pool);
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = pool;
  ai.commandBufferCount = 1;
  vkAllocateCommandBuffers(P.device, &ai, &cmd);
  memset(&dev, 0, sizeof(dev));
  dev.gipa = P.gipa; dev.instance = P.instance; dev.physical = P.physical; dev.device = P.device;
  if (!iw4x32_wounds_depth_ok(P.gipa, P.instance, P.physical, VK_FORMAT_D32_SFLOAT) ||
      !iw4x32_wounds_init(&fx, &dev, VK_FORMAT_R8G8B8A8_UNORM, err, sizeof(err)) ||
      !iw4x32_wounds_size(&fx, cv, dep, VK_FORMAT_D32_SFLOAT, W, H, err, sizeof(err)))
  {
    printf("wounds open    FAIL  %s\n", err);
    return 1;
  }

  scene(V(0, 0, 50), 1.0f);
  cx = W / 2; cy = H / 2 + 20;
  w = hit(cx, cy, V(-1, 0.1f, 0.05f), 5.0f, 3.0f, 1);

  // place: every body pixel's own point through the push constants, against its true distance from the hit
  if (!iw4x32_wounds_place(&w, &view, &push)) die("the wound was not in the picture");
  for (i = 0; i < W * H; i += 7)
  {
    float l[3], x, y, z, ww, far = 0.0f, near = 0.0f;
    const float* p = &where[i].x;
    int k;
    if (kind[i] != BODY) continue;
    x = (i % W + 0.5f - push.view[0]) * push.view[2] - 1.0f;
    y = (i / W + 0.5f - push.view[1]) * push.view[3] - 1.0f;
    z = (depth[i] - push.range[0]) / (push.range[1] - push.range[0]);
    ww = push.dy[3] / (z - push.dx[3]);
    for (k = 0; k < 3; k++)
    {
      l[k] = (push.dx[k] * x - push.dy[k] * y + push.d1[k]) * ww + push.d0[k];
      near += l[k] * l[k] * 25.0f;
      far += (p[k] - w.pos[k]) * (p[k] - w.pos[k]);
    }
    worst = fmaxf(worst, fabsf(sqrtf(near) - sqrtf(far)));
  }
  gate("place", worst < 0.05f, "worst error %.4f units", worst, 0);

  n = (int)paint(&w, 1);
  i = cy * W + cx;
  gate("painted", n == 1 && after[i * 4] < color[i * 4] / 3 && after[i * 4 + 1] < color[i * 4 + 1] / 6, "middle red %.0f of %.0f", after[i * 4], color[i * 4]);
  for (i = 0; i < W * H; i++)
  {
    const float d = sqrtf(powf(where[i].x - w.pos[0], 2) + powf(where[i].y - w.pos[1], 2) + powf(where[i].z - w.pos[2], 2));
    int k;
    if (!changed(i)) continue;
    seen++;
    bad += kind[i] != BODY ? 1000000 : d > 5.0f * 1.8f || after[i * 4 + 3] != 200;
    for (k = 0; k < 3; k++) { sum[0][k] += color[i * 4 + k]; sum[1][k] += after[i * 4 + k]; }
  }
  gate("red", sum[1][0] / sum[0][0] > 1.6f * sum[1][1] / sum[0][1], "red keeps %.2f of itself, green %.2f", sum[1][0] / sum[0][0], sum[1][1] / sum[0][1]);
  gate("outside", bad % 1000000 == 0 && seen > 500, "%.0f of %.0f changed pixels too far away", bad % 1000000, seen);

  // the arm hangs in front of a wound that reaches behind it
  for (cx = W / 2; kind[cy * W + cx] != ARM; cx++) { if (cx == W - 1) die("no arm in the picture"); }
  w = hit(cx - 4, cy, V(-1, -0.2f, 0), 5.0f, 8.0f, 1);
  paint(&w, 1);
  for (bad = seen = 0, i = 0; i < W * H; i++) { seen += changed(i); bad += changed(i) && kind[i] != BODY; }
  gate("behind", bad == 0 && seen > 200, "%.0f of %.0f changed pixels are not the body's", bad, seen);

  // the same hit from the front, and at the body's edge
  w = hit(W / 2, cy, V(-1, 0, 0), 4.0f, 3.0f, 0);
  paint(&w, 1);
  for (seen = 0, i = 0; i < W * H; i++) seen += changed(i);
  for (cx = 0; kind[cy * W + cx] != BODY; cx++) { }
  w = hit(cx + 3, cy, V(-0.2f, 1, 0), 4.0f, 3.0f, 0);
  paint(&w, 1);
  for (bad = 0, i = 0; i < W * H; i++) bad += changed(i);
  gate("round", bad > 50 && bad < seen * 3 / 4, "%.0f pixels from the side, %.0f from the front", bad, seen);

  // light: the same wound with the lamp at one half
  w = hit(W / 2, cy, V(-1, 0, 0), 5.0f, 3.0f, 1);
  paint(&w, 1);
  for (wide = 0, i = 0; i < W * H; i++) wide += changed(i) ? after[i * 4] : 0;
  scene(V(0, 0, 50), 0.5f);
  paint(&w, 1);
  for (tall = 0, i = 0; i < W * H; i++) tall += changed(i) ? after[i * 4] : 0;
  gate("light", fabsf((float)tall / wide - 0.5f) < 0.04f, "half the lamp gives %.3f of the wound's light", (double)tall / wide, 0);

  // nothing to draw
  scene(V(0, 0, 50), 1.0f);
  for (i = 0; i < 6; i++) some[i] = w;
  some[0].pos[0] = -100.0f; some[1].pos[0] = 9000.0f; some[2].pos[1] = NAN;
  some[3].out[0] = some[3].out[1] = some[3].out[2] = 0.0f; some[4].radius = 0.0f; some[5].strength = 0.0f;
  n = (int)paint(some, 6);
  gate("none", n == 0 && memcmp(color, after, sizeof(color)) == 0, "%.0f drawn", n, 0);

  if (argc > 1)
  {
    scene(V(26, 0, 47), 1.0f);
    some[0] = hit(300, 120, V(-1, 0.1f, 0), 5.0f, 3.0f, 1);
    some[1] = hit(250, 260, V(-1, 0.5f, 0), 3.6f, 21.0f, 0);
    some[2] = hit(330, 290, V(-1, -0.2f, 0), 3.6f, 77.0f, 0);
    some[3] = hit(290, 400, V(-1, 0.1f, 0), 5.0f, 140.0f, 1);
    paint(some, 4);
    save(argv[1]);
  }
  iw4x32_wounds_drop(&fx);
  return g_failed ? 1 : 0;
}
