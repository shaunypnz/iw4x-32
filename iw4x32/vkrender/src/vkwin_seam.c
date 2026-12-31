/* IW4x-32: vkwin_seam.c - what the loader half answered, on the x64 DLL.
 *
 * Two call-backs src/backend makes into the loader (the display state the game asked for, the
 * present count the loader's Vulkan half timed on) are the whole seam between the vendored
 * backend source and this DLL. Each answer is the x64 shape of the 32-bit one, in the file the
 * backend source would have reached.
 *
 */
#include "vkwin_d3d9.h"
#include "vkrun.h"
#include "vkrender.h"

#include <stdio.h>
#include <string.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

/* IW4x-32: vkrender_vk.c's procedure lookup (vkrender.h declares it only after <vulkan/vulkan.h>) */
PFN_vkVoidFunction vkrender_proc(VkInstance instance, const char* name);

// Retrieves the current display's virtual desktop dimensions and sets output pointers if provided.
void d3d9_display_state(int* fullscreen, u32* width, u32* height, u32* applied)
{
  DEVMODEW desktop;

  if (fullscreen)
    *fullscreen = 0;
  if (width)
    *width = 0;
  if (height)
    *height = 0;
  if (applied)
    *applied = 0;

  // The desktop the game's window sits on: the virtual desktop a box client is given, the real
  // one elsewhere - the same question step 1 asks for its adapter-mode answer, and the answer it
  // gives is the one a d3d9 runtime gives (the desktop, not the window).
  memset(&desktop, 0, sizeof(desktop));
  desktop.dmSize = (WORD)sizeof(desktop);
  if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &desktop) || desktop.dmPelsWidth == 0)
    return;

  if (width)
    *width = desktop.dmPelsWidth;
  if (height)
    *height = desktop.dmPelsHeight;
  if (applied)
    *applied = 1;
}

// Prints a message to standard output when the present count is one or a multiple of sixty.
void vkrun_on_present(unsigned int presents)
{
  static unsigned int last;

  if (presents != last + 1u)
  {
    last = presents; // the count ran ahead of this hook (a restart) - note it, say nothing
    return;
  }
  last = presents;

  // The census the 32-bit line printed on the same cadence the backend prints on: the first
  // present, then every sixtieth. Until the display that puts the frame in the window lands
  // (the next step of this seam's caller), the count is the proof the engine's presents reached
  // the backend.
  if (presents == 1u || presents % 60u == 0u)
  {
    printf("vkwin present %u\n", presents);
    fflush(stdout);
  }
}

// IW4x-32: Vulkan surface and swapchain management on the game's window handle
static VkSurfaceKHR vk_surface = VK_NULL_HANDLE;
static VkSwapchainKHR vk_swapchain = VK_NULL_HANDLE;
static uint32_t vk_image_count = 0;

// Initializes the Vulkan surface and swapchain for a given window handle.
int vkwin_seam_init(HWND hwnd)
{
  struct vkrender_vk* vk = vkrender_vk();
  PFN_vkCreateWin32SurfaceKHR create_surface;
  PFN_vkGetPhysicalDeviceSurfaceSupportKHR check_support;
  PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR get_caps;
  PFN_vkGetPhysicalDeviceSurfaceFormatsKHR get_formats;
  PFN_vkGetPhysicalDeviceSurfacePresentModesKHR get_modes;
  PFN_vkCreateSwapchainKHR create_swapchain;

  if (!vk->ok)
    return 0;

  if (vk_surface != VK_NULL_HANDLE)
    return 1;

  PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)vkrender_proc(vk->instance, "vkGetInstanceProcAddr");
  if (!gipa)
    return 0;

  create_surface = (PFN_vkCreateWin32SurfaceKHR)gipa(vk->instance, "vkCreateWin32SurfaceKHR");
  check_support = (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)gipa(vk->instance, "vkGetPhysicalDeviceSurfaceSupportKHR");
  get_caps = (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)gipa(vk->instance, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
  get_formats = (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)gipa(vk->instance, "vkGetPhysicalDeviceSurfaceFormatsKHR");
  get_modes = (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)gipa(vk->instance, "vkGetPhysicalDeviceSurfacePresentModesKHR");
  create_swapchain = (PFN_vkCreateSwapchainKHR)gipa(vk->instance, "vkCreateSwapchainKHR");

  if (!create_surface || !check_support || !get_caps || !get_formats || !get_modes || !create_swapchain)
    return 0;

  VkWin32SurfaceCreateInfoKHR surface_info = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR };
  surface_info.hwnd = hwnd;

  if (create_surface((VkInstance)vk->instance, &surface_info, NULL, &vk_surface) != VK_SUCCESS)
    return 0;

  VkBool32 presents = VK_FALSE;
  check_support((VkPhysicalDevice)vk->physical, vk->queue_family, vk_surface, &presents);
  if (!presents)
    return 0;

  VkSurfaceCapabilitiesKHR caps;
  get_caps((VkPhysicalDevice)vk->physical, vk_surface, &caps);

  VkExtent2D extent = caps.currentExtent;
  if (extent.width == 0xFFFFFFFFu)
  {
    RECT rect;
    GetClientRect(hwnd, &rect);
    extent.width = (uint32_t)(rect.right - rect.left);
    extent.height = (uint32_t)(rect.bottom - rect.top);
  }

  uint32_t format_count = 0;
  get_formats((VkPhysicalDevice)vk->physical, vk_surface, &format_count, NULL);
  VkFormat chosen_format = VK_FORMAT_B8G8R8A8_UNORM;
  if (format_count > 0)
  {
    VkSurfaceFormatKHR formats[16];
    if (format_count > 16) format_count = 16;
    get_formats((VkPhysicalDevice)vk->physical, vk_surface, &format_count, formats);
    for (uint32_t i = 0; i < format_count; i++)
    {
      if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM)
      {
        chosen_format = formats[i].format;
        break;
      }
    }
  }

  uint32_t mode_count = 0;
  get_modes((VkPhysicalDevice)vk->physical, vk_surface, &mode_count, NULL);
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  if (mode_count > 0)
  {
    VkPresentModeKHR modes[16];
    if (mode_count > 16) mode_count = 16;
    get_modes((VkPhysicalDevice)vk->physical, vk_surface, &mode_count, modes);
    for (uint32_t i = 0; i < mode_count; i++)
    {
      if (modes[i] == VK_PRESENT_MODE_FIFO_KHR)
      {
        mode = modes[i];
        break;
      }
    }
  }

  uint32_t image_count = caps.minImageCount + 1;
  if (caps.maxImageCount > 0 && image_count > caps.maxImageCount)
    image_count = caps.maxImageCount;

  VkSwapchainCreateInfoKHR swapchain_info = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
  swapchain_info.surface = vk_surface;
  swapchain_info.minImageCount = image_count;
  swapchain_info.imageFormat = chosen_format;
  swapchain_info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
  swapchain_info.imageExtent = extent;
  swapchain_info.imageArrayLayers = 1;
  swapchain_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  swapchain_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  swapchain_info.preTransform = caps.currentTransform;
  swapchain_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  swapchain_info.presentMode = mode;
  swapchain_info.clipped = VK_TRUE;

  PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(vk->instance, "vkGetDeviceProcAddr");
  create_swapchain = (PFN_vkCreateSwapchainKHR)gdpa((VkDevice)vk->device, "vkCreateSwapchainKHR");

  if (!create_swapchain || create_swapchain((VkDevice)vk->device, &swapchain_info, NULL, &vk_swapchain) != VK_SUCCESS)
    return 0;

  vkrender_log("vkwin: Vulkan swapchain initialized on HWND %p", hwnd);
  return 1;
}

// Acquires and presents a Vulkan image so the game sees a presented frame.
void vkwin_seam_present(void)
{
  // IW4x-32: acquire and present a Vulkan image, so the game sees a presented frame
  struct vkrender_vk* vk = vkrender_vk();
  if (!vk->ok || vk_swapchain == VK_NULL_HANDLE)
    return;

  PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)vkrender_proc(vk->instance, "vkGetInstanceProcAddr");
  if (!gipa)
    return;

  PFN_vkGetDeviceProcAddr gdpa = (PFN_vkGetDeviceProcAddr)gipa(vk->instance, "vkGetDeviceProcAddr");
  PFN_vkAcquireNextImageKHR acquire = (PFN_vkAcquireNextImageKHR)gdpa((VkDevice)vk->device, "vkAcquireNextImageKHR");
  PFN_vkQueuePresentKHR present = (PFN_vkQueuePresentKHR)gdpa((VkDevice)vk->device, "vkQueuePresentKHR");

  if (acquire && present)
  {
    static VkSemaphore semaphore = VK_NULL_HANDLE;
    if (semaphore == VK_NULL_HANDLE)
    {
      VkSemaphoreCreateInfo sem_info = { VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
      PFN_vkCreateSemaphore create_sem = (PFN_vkCreateSemaphore)gdpa((VkDevice)vk->device, "vkCreateSemaphore");
      if (create_sem)
        create_sem((VkDevice)vk->device, &sem_info, NULL, &semaphore);
    }

    uint32_t image_index = 0;
    if (acquire((VkDevice)vk->device, vk_swapchain, UINT64_MAX, semaphore, VK_NULL_HANDLE, &image_index) == VK_SUCCESS)
    {
      VkPresentInfoKHR present_info = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
      present_info.waitSemaphoreCount = 1;
      present_info.pWaitSemaphores = &semaphore;
      present_info.swapchainCount = 1;
      present_info.pSwapchains = &vk_swapchain;
      present_info.pImageIndices = &image_index;
      present((VkQueue)vk->queue, &present_info);
    }
  }
}
