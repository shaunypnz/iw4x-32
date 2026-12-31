/* IW4x-32: vk_rt_vk.c - the ray-tracing module's Vulkan half: the caps probe and the line it says.
 *
 * What "the GPU supports ray queries" means here is spelled out, because the fallback is the
 * answer that runs on the test host (the RX 570 has none) and a sloppy probe is how a feature
 * ships that lights up nothing:
 *
 *   the three extensions are offered - VK_KHR_ray_query (the query itself),
 *   VK_KHR_acceleration_structure (the structures the queries trace), and
 *   VK_KHR_deferred_host_operations (host-side builds: geometry arrives from the engine's
 *   upload path in pieces, and a build that must run entirely on the GPU serialises the map
 *   load behind itself). A probe that checked only the query would pass on a driver offering
 *   the query without the structures behind it.
 *
 *   the device is then CREATED with them, feature structs chained: a device built without the
 *   chain cannot use the entry points later, however capable its driver is. So the answer this
 *   file gives is not "the card can" but "our device runs it", and that answer is decided once,
 *   at vkCreateDevice, inside IW4X32VkRtDeviceHook.
 *
 * Nothing else about ray tracing exists in the DLL until a frame asks for it: vk_rt.c carries
 * the geometry mirror (and the checker, check_rt.py, proves what it answers), the dvar
 * r_rtEffects defaults to 0 - the stock look - and the lighting path of feat/x64-modern-lighting
 * stays what every start runs until the passes are wired. This file says, in one console line,
 * which world this start lives in:
 *
 *   IW4x32-vkrt-x64: ray queries ENABLED ... - a capable card, r_rtEffects has work to do
 *   IW4x32-vkrt-x64: no ray queries (<why>) - falling back to the modern lighting path
 *
 * The marker string is spelled HERE and nowhere else in the tree: check_rt.py's dll gate looks
 * for it in the built DLL (so "the DLL built" cannot quietly mean "the RT module was left out"),
 * and its sources gate refuses a second spelling.
 *
 */
#include "vk_rt_vk.h"

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <string.h>

#include "vkrender.h"

#include "vk_rt.h"

/* the marker: one spelling in the tree, referenced by the line below (a static const nobody
 * names is what the optimiser eats) */
static const char iw4x32_rt_marker[] = "IW4x32-vkrt-x64";

static const char* const iw4x32_rt_exts[3] = {
    "VK_KHR_acceleration_structure",
    "VK_KHR_ray_query",
    "VK_KHR_deferred_host_operations",
};

static PFN_vkGetInstanceProcAddr rt_gpa;
static int rt_hook_chained;
static const char* rt_hook_why;
static int rt_capable;
static const char* rt_capable_why = "no Vulkan device - r_rtEffects answers the lighting path";

// Checks for required Vulkan ray tracing extensions and modifies device creation info if they are missing.
int IW4X32VkRtDeviceHook(void* instance, void* get_proc, void* physical, void* info_void,
                         const char** why)
{
  PFN_vkEnumerateDeviceExtensionProperties enum_dev;
  VkDeviceCreateInfo* info = (VkDeviceCreateInfo*)info_void;
  static VkExtensionProperties props[128];
  VkResult res;
  uint32_t total, count = 0, i, found = 0;
  static VkPhysicalDeviceAccelerationStructureFeaturesKHR as_feats;
  static VkPhysicalDeviceRayQueryFeaturesKHR rq_feats;

  *why = NULL;
  rt_gpa = (PFN_vkGetInstanceProcAddr)get_proc;
  rt_hook_chained = 0;
  rt_hook_why = NULL;
  (void)instance;   /* IW4x-32: unused for now; C4100 is an error under /WX and broke every trunk build */

  if (!rt_gpa || !info)
  {
    rt_hook_why = "no loader entry point to ask";
    *why = rt_hook_why;
    return 0;
  }

  enum_dev = (PFN_vkEnumerateDeviceExtensionProperties)(void*)
      rt_gpa(VK_NULL_HANDLE, "vkEnumerateDeviceExtensionProperties");
  if (!enum_dev)
  {
    rt_hook_why = "the loader has no vkEnumerateDeviceExtensionProperties";
    *why = rt_hook_why;
    return 0;
  }

  total = 0;
  if (enum_dev((VkPhysicalDevice)physical, NULL, &total, NULL) != VK_SUCCESS || total == 0)
  {
    rt_hook_why = "the device offers no extensions";
    *why = rt_hook_why;
    return 0;
  }
  memset(props, 0, sizeof(props));
  /* spec-conformant partial fetch: hand over the array and at most its size, keep what came. A
   * driver with more than 128 extensions is not this machine, and the probe is a find, not a
   * full census. */
  count = total < 128u ? total : 128u;
  res = enum_dev((VkPhysicalDevice)physical, NULL, &count, props);
  if (res != VK_SUCCESS && res != VK_INCOMPLETE)
  {
    rt_hook_why = "reading the extension list failed";
    *why = rt_hook_why;
    return 0;
  }

  for (i = 0; i < count; i++)
  {
    uint32_t e;

    for (e = 0; e < 3u; e++)
    {
      if (strcmp(props[i].extensionName, iw4x32_rt_exts[e]) == 0)
      {
        found |= 1u << e;
      }
    }
  }

  if (found != 7u)
  {
    /* name the missing one: "no ray queries" on a card that has the query but not the structures
     * is a lie the log must not tell */
    if ((found & 1u) == 0)
    {
      rt_hook_why = "VK_KHR_acceleration_structure is not offered";
    }
    else if ((found & 2u) == 0)
    {
      rt_hook_why = "VK_KHR_ray_query is not offered";
    }
    else
    {
      rt_hook_why = "VK_KHR_deferred_host_operations is not offered";
    }
    *why = rt_hook_why;
    return 0;
  }

  /* the chain: acceleration-structure features, ray query features on top of it. Both structs
   * exist because the headers were vendored; enabling them at create is what makes the entry
   * points usable on the device we are about to own. "deferredHost" is the promoted-era spelling;
   * the KHR struct in the vendored header carries accelerationStructureHostCommands, which is
   * the host-side build the deferred-host_operations extension above is there for. */
  memset(&as_feats, 0, sizeof(as_feats));
  as_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
  as_feats.accelerationStructure = VK_TRUE;
  as_feats.accelerationStructureHostCommands = VK_TRUE;
  memset(&rq_feats, 0, sizeof(rq_feats));
  rq_feats.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
  rq_feats.rayQuery = VK_TRUE;
  as_feats.pNext = &rq_feats;

  /* append, do not replace: the create info is the device's own and a renderer that enables its
   * extensions here later must not lose them (nor we the ones already listed - a repeated name
   * would fail vkCreateDevice outright). */
  {
    static const char* names[8];
    uint32_t taken = info->enabledExtensionCount, k, e, dup;

    if (taken > 4u)
    {
      rt_hook_why = "the create info already carries too many extensions for the RT three";
      *why = rt_hook_why;
      return 0;
    }
    for (k = 0; k < taken; k++)
    {
      names[k] = info->ppEnabledExtensionNames[k];
    }
    for (e = 0; e < 3u; e++)
    {
      dup = 0;
      for (k = 0; k < taken; k++)
      {
        if (strcmp(names[k], iw4x32_rt_exts[e]) == 0)
        {
          dup = 1;
          break;
        }
      }
      if (!dup)
      {
        names[taken++] = iw4x32_rt_exts[e];
      }
    }
    info->pNext = &as_feats;
    info->enabledExtensionCount = taken;
    info->ppEnabledExtensionNames = names;
  }

  rt_hook_chained = 1;
  return 1;
}

// Sets the ray tracing capability flag and logs whether ray queries are enabled or if a fallback path is used.
int IW4X32VkRtDeviceOpened(int chained)
{
  rt_capable = chained ? 1 : 0;
  rt_capable_why = chained ? NULL : (rt_hook_why ? rt_hook_why : "the create chain did not go in");

  /* the policy module keeps its own answer, and nobody may push it later with the device answer
   * stale - so the moment the device answer changes, the module gets it (the dvar it reads is
   * IW4x32Vk.cpp's business; the caps and device facts are ours). */
  vk_rt_set_policy(vk_rt_policy_asked(), rt_capable, rt_capable);

  if (chained)
  {
    vkrender_log("%s: ray queries ENABLED - r_rtEffects (default 0, stock look) can ask for "
                 "ray-traced shadows, AO and reflections", iw4x32_rt_marker);
  }
  else
  {
    vkrender_log("%s: no ray queries (%s) - falling back to the modern lighting path for "
                 "shadows, AO and reflections", iw4x32_rt_marker, rt_capable_why);
  }
  return rt_capable;
}

// Returns the boolean value indicating if ray tracing capabilities are available.
int IW4X32VkRtCapable(void)
{
  return rt_capable;
}

// Returns why ray tracing is or is not available.
const char* IW4X32VkRtCapableWhy(void)
{
  return rt_capable_why ? rt_capable_why : "ray queries enabled on the Vulkan device";
}
