#ifndef IW4X32_VK_BACKEND_H
#define IW4X32_VK_BACKEND_H
// IW4x-32: the direct Vulkan backend - instance, device, surface, swapchain, one pipeline, and
// the frame that comes out of it. No Direct3D, no DXVK, nothing translated.
//
//
// This is the foundation the renderer epic builds on: everything a real renderer needs before it
// can draw the game. It is written for the native Linux runtime (the SDL2 window user32 makes for
// the PE is the surface), and the smoke probe (tests/direct_vulkan_probe.c) runs it stand-alone.
//
// Deliberately NOT here yet: shader/asset conversion, materials, world geometry, models, effects,
// depth/stencil, MSAA, multiple render passes, or Windows/WGL/Xcb surface plumbing beyond what SDL
// gives us. A frame from this file proves a Vulkan device, a swapchain and a present - it is not
// game rendering, and nothing may report it as that.
//
// Every entry point comes from vkGetInstanceProcAddr; the only Vulkan symbol this file needs at
// link time is that one, so the Vulkan loader is what the probe actually runs on is visible to the
// checks (which library it is, and what it named itself).

#include <SDL2/SDL.h>
#include <SDL2/SDL_vulkan.h>
#include <vulkan/vulkan.h>

#include "backend.h"

#define VK_BACKEND_MAX_IMAGES 8 // swapchain images we hold views and framebuffers for
#define VK_BACKEND_MAX_DEVICES 16 // physical devices / queue families considered at once
#define VK_BACKEND_MAX_FORMATS 16 // surface formats and present modes considered at once
#define VK_BACKEND_VERTEX_COUNT 30 // two triangles per rectangle, five rectangles
#define VK_BACKEND_NAME_CHARS 64

// The one test frame this backend can be asked for: a background and four flat cells at fixed
// places. Fixed, because the check has to know where to look - "some pixels are lit" is not a
// test frame. The colours are the probe's, not the game's.
struct vk_probe_frame
{
  unsigned char background[4]; // R G B A, 0-255
  unsigned char cell[4][4]; // the four cells, in the order vk_probe_rects() returns them
};

// What this backend did. d3d9 / dxvk stay 0 here by construction: they are the numbers a check
// reads to tell a direct Vulkan frame from a translated one.
struct vk_backend_counts
{
  unsigned int vkSymbols; // entry points resolved through vkGetInstanceProcAddr
  unsigned int instance; // VkInstance created
  unsigned int device; // VkDevice created
  unsigned int surface; // VkSurfaceKHR on the native window
  unsigned int swapchain; // VkSwapchainKHR created
  unsigned int images; // swapchain images it holds views for
  unsigned int present; // frames presented through that swapchain
  unsigned int draw; // draw calls it issued
  unsigned int clear; // render passes that cleared
  unsigned int readback; // swapchain images copied back to CPU memory
  unsigned int d3d9; // Direct3DCreate9/Ex calls: always 0 for this backend
  unsigned int dxvk; // DXVK libraries loaded for rendering: always 0 for this backend
};

struct vk_backend_stats
{
  struct vk_backend_counts counts;
  char api[16]; // the Vulkan apiVersion the instance asked for
  char deviceName[VK_BACKEND_NAME_CHARS]; // what the physical device named itself
  char deviceType[24]; // integrated / discrete / virtual / cpu
  char format[48]; // the swapchain format + colourspace it picked
  char presentMode[24]; // fifo / mailbox / immediate
  unsigned int apiVersion; // the device's, packed as Vulkan packs it
  unsigned int width, height; // the swapchain extent
  unsigned int windowed; // 1 while the window is a bounded, decorated window
  unsigned int maxLuma; // the last frame read back: brightest sampled luma
  unsigned int meanLuma; // its mean luma
  unsigned int distinct; // distinct lumas in it (one = a fill, not a pattern)
  unsigned int sampled; // pixels it measured
  double nonblack; // fraction of those pixels above the black threshold
  unsigned int cellRgba[4][4]; // the four cells as the read-back really shows them
  unsigned int backgroundRgba[4]; // the background as the read-back shows it
  int readbackOk; // 1 when a frame was actually copied back and measured
};

// The backend's state. One window, one device, one swapchain, one pipeline, and the objects a
// frame needs. vk_backend_close() frees whatever exists, so it doubles as the failed-init
// cleanup: init calls it on the way out with only the partial tree built.
struct vk_backend
{
  void* lib; // dlopen'd libvulkan.so.1 (or $IW4X_VULKAN_LIB)
  char libName[VK_BACKEND_NAME_CHARS]; // its file name only - the path stays out of reports
  PFN_vkGetInstanceProcAddr gipa; // the one symbol read off the library
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  uint32_t queueFamily;
  VkQueue queue;
  VkSurfaceKHR surface;
  VkSwapchainKHR swapchain;
  VkFormat format;
  VkColorSpaceKHR colorSpace;
  VkExtent2D extent;
  VkPresentModeKHR presentMode;
  uint32_t imageCount;
  VkImage images[VK_BACKEND_MAX_IMAGES];
  VkImageView views[VK_BACKEND_MAX_IMAGES];
  VkFramebuffer buffers[VK_BACKEND_MAX_IMAGES];
  VkRenderPass renderPass;
  VkPipelineLayout pipelineLayout;
  VkPipeline pipeline;
  VkBuffer vertices;
  VkDeviceMemory verticesMemory;
  VkDeviceSize verticesSize;
  VkBuffer staging;
  VkDeviceMemory stagingMemory;
  VkDeviceSize stagingSize;
  VkDeviceSize stagingRowBytes; // the copied-back frame is packed: width * 4
  VkCommandPool commandPool;
  VkCommandBuffer command;
  VkSemaphore acquired;
  VkSemaphore presented;
  VkFence frameFence;
  VkFence stagingFence;
  uint32_t stagingFamily; // the queue family that may copy to the staging buffer
  VkPhysicalDeviceProperties props;
  VkPhysicalDeviceMemoryProperties memory;
  struct vk_backend_counts counts;
  // the last frame copied back, measured
  struct vk_backend_stats frame;
  int frameMeasured; // 1 once a frame has been copied back and measured
  int windowDecorated; // the window was checked decorated at init (the box's window policy)
  // IW4x-32 (vkrun): the copied-back frame can be KEPT, so a caller can write it out (a PPM of the
  // frame a Vulkan swapchain really handed over) instead of only its summary numbers. keepFrame is
  // set before init; the copy is made by the same pass that measures it and freed by close().
  int keepFrame;
  unsigned char* readback;
  unsigned int readbackW, readbackH, readbackPitch;
};

// The five rectangles of the test pattern in NDC (x0, y0, x1, y1): the background first, then the
// four cells. The vertex builder and the frame reader share this so the colours it writes and the
// places they are looked for cannot drift apart.
void vk_probe_rects(float rects[5][4]);

// Bring the backend up on an existing SDL window: instance -> physical device that presents to
// that surface -> logical device and queue -> surface -> swapchain -> render pass -> pipeline ->
// framebuffers -> staging buffer. On failure it fills `err` with the step that failed and has
// already released everything it created. Returns 1 on a working swapchain.
int vk_backend_init(struct vk_backend* vk, SDL_Window* window, char* err, size_t errSize);

// Draw and present `frames` copies of the test pattern, then copy the last one back to CPU memory
// and measure it (filling vk_backend_stats.frame). Presenting is what proves the swapchain works;
// the copy-back is what proves the frame is the one that went to it.
int vk_backend_run(struct vk_backend* vk, const struct vk_probe_frame* pattern, unsigned int frames,
                   char* err, size_t errSize);

// Tear everything down (safe to call twice, and safe after a partial init).
void vk_backend_close(struct vk_backend* vk);

// The counters and the last measured frame.
void vk_backend_stats(const struct vk_backend* vk, struct vk_backend_stats* out);

// The copied-back frame itself, when keepFrame was set: pixels, width, height and row pitch. NULL
// when no frame was kept (keepFrame off, or nothing was measured yet). Valid until close().
const unsigned char* vk_backend_pixels(const struct vk_backend* vk, unsigned int* width, unsigned int* height,
                                       unsigned int* pitch);

// Record what this backend proved into the backend contract (backend.h): the vk_active evidence,
// the Vulkan device's own name, and one call per thing it did. A check reads the contract's line,
// so the identity and the evidence come from the same run that drew the frame.
// record_init is the half the contract needs BEFORE it will call the backend initialized (the
// device, surface and swapchain exist by then); record_frame adds the drawing calls, which only
// exist after a run. record() is both.
void vk_backend_record_init(struct vk_backend* vk);
void vk_backend_record_frame(struct vk_backend* vk);
void vk_backend_record(struct vk_backend* vk);

#endif
