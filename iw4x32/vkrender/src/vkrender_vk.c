/* IW4x-32: vkrender_vk.c - our own Vulkan device, inside the x64 DLL.
 *
 * The entry points come from vulkan-1.dll through the system loader at run time, so the DLL links no
 * Vulkan library and, with VK_NO_PROTOTYPES, never asks the linker for one. Under Proton that loader
 * is winevulkan, which hands the calls to the native driver; on Windows it is the installed ICD.
 * Nothing here knows about d3d9, DXVK or wined3d - the point of the renderer is that there is no
 * D3D9 implementation underneath it.
 *
 * Step 1 opens the device and reads what it is. No swap chain, no command buffer, no image: that is
 * step 2, on top of a live menu frame.
 */
#include "vkrender.h"

/* IW4x-32: the ray-tracing module's door at device creation - the caps probe, the feature chain,
 * the one console line (vk_rt_vk.c). It knows nothing else of this file and nothing here knows
 * the RT maths. */
#include "vk_rt_vk.h"

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the instance extensions a renderer of this shape eventually wants; only the ones the loader really
 * offers are enabled, so a machine without them still gets to a device */
static const char* const vkrender_want_extensions[] = {
    "VK_KHR_surface",
    "VK_KHR_win32_surface",
};

/* the entry points step 1 uses; step 2 adds its own here, and every one is fetched by name so a
 * missing symbol is a named failure rather than a link error */
struct vkrender_vk_api
{
  PFN_vkGetInstanceProcAddr GetInstanceProcAddr;
  PFN_vkCreateInstance CreateInstance;
  PFN_vkDestroyInstance DestroyInstance;
  PFN_vkEnumeratePhysicalDevices EnumeratePhysicalDevices;
  PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties;
  PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties;
  PFN_vkEnumerateInstanceExtensionProperties EnumerateInstanceExtensionProperties;
  PFN_vkCreateDevice CreateDevice;
  PFN_vkDestroyDevice DestroyDevice;
  PFN_vkGetDeviceQueue GetDeviceQueue;
  PFN_vkDeviceWaitIdle DeviceWaitIdle;
};

/* The entry points under their own names, off the one table: reading vk_CreateDevice(...) as the
 * loader's vkCreateDevice is what a line of this file should say, and the table is why the DLL needs
 * no import library. */
#define vk_GetInstanceProcAddr vkrender_api.GetInstanceProcAddr
#define vk_CreateInstance vkrender_api.CreateInstance
#define vk_DestroyInstance vkrender_api.DestroyInstance
#define vk_EnumeratePhysicalDevices vkrender_api.EnumeratePhysicalDevices
#define vk_GetPhysicalDeviceProperties vkrender_api.GetPhysicalDeviceProperties
#define vk_GetPhysicalDeviceQueueFamilyProperties vkrender_api.GetPhysicalDeviceQueueFamilyProperties
#define vk_EnumerateInstanceExtensionProperties vkrender_api.EnumerateInstanceExtensionProperties
#define vk_CreateDevice vkrender_api.CreateDevice
#define vk_DestroyDevice vkrender_api.DestroyDevice
#define vk_GetDeviceQueue vkrender_api.GetDeviceQueue
#define vk_DeviceWaitIdle vkrender_api.DeviceWaitIdle

static struct vkrender_vk vkrender_vk_state;
static struct vkrender_vk_api vkrender_api;
static vkrender_log_fn vkrender_logger;

// Sets the global logger function used by the rendering module.
void vkrender_set_logger(vkrender_log_fn logger)
{
  vkrender_logger = logger;
}

// Logs a string to a configured logger or to the debug output if no logger is set.
void vkrender_log_line(const char* line)
{
  if (!line)
  {
    return;
  }
  if (vkrender_logger)
  {
    vkrender_logger(line);
    return;
  }
  OutputDebugStringA(line);
}

// Writes a given string to the standard error stream, using platform-specific logic to ensure logging occurs.
void vkrender_log_now(const char* line)
{
  char text[520];
  size_t len;

  if (!line)
  {
    return;
  }
  len = strlen(line);
  if (len >= sizeof(text) - 2u)
  {
    len = sizeof(text) - 2u;
  }
  memcpy(text, line, len);
  text[len++] = '\n';
  text[len] = 0;

#ifdef _WIN32
  {
    /* IW4x-32 (2026-12-13, run t1797114174): the error handle is NULL for this GUI process when the
     * test's Wine desktop starts it through explorer - measured, not guessed: a full PASSing run
     * printed EVERY console line (the -stdout mirror writes to the output handle, which is a real
     * file there) and not one line of this channel. A witness that cannot write is worse than no
     * witness: it reads "nothing happened". So: the error handle when it exists, else the output
     * handle the game's own -stdout already proves is captured, else the file the game's x64
     * component mirrors the console into (IW4x32X64.cpp: "client.log" in the game's folder, the
     * copy the test reads) - else nothing. */
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);

    if (!h || h == INVALID_HANDLE_VALUE)
    {
      h = GetStdHandle(STD_OUTPUT_HANDLE);
    }
    if (!h || h == INVALID_HANDLE_VALUE)
    {
      /* IW4x-32 (2026-12-13, the gated runs): with that launch form BOTH std handles can be NULL,
       * and every line of this channel - the beat, the refusal, the surface-create witness - went
       * nowhere. Open the mirror file once, raw and shared exactly like IW4x32X64.cpp opens it. */
      static HANDLE mirror;
      static volatile long mirrorTried;

      if (InterlockedExchange(&mirrorTried, 1) == 0)
      {
        HANDLE f = CreateFileA("client.log", FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        mirror = (f == INVALID_HANDLE_VALUE) ? NULL : f;
      }
      h = mirror;
    }
    if (h && h != INVALID_HANDLE_VALUE)
    {
      DWORD written = 0;

      WriteFile(h, text, (DWORD)len, &written, NULL);
    }
  }
#else
  fputs(text, stderr);
  fflush(stderr);
#endif
}

// Formats a variable argument list into a string and passes it to another logging function.
void vkrender_log(const char* format, ...)
{
  char line[512];
  va_list args;

  va_start(args, format);
  vsnprintf(line, sizeof(line), format, args);
  va_end(args);

  vkrender_log_line(line);
}

/* the procedure the instance exports (or the loader itself, with a null instance); a name nobody
 * exports answers NULL and every caller of this names it in the failure line */
/* IW4x-32: not static - vkwin_seam.c asks it for vkGetInstanceProcAddr too */
PFN_vkVoidFunction vkrender_proc(VkInstance instance, const char* name)
{
  PFN_vkVoidFunction fn = NULL;

  if (vk_GetInstanceProcAddr)
  {
    fn = vk_GetInstanceProcAddr(instance, name);
    if (!fn)
    {
      fn = vk_GetInstanceProcAddr(VK_NULL_HANDLE, name);
    }
  }
  return fn;
}

/* Resolve one entry point or stop the step with its name in the reason. */
#define VKRENDER_LOAD(proc, instance)                                                            \
  do                                                                                            \
  {                                                                                             \
    /* the name the loader knows is "vkCreateInstance" and the type is PFN_vkCreateInstance,     \
     * while the member of our table is vk_CreateInstance - so the macro spells the same name     \
     * three ways: pasted, stringified, and through the table's own define above */              \
    vk_##proc = (PFN_vk##proc)vkrender_proc((instance), "vk" #proc);                            \
    if (!vk_##proc)                                                                             \
    {                                                                                           \
      vkrender_vk_state.why = "vulkan-1.dll exports no vk" #proc;                               \
      return 0;                                                                                 \
    }                                                                                           \
  } while (0)

/* the wanted extensions the loader really offers, as names it will accept in the create info */
static int vkrender_enabled_extensions(const char** out, int max)
{
  uint32_t count = 0;
  VkExtensionProperties* props;
  int taken = 0;

  if (vk_EnumerateInstanceExtensionProperties(NULL, &count, NULL) != VK_SUCCESS || count == 0)
  {
    return 0;
  }
  props = (VkExtensionProperties*)calloc(count, sizeof(*props));
  if (!props)
  {
    return 0;
  }
  if (vk_EnumerateInstanceExtensionProperties(NULL, &count, props) == VK_SUCCESS)
  {
    for (uint32_t i = 0; i < count && taken < max; i++)
    {
      for (size_t w = 0; w < sizeof(vkrender_want_extensions) / sizeof(*vkrender_want_extensions); w++)
      {
        if (strcmp(props[i].extensionName, vkrender_want_extensions[w]) == 0)
        {
          out[taken++] = vkrender_want_extensions[w];
          break;
        }
      }
    }
  }
  free(props);
  return taken;
}

// Creates a Vulkan instance using specified application and extension information.
static int vkrender_open_instance(void)
{
  const char* enabled[4];
  VkApplicationInfo app;
  VkInstanceCreateInfo info;
  int count;

  memset(&app, 0, sizeof(app));
  app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app.pApplicationName = "IW4x-32";
  app.applicationVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
  app.pEngineName = "IW4x-32 Vulkan renderer";
  app.engineVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
  app.apiVersion = VK_API_VERSION_1_0;

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  info.pApplicationInfo = &app;

  count = vkrender_enabled_extensions(enabled, (int)(sizeof(enabled) / sizeof(*enabled)));
  info.enabledExtensionCount = (uint32_t)count;
  info.ppEnabledExtensionNames = count ? enabled : NULL;

  if (vk_CreateInstance(&info, NULL, (VkInstance*)&vkrender_vk_state.instance) != VK_SUCCESS)
  {
    vkrender_vk_state.why = "vkCreateInstance failed";
    return 0;
  }
  return 1;
}

// Enumerates and selects a physical Vulkan device, falling back to the first device if an environment variable
// specifies a name.
static int vkrender_pick_physical(void)
{
  VkPhysicalDevice list[8];
  VkPhysicalDeviceProperties props;
  uint32_t count = 0;

  if (vk_EnumeratePhysicalDevices((VkInstance)vkrender_vk_state.instance, &count, NULL) != VK_SUCCESS ||
      count == 0)
  {
    vkrender_vk_state.why = "Vulkan reports no physical device";
    return 0;
  }
  vkrender_vk_state.physical_count = count;
  if (count > (uint32_t)(sizeof(list) / sizeof(*list)))
  {
    count = (uint32_t)(sizeof(list) / sizeof(*list));
  }
  if (vk_EnumeratePhysicalDevices((VkInstance)vkrender_vk_state.instance, &count, list) != VK_SUCCESS)
  {
    vkrender_vk_state.why = "vkEnumeratePhysicalDevices failed";
    return 0;
  }

  /* IW4x-32 (2026-12-13, task 1088): the same IW4X32_VK_DEVICE lever src/backend/vk_res.c honours,
   * so the census/adapter half of the renderer names the device the frames will really draw on
   * (it is the object the game's D3D9 adapter lines describe - the two must not disagree). */
  {
    const char* want = getenv("IW4X32_VK_DEVICE");

    if (want && *want)
    {
      for (uint32_t i = 0; i < count; i++)
      {
        VkPhysicalDeviceProperties p;

        vk_GetPhysicalDeviceProperties(list[i], &p);
        if (strstr(p.deviceName, want))
        {
          vkrender_vk_state.physical = (void*)list[i];
          vkrender_log("IW4X32_VK_DEVICE \"%s\": %s", want, p.deviceName);
          goto picked;
        }
      }
      vkrender_log("IW4X32_VK_DEVICE \"%s\": no device matched, kept the first", want);
    }
  }

  /* the first adapter, which is what the 32-bit loader drew on as well; choosing between a discrete
   * and an integrated card is a step-2 question (the game asks for r_adapter) and the value the D3D9
   * half reports for GetAdapterCount is the honest one either way */
  vkrender_vk_state.physical = (void*)list[0];
picked:
  vk_GetPhysicalDeviceProperties((VkPhysicalDevice)vkrender_vk_state.physical, &props);
  strncpy(vkrender_vk_state.name, props.deviceName, sizeof(vkrender_vk_state.name) - 1);
  vkrender_vk_state.name[sizeof(vkrender_vk_state.name) - 1] = '\0';
  vkrender_vk_state.vendor_id = props.vendorID;
  vkrender_vk_state.device_id = props.deviceID;
  vkrender_vk_state.api_version = props.apiVersion;
  vkrender_vk_state.driver_version = props.driverVersion;
  vkrender_vk_state.max_dim_2d = props.limits.maxImageDimension2D;
  vkrender_vk_state.max_dim_3d = props.limits.maxImageDimension3D;
  vkrender_vk_state.max_aniso = (u32)props.limits.maxSamplerAnisotropy;
  vkrender_vk_state.max_color_targets = props.limits.maxColorAttachments;
  return 1;
}

// Attempts to open a Vulkan device, retrying creation if the initial attempt fails due to a ray-query chain.
static int vkrender_open_device(void)
{
  VkQueueFamilyProperties families[16];
  VkDeviceQueueCreateInfo queue;
  VkDeviceCreateInfo info;
  static const float priority[1] = {1.0f};
  uint32_t count = 0;
  uint32_t found = 0xFFFFFFFFu;

  vk_GetPhysicalDeviceQueueFamilyProperties((VkPhysicalDevice)vkrender_vk_state.physical, &count, NULL);
  if (count > (uint32_t)(sizeof(families) / sizeof(*families)))
  {
    count = (uint32_t)(sizeof(families) / sizeof(*families));
  }
  if (count == 0)
  {
    vkrender_vk_state.why = "the Vulkan device offers no queue family";
    return 0;
  }
  vk_GetPhysicalDeviceQueueFamilyProperties((VkPhysicalDevice)vkrender_vk_state.physical, &count, families);
  for (uint32_t i = 0; i < count; i++)
  {
    if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
    {
      found = i;
      break;
    }
  }
  if (found == 0xFFFFFFFFu)
  {
    vkrender_vk_state.why = "the Vulkan device has no graphics queue";
    return 0;
  }
  vkrender_vk_state.queue_family = found;
  vkrender_vk_state.queue_index = 0;

  memset(&queue, 0, sizeof(queue));
  queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  queue.queueFamilyIndex = found;
  queue.queueCount = 1;
  queue.pQueuePriorities = priority;

  memset(&info, 0, sizeof(info));
  info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  info.queueCreateInfoCount = 1;
  info.pQueueCreateInfos = &queue;

  /* IW4x-32: before vkCreateDevice, the RT module may chain the ray-query features and the three
   * extensions onto OUR create info (it reads the physical device's list first); after a device
   * we own, the answer gets its one console line - on the test host's RX 570 that line is the
   * fallback, and it is the line the live CHECK reads. chained 0 leaves info untouched. */
  {
    const char* rt_why = NULL;
    int rt_chained = IW4X32VkRtDeviceHook((void*)(VkInstance)vkrender_vk_state.instance,
                                          (void*)vk_GetInstanceProcAddr,
                                          vkrender_vk_state.physical, &info, &rt_why);
    VkResult res = vk_CreateDevice((VkPhysicalDevice)vkrender_vk_state.physical, &info, NULL,
                                   (VkDevice*)&vkrender_vk_state.device);

    if (res != VK_SUCCESS && rt_chained)
    {
      /* IW4x-32 (the RT chain): a create refused with our chain on it used to say "vkCreateDevice
       * failed" and stop the renderer - the driver's complaint belongs in that line, and an RT-less
       * device is still a Vulkan device the lighting path draws with. Retry with a plain info; the
       * RT answer is 0 either way, so the caps line says so before anything else asks. */
      vkrender_log("vkrender: vkCreateDevice refused the ray-query chain (VkResult %d) - retrying without it",
                   (int)res);
      IW4X32VkRtDeviceOpened(0);
      memset(&info, 0, sizeof(info));
      info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
      info.queueCreateInfoCount = 1;
      info.pQueueCreateInfos = &queue;
      res = vk_CreateDevice((VkPhysicalDevice)vkrender_vk_state.physical, &info, NULL,
                            (VkDevice*)&vkrender_vk_state.device);
      if (res != VK_SUCCESS)
      {
        vkrender_vk_state.why = "vkCreateDevice failed (with and without the ray-query chain)";
        return 0;
      }
    }
    else if (res != VK_SUCCESS)
    {
      /* the info carried no chain: whatever rt_why says about ray queries, it is not why this
       * create failed - the line stays the plain one, with the RT reason logged beside it */
      if (rt_why && *rt_why)
      {
        vkrender_log("vkrender: %s (the create was not chained for it)", rt_why);
      }
      vkrender_vk_state.why = "vkCreateDevice failed";
      return 0;
    }
    else
    {
      IW4X32VkRtDeviceOpened(rt_chained);
    }
  }
  vk_GetDeviceQueue((VkDevice)vkrender_vk_state.device, found, 0, (VkQueue*)&vkrender_vk_state.queue);
  return 1;
}

// Initializes Vulkan by loading the library, checking for required functions, and loading device-specific
// functions.
static int vkrender_vk_open(void)
{
  HMODULE loader = LoadLibraryA("vulkan-1.dll");

  vkrender_vk_state.why = "no vulkan-1.dll: this machine has no Vulkan loader";
  if (!loader)
  {
    return 0;
  }

  vk_GetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(loader, "vkGetInstanceProcAddr");
  if (!vk_GetInstanceProcAddr)
  {
    vkrender_vk_state.why = "vulkan-1.dll exports no vkGetInstanceProcAddr";
    return 0;
  }

  /* IW4x-32: only the global commands may be asked for with a null instance (Vulkan spec,
   * vkGetInstanceProcAddr). Wine's winevulkan answers NULL for vkDestroyInstance and the other
   * instance-level ones asked that way, so the x64 client under Wine refused Direct3DCreate9 with
   * "vulkan-1.dll exports no vkDestroyInstance" (RX 9070 run, 2026-12-10). They are loaded from
   * the instance just below, once it exists. */
  VKRENDER_LOAD(CreateInstance, VK_NULL_HANDLE);
  VKRENDER_LOAD(EnumerateInstanceExtensionProperties, VK_NULL_HANDLE);

  if (!vkrender_open_instance())
  {
    return 0;
  }

  VKRENDER_LOAD(DestroyInstance, (VkInstance)vkrender_vk_state.instance);
  VKRENDER_LOAD(EnumeratePhysicalDevices, (VkInstance)vkrender_vk_state.instance);
  VKRENDER_LOAD(GetPhysicalDeviceProperties, (VkInstance)vkrender_vk_state.instance);
  VKRENDER_LOAD(GetPhysicalDeviceQueueFamilyProperties, (VkInstance)vkrender_vk_state.instance);

  /* the device-level ones from the instance, which is where a 1.0 loader may hand them and where
   * every loader does */
  VKRENDER_LOAD(CreateDevice, (VkInstance)vkrender_vk_state.instance);
  VKRENDER_LOAD(DestroyDevice, (VkInstance)vkrender_vk_state.instance);
  VKRENDER_LOAD(GetDeviceQueue, (VkInstance)vkrender_vk_state.instance);
  VKRENDER_LOAD(DeviceWaitIdle, (VkInstance)vkrender_vk_state.instance);

  if (!vkrender_pick_physical() || !vkrender_open_device())
  {
    vk_DestroyInstance((VkInstance)vkrender_vk_state.instance, NULL);
    vkrender_vk_state.instance = NULL;
    vkrender_vk_state.physical = NULL;
    vkrender_vk_state.device = NULL;
    return 0;
  }

  vkrender_vk_state.ok = 1;
  vkrender_log("vkrender: Vulkan %u.%u on %s (vendor 0x%04x device 0x%04x, %u adapter(s), driver %u)",
               VK_API_VERSION_MAJOR(vkrender_vk_state.api_version),
               VK_API_VERSION_MINOR(vkrender_vk_state.api_version), vkrender_vk_state.name,
               vkrender_vk_state.vendor_id, vkrender_vk_state.device_id,
               vkrender_vk_state.physical_count, vkrender_vk_state.driver_version);
  return 1;
}

// Returns a pointer to the vkrender_vk_state structure, opening it if it hasn't been opened already.
struct vkrender_vk* vkrender_vk(void)
{
  if (!vkrender_vk_state.ok && !vkrender_vk_state.why)
  {
    vkrender_vk_open();
  }
  return &vkrender_vk_state;
}

// Returns the status of the vkrender implementation to check for availability.
int vkrender_available(void)
{
  return vkrender_vk()->ok;
}

/* IW4x-32: the same question without opening anything - for callers that may be asked on a d3d9
 * start (the RT policy's device fact) and must not answer it by loading vulkan-1.dll. */
int vkrender_device_opened(void)
{
  return vkrender_vk_state.ok;
}

// Returns the recorded reason string from the structure if it exists, otherwise it returns a default message.
const char* vkrender_reason(void)
{
  const struct vkrender_vk* vk = vkrender_vk();

  return vk->why ? vk->why : "no reason recorded";
}

// Returns the name of the vkrender module.
const char* vkrender_name(void)
{
  return vkrender_vk_state.name;
}

/* the Vulkan version split the way D3D9 spells a driver version. The bit layout of VkApiVersion
 * lives here, with the header that defines it: the D3D9 half asks for a major and a minor and has no
 * business knowing how Vulkan packs them. */
u32 vkrender_driver_major(void)
{
  return VK_API_VERSION_MAJOR(vkrender_vk_state.api_version);
}

// Returns the minor version number from the stored API version.
u32 vkrender_driver_minor(void)
{
  return VK_API_VERSION_MINOR(vkrender_vk_state.api_version);
}

// Cleans up Vulkan resources by waiting for device idle and destroying the device and instance.
void vkrender_vk_close(void)
{
  if (!vkrender_vk_state.ok)
  {
    return;
  }
  if (vk_DeviceWaitIdle)
  {
    vk_DeviceWaitIdle((VkDevice)vkrender_vk_state.device);
  }
  if (vk_DestroyDevice)
  {
    vk_DestroyDevice((VkDevice)vkrender_vk_state.device, NULL);
  }
  if (vk_DestroyInstance)
  {
    vk_DestroyInstance((VkInstance)vkrender_vk_state.instance, NULL);
  }
  memset(&vkrender_vk_state, 0, sizeof(vkrender_vk_state));
}
