/* IW4x-32: vk_rt_vk.h - the device-creation door of the ray-tracing module.

   vkrender_vk.c opens the Vulkan device once and owns no knowledge of ray tracing. These two
   calls are the whole handshake: before vkCreateDevice the hook may add the RT feature chain and
   extensions to the create info (and says whether it did), and after a successful open the device
   answer is recorded so the caps question has an answer with a reason. Everything else the RT
   module does, it does with the loader's own vkGetInstanceProcAddr.

   */
#ifndef IW4X32_VK_RT_VK_H
#define IW4X32_VK_RT_VK_H

/* Before vkCreateDevice: may chain feature structs and extensions onto info (VkDeviceCreateInfo*)
 * for the physical device named, using get_proc (PFN_vkGetInstanceProcAddr) and instance. Returns
 * 1 when the chain went in - the device will be created WITH ray queries enabled - and 0 when it
 * did not (why then names what the driver lacks; info is untouched in that case). */
int IW4X32VkRtDeviceHook(void* instance, void* get_proc, void* physical, void* info,
                         const char** why);

/* After vkCreateDevice, either way: records the caps answer, says the one console line (the
 * marker plus on-or-fallback), and returns the same flag the hook returned. chained 0 with the
 * device itself failing never reaches here - vkrender_vk.c only calls on the success path. */
int IW4X32VkRtDeviceOpened(int chained);

/* What the opened device answered: 1 only when it was created with the RT chain. Before any
 * device (a d3d9 start) this is 0, and why says "no Vulkan device". */
int IW4X32VkRtCapable(void);
const char* IW4X32VkRtCapableWhy(void);

#endif /* IW4X32_VK_RT_VK_H */
