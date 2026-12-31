// IW4x-32: vk_rtx - see vk_rtx.h.
#include "vk_rtx.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk_d3d9.h"
#include "vk_draw.h"
#include "vk_res.h"

#include "vk_sys.h"

#define RTX_RING 4u            // frames whose structures the GPU may still read, and the one recorded
// The vertex buffer the engine keeps the map's nearby models in, by its length: made once (0x140031072), and no
// other is as long: bodies are skinned into two of 0x480000. It is written whenever a model comes near, so that
// it was written says nothing about what stands in it.
#define RTX_MODEL_CACHE 0xC00000u
#define RTX_CASTERS 2048u      // draws of moving things in one frame
#define RTX_GROUPS 512u        // things that move as one
#define RTX_DYNAMIC_BYTES (32u * 1024u * 1024u)
#define RTX_SCRATCH_BYTES (64u * 1024u * 1024u)
#define RTX_CELLS 8192u        // a power of two

#define RTX_COMMANDS(V)                                                                                   \
  V(vkCreateBuffer) V(vkDestroyBuffer) V(vkGetBufferMemoryRequirements) V(vkAllocateMemory)               \
  V(vkFreeMemory) V(vkBindBufferMemory) V(vkMapMemory) V(vkGetBufferDeviceAddress) V(vkCmdCopyBuffer)     \
  V(vkCreateAccelerationStructureKHR) V(vkDestroyAccelerationStructureKHR)                                \
  V(vkGetAccelerationStructureBuildSizesKHR) V(vkGetAccelerationStructureDeviceAddressKHR)                \
  V(vkCmdBuildAccelerationStructuresKHR) V(vkCmdPipelineBarrier) V(vkCreateDescriptorSetLayout)           \
  V(vkCreateDescriptorPool) V(vkAllocateDescriptorSets) V(vkUpdateDescriptorSets) V(vkCreateImageView)    \
  V(vkDestroyImageView) V(vkCreateSampler) V(vkCreateImage) V(vkDestroyImage)                            \
  V(vkGetImageMemoryRequirements) V(vkBindImageMemory) V(vkCmdClearColorImage)
#define RTX_FIELD(V) PFN_##V V;

struct buf
{
  VkBuffer buffer;
  VkDeviceMemory memory;
  void* map;
  VkDeviceAddress at;
  VkDeviceSize bytes;
};

struct mesh
{
  u32 solidTris, cutTris, solidAt, cutAt; // triangles, and the first one in the buffers
  VkAccelerationStructureKHR as;
  VkDeviceAddress at;
};

struct cell // a static model's place, to know its draws when they come by
{
  float at[3];
  u32 next;
};

struct world
{
  char name[64];
  struct buf tris, cutStage, cut, store;
  struct mesh* mesh;
  VkAccelerationStructureInstanceKHR* inst;
  struct cell* cell;
  u32 cellHead[RTX_CELLS];
  const void* const** tex;
  VkImage* texImg;
  VkImageView* texView;
  struct old_view // of a texture the engine has replaced: frames on their way may still read it
  {
    VkImage img;
    VkImageView view;
  } * old;
  u32 oldCount, oldCap;
  struct vk_rtx_probe* probe;
  u32 meshCount, instCount, cellCount, texCount, probeCount, cutCount, triCount;
  const void* vertexBuffer;
  int built;
  u32 deadAt; // the frame after which nothing in flight names it
  struct world* next;
};

struct caster
{
  VkDeviceAddress verts, index;
  VkBuffer vb;
  u64 vat, iat;
  u32 stride, tris, wide, group;
};

struct waiting // a moving thing whose shadow map has not yet said where it looks from
{
  struct caster c;
  float m[12];
  int fresh;
};

struct ring
{
  struct buf blasStore, tlasStore, inst;
  VkAccelerationStructureKHR blas[RTX_GROUPS], tlas;
  VkDeviceSize tlasBytes;
  u32 blasCount, instRoom;
  VkDescriptorSet set;
};

struct history // what the light of the last frame settled on, and this one's
{
  VkImage image[2];
  VkDeviceMemory memory[2];
  VkImageView view[2];
  u32 w, h, deadAt;
};

struct view // the map as one frame saw it
{
  float clip[3][4]; // clip x, y, w from a place relative to the eye
  float eye[3];
  int seen;
};

static struct
{
  int asked, open; // the features went in; the entry points answered
  int refused;     // this map's scene did not fit: no rays until the next map
  int tried;
  u32 effects;
  struct vk_res* res;
  VkDevice dev;
  VkDescriptorSetLayout layout;
  VkDescriptorPool pool;
  VkSampler sampler;
  struct ring ring[RTX_RING];
  struct buf scratch;
  VkDeviceSize scratchAlign;
  struct world *world, *next, *dead;
  int nextSet; // `next` is the answer (it may be NULL: no map)
  u32 frame;   // presents
  int built;   // this frame's scene is recorded
  struct caster caster[RTX_CASTERS];
  float group[RTX_GROUPS][12];
  u32 casters, groups;
  struct waiting wait[RTX_CASTERS];
  u32 waits;
  u64 pass;                       // the shadow map being drawn
  float eye[3], passEye[3], sun[3];
  int eyeSeen, passEyeSeen;       // passEyeSeen: by the shadow map being drawn
  int shadowEyeSeen;              // passEye is this frame's
  int shadowEyeIsOurs;            // last frame's shadow maps looked from the eye itself
  int stores;                     // the device writes images from pixel shaders
  struct history hist, histDead[4];
  u32 histFrame;                  // the frame that wrote it last, + 1
  struct view now, before;
  u32 lateEye, heldDraws, dropped, oddCaster, saidFrame;
  u32 oddShape, still, saidOdd; // casters turned away: not a triangle list of plain positions; the map's own
  RTX_COMMANDS(RTX_FIELD)
} g;
static pthread_mutex_t g_mapLock = PTHREAD_MUTEX_INITIALIZER; // next, dead's hand-over, effects

static VkPhysicalDeviceVulkan12Features g_f12;
static VkPhysicalDeviceAccelerationStructureFeaturesKHR g_fAs;
static VkPhysicalDeviceRayQueryFeaturesKHR g_fRq;
static VkPhysicalDeviceFeatures2 g_f2;

// ---- the device ----
int vk_rtx_device_ask(PFN_vkGetInstanceProcAddr gipa, VkInstance instance, VkPhysicalDevice physical,
                      const VkPhysicalDeviceFeatures* features, VkDeviceCreateInfo* info, const char** ext,
                      u32* extCount)
{
  static const char* want[3] = { "VK_KHR_acceleration_structure", "VK_KHR_ray_query",
                                 "VK_KHR_deferred_host_operations" };
  PFN_vkEnumerateDeviceExtensionProperties list =
      (PFN_vkEnumerateDeviceExtensionProperties)gipa(instance, "vkEnumerateDeviceExtensionProperties");
  PFN_vkGetPhysicalDeviceProperties2 props2 =
      (PFN_vkGetPhysicalDeviceProperties2)gipa(instance, "vkGetPhysicalDeviceProperties2");
  PFN_vkGetPhysicalDeviceFeatures2 features2 =
      (PFN_vkGetPhysicalDeviceFeatures2)gipa(instance, "vkGetPhysicalDeviceFeatures2");
  VkPhysicalDeviceAccelerationStructurePropertiesKHR asProps;
  VkPhysicalDeviceProperties2 p2;
  VkPhysicalDeviceFeatures2 f2;
  VkExtensionProperties* have;
  u32 n = 0, i, k, found = 0;

  g.asked = 0;
  if (!list || !props2 || !features2 || list(physical, NULL, &n, NULL) != VK_SUCCESS || !n)
  {
    printf("vkdev rt: off, this Vulkan is older than 1.2\n");
    return 0;
  }
  have = (VkExtensionProperties*)calloc(n, sizeof(*have));
  if (!have)
  {
    return 0;
  }
  list(physical, NULL, &n, have);
  for (i = 0; i < n; i++)
  {
    for (k = 0; k < 3u; k++)
    {
      found |= strcmp(have[i].extensionName, want[k]) == 0 ? 1u << k : 0u;
    }
  }
  free(have);
  memset(&asProps, 0, sizeof(asProps));
  memset(&p2, 0, sizeof(p2));
  asProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
  p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
  p2.pNext = found == 7u ? &asProps : NULL;
  props2(physical, &p2);
  if (found != 7u || p2.properties.apiVersion < VK_API_VERSION_1_2)
  {
    printf("vkdev rt: off, %s has no ray queries\n", p2.properties.deviceName);
    return 0;
  }
  memset(&g_f12, 0, sizeof(g_f12));
  memset(&g_fAs, 0, sizeof(g_fAs));
  memset(&g_fRq, 0, sizeof(g_fRq));
  memset(&f2, 0, sizeof(f2));
  f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  g_f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  g_fAs.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
  g_fRq.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
  f2.pNext = &g_f12;
  g_f12.pNext = &g_fAs;
  g_fAs.pNext = &g_fRq;
  features2(physical, &f2);
  if (!g_fAs.accelerationStructure || !g_fRq.rayQuery || !g_f12.bufferDeviceAddress ||
      !g_f12.runtimeDescriptorArray || !g_f12.descriptorBindingPartiallyBound ||
      !g_f12.shaderSampledImageArrayNonUniformIndexing)
  {
    printf("vkdev rt: off, the driver of %s lacks a feature ray queries need\n", p2.properties.deviceName);
    return 0;
  }
  // only what is used, not everything the driver can do
  g.stores = f2.features.fragmentStoresAndAtomics;
  memset(&g_f2, 0, sizeof(g_f2));
  g_f2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  g_f2.features = *features;
  g_f2.features.fragmentStoresAndAtomics = f2.features.fragmentStoresAndAtomics;
  memset(&g_f12, 0, sizeof(g_f12));
  memset(&g_fAs, 0, sizeof(g_fAs));
  g_f12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
  g_f12.bufferDeviceAddress = VK_TRUE;
  g_f12.runtimeDescriptorArray = VK_TRUE;
  g_f12.descriptorBindingPartiallyBound = VK_TRUE;
  g_f12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
  g_f12.pNext = &g_fAs;
  g_fAs.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
  g_fAs.accelerationStructure = VK_TRUE;
  g_fAs.pNext = &g_fRq;
  g_fRq.pNext = &g_f2;
  g_f2.pNext = (void*)info->pNext;
  info->pNext = &g_f12;
  info->pEnabledFeatures = NULL; // they are in the chain now
  for (k = 0; k < 3u; k++)
  {
    ext[(*extCount)++] = want[k];
  }
  info->ppEnabledExtensionNames = ext;
  info->enabledExtensionCount = *extCount;
  g.scratchAlign = asProps.minAccelerationStructureScratchOffsetAlignment;
  g.scratchAlign = g.scratchAlign < 256u ? 256u : g.scratchAlign;
  return 1;
}

// Records the requested ray query status and prints a message if ray queries are enabled.
void vk_rtx_device_opened(int asked)
{
  g.asked = asked;
  if (asked)
  {
    printf("vkdev rt: ray queries are on\n");
  }
  fflush(stdout);
}

// Tells if ray queries were asked for when the device was opened.
int vk_rtx_supported(void)
{
  return g.asked;
}

// Returns buffer usage flags indicating shader device address and acceleration structure build input read-only
// usage if a specific condition is true.
VkBufferUsageFlags vk_rtx_buffer_usage(void)
{
  return g.asked ? VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                       VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR
                 : 0u;
}

// Returns a structure containing a memory allocation flag if a global flag is set, otherwise it returns null.
const void* vk_rtx_memory_next(void)
{
  static const VkMemoryAllocateFlagsInfo info = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, NULL,
                                                  VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0u };

  return g.asked ? &info : NULL;
}

// Attempts to retrieve necessary Vulkan device function pointers for RTX support, returning success or failure.
static int resolve(void)
{
  PFN_vkGetDeviceProcAddr gdpa;
  int ok = 1;

  if (g.tried)
  {
    return g.open;
  }
  g.tried = 1;
  g.res = vk_res_get();
  if (!g.res || !g.asked)
  {
    return 0;
  }
  g.dev = vk_res_device_handle(g.res);
  gdpa = vk_res_device_proc_addr(g.res);
#define RTX_RESOLVE(V)                                                                                    \
  g.V = (PFN_##V)gdpa(g.dev, #V);                                                                         \
  if (!g.V)                                                                                               \
  {                                                                                                       \
    printf("vkdev rt: the device answers no %s\n", #V);                                                   \
    ok = 0;                                                                                               \
  }
  RTX_COMMANDS(RTX_RESOLVE)
#undef RTX_RESOLVE
  g.open = ok;
  return ok;
}

// Releases the Vulkan buffer and memory associated with a given buffer structure.
static void buf_free(struct buf* b)
{
  if (b->buffer)
  {
    g.vkDestroyBuffer(g.dev, b->buffer, NULL);
  }
  if (b->memory)
  {
    g.vkFreeMemory(g.dev, b->memory, NULL);
  }
  memset(b, 0, sizeof(*b));
}

// Creates and initializes a buffer object by allocating device memory and binding it to a buffer handle.
static int buf_make(struct buf* b, VkDeviceSize bytes, VkBufferUsageFlags usage, int host)
{
  VkBufferCreateInfo ci;
  VkMemoryAllocateInfo ai;
  VkMemoryRequirements req;
  VkBufferDeviceAddressInfo di;
  u32 type;

  memset(b, 0, sizeof(*b));
  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  ci.size = bytes ? bytes : 16u;
  ci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  if (g.vkCreateBuffer(g.dev, &ci, NULL, &b->buffer) != VK_SUCCESS)
  {
    b->buffer = VK_NULL_HANDLE;
    return 0;
  }
  g.vkGetBufferMemoryRequirements(g.dev, b->buffer, &req);
  memset(&ai, 0, sizeof(ai));
  ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
  ai.pNext = vk_rtx_memory_next();
  ai.allocationSize = req.size;
  if (!vk_res_pick_memory(g.res, &req,
                          host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                               : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &type))
  {
    buf_free(b);
    return 0;
  }
  ai.memoryTypeIndex = type;
  if (g.vkAllocateMemory(g.dev, &ai, NULL, &b->memory) != VK_SUCCESS)
  {
    b->memory = VK_NULL_HANDLE;
    buf_free(b);
    return 0;
  }
  if (g.vkBindBufferMemory(g.dev, b->buffer, b->memory, 0) != VK_SUCCESS ||
      (host && g.vkMapMemory(g.dev, b->memory, 0, VK_WHOLE_SIZE, 0, &b->map) != VK_SUCCESS))
  {
    buf_free(b);
    return 0;
  }
  memset(&di, 0, sizeof(di));
  di.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
  di.buffer = b->buffer;
  b->at = g.vkGetBufferDeviceAddress(g.dev, &di);
  b->bytes = ci.size;
  return 1;
}

// Creates a Vulkan acceleration structure and optionally retrieves its device address.
static VkAccelerationStructureKHR as_make(const struct buf* store, VkDeviceSize at, VkDeviceSize bytes,
                                          VkAccelerationStructureTypeKHR type, VkDeviceAddress* where)
{
  VkAccelerationStructureCreateInfoKHR ci;
  VkAccelerationStructureDeviceAddressInfoKHR di;
  VkAccelerationStructureKHR as = VK_NULL_HANDLE;

  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR;
  ci.buffer = store->buffer;
  ci.offset = at;
  ci.size = bytes;
  ci.type = type;
  if (g.vkCreateAccelerationStructureKHR(g.dev, &ci, NULL, &as) != VK_SUCCESS)
  {
    return VK_NULL_HANDLE;
  }
  if (where)
  {
    memset(&di, 0, sizeof(di));
    di.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR;
    di.accelerationStructure = as;
    *where = g.vkGetAccelerationStructureDeviceAddressKHR(g.dev, &di);
  }
  return as;
}

// Calculates the smallest multiple of a that is greater than or equal to v.
static VkDeviceSize up(VkDeviceSize v, VkDeviceSize a)
{
  return (v + a - 1u) / a * a;
}

// ---- the map ----
static void world_free(struct world* w)
{
  u32 i;

  if (!w)
  {
    return;
  }
  for (i = 0; w->mesh && i < w->meshCount; i++)
  {
    if (w->mesh[i].as)
    {
      g.vkDestroyAccelerationStructureKHR(g.dev, w->mesh[i].as, NULL);
    }
  }
  for (i = 0; w->texView && i < w->texCount; i++)
  {
    if (w->texView[i])
    {
      g.vkDestroyImageView(g.dev, w->texView[i], NULL);
    }
  }
  for (i = 0; i < w->oldCount; i++)
  {
    g.vkDestroyImageView(g.dev, w->old[i].view, NULL);
  }
  free(w->old);
  buf_free(&w->tris);
  buf_free(&w->cutStage);
  buf_free(&w->cut);
  buf_free(&w->store);
  free(w->mesh);
  free(w->inst);
  free(w->cell);
  free((void*)w->tex);
  free(w->texImg);
  free(w->texView);
  free(w->probe);
  free(w);
}

// Hashes an x and y position to a cell of the lookup table, on a 16-unit grid.
static u32 cell_of(float x, float y)
{
  int cx = (int)floorf(x / 16.0f), cy = (int)floorf(y / 16.0f);

  return ((u32)cx * 73856093u ^ (u32)cy * 19349663u) & (RTX_CELLS - 1u);
}

// Tells if one of the map's own models stands at this position, so a moving copy is not added twice.
static int is_static_model(const struct world* w, const float* m) // is something of the map's own there?
{
  u32 i;

  for (i = w->cellHead[cell_of(m[3], m[7])]; i; i = w->cell[i - 1u].next)
  {
    const float* a = w->cell[i - 1u].at;

    if (fabsf(a[0] - m[3]) < 0.25f && fabsf(a[1] - m[7]) < 0.25f && fabsf(a[2] - m[11]) < 0.25f)
    {
      return 1;
    }
  }
  return 0;
}

// Copies a reason text to the caller's buffer.
static void world_say(char* why, size_t whySize, const char* what)
{
  if (why && whySize)
  {
    snprintf(why, whySize, "%s", what);
  }
}

// Processes map data to populate a world structure, which is needed to prepare geometry for rendering.
int vk_rtx_world(const struct vk_rtx_map* map, char* why, size_t whySize)
{
  struct world *w, *old;
  VkDeviceSize tris = 0, cuts = 0;
  float* to;
  struct vk_rtx_cut* info;
  u32 i;

  world_say(why, whySize, "");
  if (!vk_rtx_supported() || !resolve())
  {
    world_say(why, whySize, "the device has no ray queries");
    return 0;
  }
  if (!map)
  {
    pthread_mutex_lock(&g_mapLock);
    old = g.next;
    g.next = NULL;
    g.nextSet = 1;
    pthread_mutex_unlock(&g_mapLock);
    world_free(old); // never seen by the draw thread
    return 1;
  }
  w = (struct world*)calloc(1, sizeof(*w));
  if (!w)
  {
    return 0;
  }
  for (i = 0; i < map->meshCount; i++)
  {
    tris += (VkDeviceSize)map->meshes[i].solidTris + map->meshes[i].cutTris;
    cuts += map->meshes[i].cutTris;
  }
  snprintf(w->name, sizeof(w->name), "%s", map->name ? map->name : "?");
  w->meshCount = map->meshCount;
  w->texCount = map->textureCount < VK_RTX_TEXTURES ? map->textureCount : VK_RTX_TEXTURES;
  w->probeCount = map->probeCount;
  w->vertexBuffer = map->vertexBuffer;
  w->triCount = (u32)tris;
  w->cutCount = (u32)cuts;
  w->mesh = (struct mesh*)calloc(map->meshCount + 1u, sizeof(*w->mesh));
  w->inst = (VkAccelerationStructureInstanceKHR*)calloc(map->instanceCount + 1u, sizeof(*w->inst));
  w->cell = (struct cell*)calloc(map->instanceCount * 4u + 1u, sizeof(*w->cell));
  w->tex = (const void* const**)calloc(w->texCount + 1u, sizeof(*w->tex));
  w->texImg = (VkImage*)calloc(w->texCount + 1u, sizeof(*w->texImg));
  w->texView = (VkImageView*)calloc(w->texCount + 1u, sizeof(*w->texView));
  w->probe = (struct vk_rtx_probe*)calloc(map->probeCount + 1u, sizeof(*w->probe));
  if (!tris || cuts >= 0xFFFFFFu || !w->mesh || !w->inst || !w->cell || !w->tex || !w->texImg || !w->texView ||
      !w->probe ||
      !buf_make(&w->tris, tris * 36u, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1) ||
      !buf_make(&w->cutStage, cuts * sizeof(struct vk_rtx_cut), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, 1) ||
      !buf_make(&w->cut, cuts * sizeof(struct vk_rtx_cut),
                VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0))
  {
    world_say(why, whySize, tris ? "no memory for the map's triangles" : "the map has no triangles");
    world_free(w);
    return 0;
  }
  to = (float*)w->tris.map;
  info = (struct vk_rtx_cut*)w->cutStage.map;
  tris = cuts = 0;
  for (i = 0; i < map->meshCount; i++)
  {
    const struct vk_rtx_mesh* m = &map->meshes[i];

    w->mesh[i].solidTris = m->solidTris;
    w->mesh[i].cutTris = m->cutTris;
    w->mesh[i].solidAt = (u32)tris;
    w->mesh[i].cutAt = (u32)(tris + m->solidTris);
    memcpy(to + tris * 9u, m->solid, (size_t)m->solidTris * 36u);
    memcpy(to + (tris + m->solidTris) * 9u, m->cut, (size_t)m->cutTris * 36u);
    memcpy(info + cuts, m->cutInfo, (size_t)m->cutTris * sizeof(*info));
    w->mesh[i].at = cuts; // until it is built: where its cut triangles start
    tris += (VkDeviceSize)m->solidTris + m->cutTris;
    cuts += m->cutTris;
  }
  for (i = 0; i < map->instanceCount; i++)
  {
    const struct vk_rtx_instance* in = &map->instances[i];
    VkAccelerationStructureInstanceKHR* o = &w->inst[w->instCount];
    int dx, dy;

    if (in->mesh >= w->meshCount || !(w->mesh[in->mesh].solidTris + w->mesh[in->mesh].cutTris))
    {
      continue;
    }
    memcpy(o->transform.matrix, in->m, sizeof(in->m));
    o->instanceCustomIndex = (u32)w->mesh[in->mesh].at & 0xFFFFFFu;
    o->mask = 0xFFu;
    o->flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    o->accelerationStructureReference = in->mesh; // the mesh, until its address is known
    w->instCount++;
    for (dx = 0; i && dx < 4; dx++) // into every cell its place may round into
    {
      float x = in->m[3] + ((dx & 1) ? 0.25f : -0.25f), y = in->m[7] + ((dx & 2) ? 0.25f : -0.25f);
      u32 c = cell_of(x, y), k = w->cellHead[c];

      dy = k && w->cell[k - 1u].at[0] == in->m[3] && w->cell[k - 1u].at[1] == in->m[7] &&
           w->cell[k - 1u].at[2] == in->m[11];
      if (!dy)
      {
        struct cell* e = &w->cell[w->cellCount++];

        e->at[0] = in->m[3];
        e->at[1] = in->m[7];
        e->at[2] = in->m[11];
        e->next = k;
        w->cellHead[c] = w->cellCount;
      }
    }
  }
  memcpy((void*)w->tex, map->textures, w->texCount * sizeof(*w->tex));
  memcpy(w->probe, map->probes, w->probeCount * sizeof(*w->probe));
  pthread_mutex_lock(&g_mapLock);
  old = g.next;
  g.next = w;
  g.nextSet = 1;
  pthread_mutex_unlock(&g_mapLock);
  world_free(old);
  return 1;
}

// Updates a global effect state variable to ensure thread visibility of the new value.
void vk_rtx_effects(u32 bits)
{
  g.effects = bits; // one aligned word: the draw thread sees the old one or the new one
}

// Checks if world rendering is desired by examining global state variables protected by a mutex.
int vk_rtx_wants_world(void)
{
  int want;

  if (!g.open || !g.layout || !g.effects)
  {
    return 0;
  }
  pthread_mutex_lock(&g_mapLock);
  want = g.nextSet ? g.next == NULL : g.world == NULL;
  pthread_mutex_unlock(&g_mapLock);
  return want;
}

// Puts a world on the list of worlds to free once no frame uses them.
static void world_retire(struct world* w)
{
  if (w)
  {
    w->deadAt = g.frame + RTX_RING;
    w->next = g.dead;
    g.dead = w;
  }
}

// Between frames, swaps in the newly built world and frees retired ones that no frame uses any more.
static void world_take(void) // the draw thread, between frames
{
  struct world **at, *w;

  pthread_mutex_lock(&g_mapLock);
  if (g.nextSet)
  {
    world_retire(g.world);
    g.world = g.next;
    g.refused = 0;
    g.next = NULL;
    g.nextSet = 0;
  }
  pthread_mutex_unlock(&g_mapLock);
  for (at = &g.dead; (w = *at) != NULL;)
  {
    if ((int)(g.frame - w->deadAt) > 0)
    {
      *at = w->next;
      world_free(w);
    }
    else
    {
      at = &w->next;
    }
  }
}

// Cleans up image views and removes image references from world and old texture arrays when an image is no longer
// used.
void vk_rtx_image_gone(VkImage img)
{
  struct world* w = g.world;
  u32 i;

  // No frame reads this image any more (vk_res_collect), so its views go with it. The engine streams its
  // textures: this is an everyday event, and the next frame picks up whatever took the place.
  for (i = 0; w && i < w->texCount; i++)
  {
    if (w->texImg[i] == img)
    {
      if (w->texView[i])
      {
        g.vkDestroyImageView(g.dev, w->texView[i], NULL);
      }
      w->texView[i] = VK_NULL_HANDLE;
      w->texImg[i] = VK_NULL_HANDLE;
    }
  }
  for (i = 0; w && i < w->oldCount;)
  {
    if (w->old[i].img == img)
    {
      g.vkDestroyImageView(g.dev, w->old[i].view, NULL);
      w->old[i] = w->old[--w->oldCount];
    }
    else
    {
      i++;
    }
  }
}

// ---- the frame ----
VkDescriptorSetLayout vk_rtx_set_layout(void)
{
  VkDescriptorSetLayoutBinding b[5];
  VkDescriptorBindingFlags flags[5] = { 0, 0, VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT,
                                        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT,
                                        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT };
  VkDescriptorSetLayoutBindingFlagsCreateInfo fi;
  VkDescriptorSetLayoutCreateInfo ci;
  VkDescriptorPoolSize size[5];
  VkDescriptorPoolCreateInfo pi;
  VkDescriptorSetAllocateInfo ai;
  VkSamplerCreateInfo si;
  u32 i;

  if (g.layout || !vk_rtx_supported() || !resolve())
  {
    return g.layout;
  }
  memset(b, 0, sizeof(b));
  memset(size, 0, sizeof(size));
  for (i = 0; i < 5u; i++)
  {
    b[i].binding = i;
    b[i].descriptorType = i == 0 ? VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR
                          : i == 1 ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
                          : i == 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER
                                   : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    b[i].descriptorCount = i == 2 ? VK_RTX_TEXTURES : 1u;
    b[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    size[i].type = b[i].descriptorType;
    size[i].descriptorCount = b[i].descriptorCount * RTX_RING;
  }
  memset(&fi, 0, sizeof(fi));
  fi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
  fi.bindingCount = 5;
  fi.pBindingFlags = flags;
  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
  ci.pNext = &fi;
  ci.bindingCount = 5;
  ci.pBindings = b;
  memset(&pi, 0, sizeof(pi));
  pi.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
  pi.maxSets = RTX_RING;
  pi.poolSizeCount = 5;
  pi.pPoolSizes = size;
  memset(&si, 0, sizeof(si));
  si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  si.magFilter = si.minFilter = VK_FILTER_LINEAR;
  if (g.vkCreateDescriptorSetLayout(g.dev, &ci, NULL, &g.layout) != VK_SUCCESS)
  {
    g.layout = VK_NULL_HANDLE;
  }
  else if (g.vkCreateDescriptorPool(g.dev, &pi, NULL, &g.pool) != VK_SUCCESS ||
           g.vkCreateSampler(g.dev, &si, NULL, &g.sampler) != VK_SUCCESS)
  {
    g.open = 0;
  }
  else
  {
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = g.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &g.layout;
    for (i = 0; i < RTX_RING; i++)
    {
      if (g.vkAllocateDescriptorSets(g.dev, &ai, &g.ring[i].set) != VK_SUCCESS)
      {
        g.open = 0;
      }
    }
  }
  return g.layout;
}

// Returns the ray traced effects that can be drawn now, or 0 when something they need is missing.
u32 vk_rtx_live(void)
{
  return g.open && !g.refused && g.layout && g.world && g.effects ? g.effects | (g.stores ? VK_RTX_HISTORY : 0u) : 0u;
}

// Returns the value of the global variable g.built, indicating if the RTX backend was successfully built.
int vk_rtx_built(void)
{
  return g.built;
}

// Returns a specific descriptor set from a ring buffer based on the current frame number.
VkDescriptorSet vk_rtx_set(void)
{
  return g.ring[g.frame % RTX_RING].set;
}

// Tells if a matrix only moves things, without turning or scaling them.
static int plain_axes(const float* m) // rows of a matrix that only moves
{
  static const float one[12] = { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0 };
  int r, c;

  for (r = 0; r < 3; r++)
  {
    for (c = 0; c < 3; c++)
    {
      if (fabsf(m[r * 4 + c] - one[r * 4 + c]) > 1e-4f)
      {
        return 0;
      }
    }
  }
  return 1;
}

// Checks if the provided draw bind structure references the world's vertex buffer.
static int map_draw(const struct vk_draw_bind* b) // the map's own surfaces, from its one vertex buffer
{
  const struct vk_res_slot* s = g.world && g.world->vertexBuffer ? vk_d3d9_res_of(g.world->vertexBuffer) : NULL;

  return s && s->buffer && b->nBind && b->bind[0].buffer == s->buffer;
}

// A moving thing goes into the frame's scene, now that the point its matrix is relative to is known.
static void caster_add(const struct caster* c, const float* m, int fresh)
{
  float at[12];
  u32 i;

  memcpy(at, m, sizeof(at));
  for (i = 0; i < 3u; i++)
  {
    at[i * 4u + 3u] += g.passEye[i];
  }
  // vertices already in the world's own place are skinned this frame, or the engine's cache of the map's
  // models, which it fills once
  if (plain_axes(at) && fabsf(at[3]) + fabsf(at[7]) + fabsf(at[11]) < 1.0f ? !fresh : is_static_model(g.world, at))
  {
    g.still++;
    return; // the map's own models: they are in the scene already
  }
  if (g.casters >= RTX_CASTERS)
  {
    g.dropped++;
    return;
  }
  for (i = 0; i < g.casters; i++) // the same thing in the next shadow map
  {
    const struct caster* o = &g.caster[i];

    if (o->vb == c->vb && o->vat == c->vat && o->iat == c->iat &&
        memcmp(g.group[o->group], at, sizeof(at)) == 0)
    {
      return;
    }
  }
  if (!g.groups || memcmp(g.group[g.groups - 1u], at, sizeof(at)) != 0)
  {
    if (g.groups >= RTX_GROUPS)
    {
      g.dropped++;
      return;
    }
    memcpy(g.group[g.groups++], at, sizeof(at));
  }
  g.caster[g.casters] = *c;
  g.caster[g.casters++].group = g.groups - 1u;
}

// Processes waiting caster data, adding it if a shadow eye was seen, or incrementing a drop counter otherwise.
static void casters_settle(void) // those that waited: with the eye there is, if this frame has shown one
{
  u32 i;

  for (i = 0; i < g.waits; i++)
  {
    if (g.shadowEyeSeen)
    {
      caster_add(&g.wait[i].c, g.wait[i].m, g.wait[i].fresh);
    }
    else
    {
      g.dropped++;
    }
  }
  g.waits = 0;
}

// A draw of the engine's shadow pass. The matrices of a pass are relative to the point it looks from;
// the map's own surfaces, which stand still, say where that is. What a pass draws before the first of
// them waits for it: with the last frame's point its shadow would jump whenever the eye moves.
void vk_rtx_caster(const struct vk_draw_bind* b, u64 pass, int indexed, u32 baseVertex, u32 startIndex,
                   u32 primCount)
{
  const float* m;
  struct caster c;
  VkBufferDeviceAddressInfo di;
  u32 i, wide = b->indexFormat == 102u; // D3DFMT_INDEX32

  if (!vk_rtx_live() || g.built || !b->vsConsts || b->vsWorld < 0)
  {
    if (b->vsWorld < 0)
    {
      g.oddCaster++;
      if (!g.built && b->vsMatrix && g.saidOdd < 8u)
      {
        g.saidOdd++;
        printf("vkdev rt: a caster without a world matrix: its shader has %s, %u triangle(s), stride %u, position "
               "type %u\n", b->vsMatrix, primCount, b->nBind ? b->bind[0].stride : 0u, b->posType);
      }
    }
    return;
  }
  if (pass != g.pass)
  {
    if (g.shadowEyeSeen)
    {
      casters_settle(); // the last one showed no map: the frame's other shadow maps look from the same point
    }
    g.pass = pass;
    g.passEyeSeen = 0;
  }
  m = b->vsConsts + (u32)b->vsWorld * 4u;
  if (map_draw(b))
  {
    if (plain_axes(m))
    {
      for (i = 0; i < 3u; i++)
      {
        g.passEye[i] = -m[i * 4u + 3u];
      }
      g.passEyeSeen = g.shadowEyeSeen = 1;
      casters_settle();
    }
    return;
  }
  if (b->nBind && b->bind[0].slot && b->bind[0].slot->bytes == RTX_MODEL_CACHE)
  {
    g.still++;
    return; // the map's own models: they are in the scene already, with the holes of their leaves
  }
  // three floats or four: what the engine skins (every player) has the sign of its binormal behind the place
  if (!indexed || b->topology != 4u || (b->posType != 2u && b->posType != 3u) || !b->nBind ||
      !b->bind[0].buffer || !b->indexBuffer)
  {
    g.oddShape++;
    if (g.saidOdd < 16u)
    {
      g.saidOdd++;
      printf("vkdev rt: a caster of another shape: indexed %d, topology %u, position type %u, stride %u, %u "
             "primitive(s)\n", indexed, b->topology, b->posType, b->nBind ? b->bind[0].stride : 0u, primCount);
    }
    return;
  }
  memset(&c, 0, sizeof(c));
  c.vb = b->bind[0].buffer;
  c.stride = b->bind[0].stride;
  c.vat = (u64)b->bind[0].offset + (u64)baseVertex * c.stride + b->posOffset;
  c.iat = (u64)b->indexOffset + (u64)startIndex * (wide ? 4u : 2u);
  c.tris = primCount;
  c.wide = wide;
  memset(&di, 0, sizeof(di));
  di.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO;
  di.buffer = c.vb;
  c.verts = g.vkGetBufferDeviceAddress(g.dev, &di) + c.vat;
  di.buffer = b->indexBuffer;
  c.index = g.vkGetBufferDeviceAddress(g.dev, &di) + c.iat;
  if (g.passEyeSeen)
  {
    caster_add(&c, m, b->fresh);
  }
  else if (g.waits < RTX_CASTERS)
  {
    g.wait[g.waits].c = c;
    memcpy(g.wait[g.waits].m, m, sizeof(g.wait[0].m));
    g.wait[g.waits++].fresh = b->fresh;
  }
  else
  {
    g.dropped++;
  }
}

// Inserts a memory barrier to synchronize memory accesses between different pipeline stages and access types.
static void barrier(VkCommandBuffer cmd, VkPipelineStageFlags from, VkAccessFlags fromAccess,
                    VkPipelineStageFlags to, VkAccessFlags toAccess)
{
  VkMemoryBarrier b;

  memset(&b, 0, sizeof(b));
  b.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
  b.srcAccessMask = fromAccess;
  b.dstAccessMask = toAccess;
  g.vkCmdPipelineBarrier(cmd, from, to, 0, 1, &b, 0, NULL, 0, NULL);
}

#define AS_STAGE VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR
#define AS_READ VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR
#define AS_WRITE VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR

// Initializes and populates an acceleration structure geometry structure for triangles, setting vertex and index
// data pointers.
static void triangles(VkAccelerationStructureGeometryKHR* ge, VkDeviceAddress verts, u32 stride, u32 maxVertex,
                      VkDeviceAddress index, VkIndexType type, int solid)
{
  memset(ge, 0, sizeof(*ge));
  ge->sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
  ge->geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
  ge->flags = solid ? VK_GEOMETRY_OPAQUE_BIT_KHR : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;
  ge->geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
  ge->geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
  ge->geometry.triangles.vertexData.deviceAddress = verts;
  ge->geometry.triangles.vertexStride = stride;
  ge->geometry.triangles.maxVertex = maxVertex;
  ge->geometry.triangles.indexType = type;
  ge->geometry.triangles.indexData.deviceAddress = index;
}

// Build the map's own structures: once, in the first frame that traces it.
static int world_build(VkCommandBuffer cmd, struct world* w)
{
  VkAccelerationStructureGeometryKHR* ge = calloc((size_t)w->meshCount * 2u, sizeof(*ge));
  VkAccelerationStructureBuildGeometryInfoKHR* bi = calloc(w->meshCount, sizeof(*bi));
  VkAccelerationStructureBuildRangeInfoKHR* range = calloc((size_t)w->meshCount * 2u, sizeof(*range));
  const VkAccelerationStructureBuildRangeInfoKHR** ranges = calloc(w->meshCount, sizeof(*ranges));
  VkAccelerationStructureBuildSizesInfoKHR* size = calloc(w->meshCount, sizeof(*size));
  VkDeviceSize total = 0, at = 0, scratch = 0;
  u32 i, first = 0, k;
  int ok = ge && bi && range && ranges && size;

  for (i = 0; ok && i < w->meshCount; i++)
  {
    struct mesh* m = &w->mesh[i];
    u32 count[2] = { m->solidTris, m->cutTris }, begin[2] = { m->solidAt, m->cutAt }, n = 0;

    for (k = 0; k < 2u; k++)
    {
      // an empty geometry stays, so the shader's triangle numbers never depend on it
      triangles(&ge[i * 2u + k], w->tris.at + (VkDeviceAddress)begin[k] * 36u, 12u,
                count[k] ? count[k] * 3u - 1u : 0u, 0u, VK_INDEX_TYPE_NONE_KHR, k == 0u);
      range[i * 2u + k].primitiveCount = count[k];
      n = k + 1u;
    }
    bi[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bi[i].type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bi[i].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    bi[i].geometryCount = n;
    bi[i].pGeometries = &ge[i * 2u];
    ranges[i] = &range[i * 2u];
    size[i].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    g.vkGetAccelerationStructureBuildSizesKHR(g.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi[i],
                                              count, &size[i]);
    total += up(size[i].accelerationStructureSize, 256u);
    if (size[i].buildScratchSize > g.scratch.bytes - g.scratchAlign)
    {
      printf("vkdev rt: %s needs %llu bytes to build one mesh\n", w->name,
             (unsigned long long)size[i].buildScratchSize);
      ok = 0;
    }
  }
  ok = ok && buf_make(&w->store, total, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0);
  for (i = 0; ok && i < w->meshCount; i++)
  {
    VkDeviceSize need = up(size[i].buildScratchSize, g.scratchAlign);
    u32 cutsAt = (u32)w->mesh[i].at;

    w->mesh[i].as = as_make(&w->store, at, size[i].accelerationStructureSize,
                            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &w->mesh[i].at);
    (void)cutsAt; // the instances carry it
    if (!w->mesh[i].as)
    {
      ok = 0;
      break;
    }
    at += up(size[i].accelerationStructureSize, 256u);
    if (scratch + need > g.scratch.bytes - g.scratchAlign) // no room beside the others: run those first
    {
      g.vkCmdBuildAccelerationStructuresKHR(cmd, i - first, bi + first, ranges + first);
      barrier(cmd, AS_STAGE, AS_WRITE, AS_STAGE, AS_READ | AS_WRITE);
      first = i;
      scratch = 0;
    }
    bi[i].dstAccelerationStructure = w->mesh[i].as;
    bi[i].scratchData.deviceAddress = up(g.scratch.at, g.scratchAlign) + scratch;
    scratch += need;
  }
  if (ok)
  {
    if (first < w->meshCount)
    {
      g.vkCmdBuildAccelerationStructuresKHR(cmd, w->meshCount - first, bi + first, ranges + first);
      barrier(cmd, AS_STAGE, AS_WRITE, AS_STAGE, AS_READ | AS_WRITE);
    }
    for (i = 0; i < w->instCount; i++)
    {
      w->inst[i].accelerationStructureReference = w->mesh[w->inst[i].accelerationStructureReference].at;
    }
    if (w->cutCount)
    {
      VkBufferCopy copy = { 0, 0, (VkDeviceSize)w->cutCount * sizeof(struct vk_rtx_cut) };

      g.vkCmdCopyBuffer(cmd, w->cutStage.buffer, w->cut.buffer, 1, &copy);
      barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    }
    printf("vkdev rt: scene of %s: %u triangle(s) (%u with holes), %u mesh(es), %u instance(s), %u texture(s), "
           "%u probe(s), %u MB\n",
           w->name, w->triCount, w->cutCount, w->meshCount, w->instCount, w->texCount, w->probeCount,
           (u32)(total >> 20));
  }
  else
  {
    printf("vkdev rt: the scene of %s could not be built\n", w->name);
  }
  fflush(stdout);
  free(ge);
  free(bi);
  free(range);
  free((void*)ranges);
  free(size);
  return ok;
}

// The texture in place i is another one now. Its view waits for the image to go (vk_rtx_image_gone).
static void texture_replaced(struct world* w, u32 i)
{
  if (w->texView[i])
  {
    if (w->oldCount == w->oldCap)
    {
      const u32 cap = w->oldCap ? w->oldCap * 2u : 64u;
      struct old_view* more = (struct old_view*)realloc(w->old, cap * sizeof(*more));

      if (more)
      {
        w->old = more;
        w->oldCap = cap;
      }
    }
    if (w->oldCount < w->oldCap) // else: out of memory, and the view leaks, which is the safe answer
    {
      w->old[w->oldCount].img = w->texImg[i];
      w->old[w->oldCount++].view = w->texView[i];
    }
  }
  w->texView[i] = VK_NULL_HANDLE;
  w->texImg[i] = VK_NULL_HANDLE;
}

// The textures of the map's cut-out triangles, readable by a shader.
static void world_textures(VkCommandBuffer cmd, struct world* w)
{
  u32 i;

  for (i = 0; i < w->texCount; i++)
  {
    struct vk_res_slot* s = (struct vk_res_slot*)vk_d3d9_res_of(*w->tex[i]);
    VkImageMemoryBarrier b;

    if (!s || !s->made || !s->isImage || !s->image || s->depth || s->arraySize > 1u ||
        vk_res_depth_format(s->vkformat))
    {
      if (w->texImg[i])
      {
        texture_replaced(w, i);
      }
      continue;
    }
    if (w->texImg[i] && w->texImg[i] != s->image)
    {
      texture_replaced(w, i);
    }
    if (s->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
    {
      memset(&b, 0, sizeof(b));
      b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
      b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
      b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      b.oldLayout = s->layout;
      b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = s->image;
      b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      b.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
      b.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
      g.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0,
                             NULL, 0, NULL, 1, &b);
      vk_res_note_layout(g.res, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    if (!w->texView[i])
    {
      VkImageViewCreateInfo vi;

      memset(&vi, 0, sizeof(vi));
      vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
      vi.image = s->image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format = s->vkformat;
      vi.components = vk_res_swizzle(s->format);
      vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      vi.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
      vi.subresourceRange.layerCount = 1;
      if (g.vkCreateImageView(g.dev, &vi, NULL, &w->texView[i]) != VK_SUCCESS)
      {
        w->texView[i] = VK_NULL_HANDLE;
      }
      w->texImg[i] = s->image;
    }
  }
}

// Updates descriptor sets with acceleration structures, a buffer, and image samplers, and optionally updates
// storage images for history.
static void set_write(struct ring* r, const struct world* w)
{
  static VkDescriptorImageInfo img[VK_RTX_TEXTURES]; // the draw thread's alone
  VkWriteDescriptorSetAccelerationStructureKHR as;
  VkDescriptorBufferInfo buffer = { w->cut.buffer, 0, VK_WHOLE_SIZE };
  VkWriteDescriptorSet d[3], images[2];
  VkDescriptorImageInfo history[2];
  VkImageView any = VK_NULL_HANDLE;
  u32 i;

  for (i = 0; i < w->texCount && !any; i++)
  {
    any = w->texView[i];
  }
  for (i = 0; i < w->texCount; i++)
  {
    img[i].sampler = g.sampler;
    img[i].imageView = w->texView[i] ? w->texView[i] : any;
    img[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  }
  memset(&as, 0, sizeof(as));
  as.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR;
  as.accelerationStructureCount = 1;
  as.pAccelerationStructures = &r->tlas;
  memset(d, 0, sizeof(d));
  for (i = 0; i < 3u; i++)
  {
    d[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    d[i].dstSet = r->set;
    d[i].dstBinding = i;
    d[i].descriptorCount = i == 2u ? w->texCount : 1u;
  }
  d[0].pNext = &as;
  d[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
  d[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  d[1].pBufferInfo = &buffer;
  d[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  d[2].pImageInfo = img;
  g.vkUpdateDescriptorSets(g.dev, any ? 3u : 2u, d, 0, NULL);
  if (g.hist.w)
  {
    memset(images, 0, sizeof(images));
    for (i = 0; i < 2u; i++) // 3: the last frame's, 4: this one's
    {
      history[i].sampler = VK_NULL_HANDLE;
      history[i].imageView = g.hist.view[(g.frame + 1u + i) & 1u];
      history[i].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      images[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      images[i].dstSet = r->set;
      images[i].dstBinding = 3u + i;
      images[i].descriptorCount = 1u;
      images[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      images[i].pImageInfo = &history[i];
    }
    g.vkUpdateDescriptorSets(g.dev, 2u, images, 0, NULL);
  }
}

// Releases allocated Vulkan image views, images, and memory associated with the history structure.
static void history_free(struct history* h)
{
  u32 i;

  for (i = 0; i < 2u; i++)
  {
    if (h->view[i])
    {
      g.vkDestroyImageView(g.dev, h->view[i], NULL);
    }
    if (h->image[i])
    {
      g.vkDestroyImage(g.dev, h->image[i], NULL);
    }
    if (h->memory[i])
    {
      g.vkFreeMemory(g.dev, h->memory[i], NULL);
    }
  }
  memset(h, 0, sizeof(*h));
}

// Creates and initializes two image resources, their associated memory, and view objects for history tracking.
static int history_make(struct history* h, u32 width, u32 height)
{
  u32 i, type;

  memset(h, 0, sizeof(*h));
  for (i = 0; i < 2u; i++)
  {
    VkImageCreateInfo ii;
    VkImageViewCreateInfo vi;
    VkMemoryAllocateInfo ai;
    VkMemoryRequirements req;

    memset(&ii, 0, sizeof(ii));
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R16G16B16A16_SFLOAT; // every device stores to it
    ii.extent.width = width;
    ii.extent.height = height;
    ii.extent.depth = ii.mipLevels = ii.arrayLayers = 1u;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (g.vkCreateImage(g.dev, &ii, NULL, &h->image[i]) != VK_SUCCESS)
    {
      h->image[i] = VK_NULL_HANDLE;
      break;
    }
    g.vkGetImageMemoryRequirements(g.dev, h->image[i], &req);
    memset(&ai, 0, sizeof(ai));
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    if (!vk_res_pick_memory(g.res, &req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type))
    {
      break;
    }
    ai.memoryTypeIndex = type;
    if (g.vkAllocateMemory(g.dev, &ai, NULL, &h->memory[i]) != VK_SUCCESS)
    {
      h->memory[i] = VK_NULL_HANDLE;
      break;
    }
    memset(&vi, 0, sizeof(vi));
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = h->image[i];
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = ii.format;
    vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    vi.subresourceRange.levelCount = vi.subresourceRange.layerCount = 1u;
    if (g.vkBindImageMemory(g.dev, h->image[i], h->memory[i], 0) != VK_SUCCESS ||
        g.vkCreateImageView(g.dev, &vi, NULL, &h->view[i]) != VK_SUCCESS)
    {
      h->view[i] = VK_NULL_HANDLE;
      break;
    }
  }
  if (i < 2u)
  {
    history_free(h);
    return 0;
  }
  h->w = width;
  h->h = height;
  return 1;
}

// The two history images: the size of the target, the one this frame writes empty, both in the general
// layout. Off (g.stores = 0) when they do not fit: the light is then the noisy one of a single frame.
static void history_ready(VkCommandBuffer cmd, u32 width, u32 height)
{
  VkImageMemoryBarrier b[2];
  VkClearColorValue none;
  VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
  u32 i, now = g.frame & 1u;
  int fresh = 0;

  for (i = 0; i < 4u; i++)
  {
    if (g.histDead[i].w && g.frame >= g.histDead[i].deadAt)
    {
      history_free(&g.histDead[i]);
    }
  }
  if (g.hist.w != width || g.hist.h != height)
  {
    if (g.hist.w)
    {
      for (i = 0; i < 4u && g.histDead[i].w; i++)
      {
      }
      if (i == 4u) // four sizes in four frames: a window being dragged. The old ones do until it rests.
      {
        width = g.hist.w;
      }
      else
      {
        g.hist.deadAt = g.frame + RTX_RING + 1u;
        g.histDead[i] = g.hist;
        memset(&g.hist, 0, sizeof(g.hist));
      }
    }
    if (!g.hist.w)
    {
      if (!width || !height || !history_make(&g.hist, width, height))
      {
        printf("vkdev rt: no room for the light of the last frame (%ux%u), one frame's has to do\n", width, height);
        g.stores = 0;
        return;
      }
      fresh = 1;
      g.histFrame = 0;
    }
  }
  memset(b, 0, sizeof(b));
  for (i = 0; i < 2u; i++)
  {
    b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b[i].srcAccessMask = fresh ? 0u : VK_ACCESS_SHADER_WRITE_BIT;
    b[i].dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    b[i].oldLayout = fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL;
    b[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
    b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b[i].image = g.hist.image[i];
    b[i].subresourceRange = all;
  }
  g.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                         VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                         2, b);
  memset(&none, 0, sizeof(none)); // w = 0: nothing known here
  for (i = 0; i < 2u; i++)
  {
    if (i == now || fresh)
    {
      g.vkCmdClearColorImage(cmd, g.hist.image[i], VK_IMAGE_LAYOUT_GENERAL, &none, 1, &all);
    }
  }
  barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
          VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

// Tells if a draw uses the same field of view as the scene's camera.
static int same_lens(const float* clipX, const struct view* v) // the same field of view, to a hundredth
{
  float a = clipX[0] * clipX[0] + clipX[1] * clipX[1] + clipX[2] * clipX[2];
  float b = v->clip[0][0] * v->clip[0][0] + v->clip[0][1] * v->clip[0][1] + v->clip[0][2] * v->clip[0][2];

  return fabsf(a - b) <= 0.02f * b;
}

// This frame's moving things, each group one structure, into the ring entry's own memory.
static u32 casters_build(VkCommandBuffer cmd, struct ring* r, VkAccelerationStructureInstanceKHR* to)
{
  static VkAccelerationStructureGeometryKHR ge[RTX_CASTERS];
  static VkAccelerationStructureBuildRangeInfoKHR range[RTX_CASTERS];
  static VkAccelerationStructureBuildGeometryInfoKHR bi[RTX_GROUPS];
  static const VkAccelerationStructureBuildRangeInfoKHR* ranges[RTX_GROUPS];
  static u32 count[RTX_CASTERS];
  VkDeviceSize at = 0, scratch = 0;
  u32 i, n, made = 0;

  for (i = 0; i < g.casters; i += n)
  {
    VkAccelerationStructureBuildSizesInfoKHR size;
    VkDeviceAddress where = 0;
    u32 group = g.caster[i].group;

    for (n = 0; i + n < g.casters && g.caster[i + n].group == group; n++)
    {
      const struct caster* c = &g.caster[i + n];

      triangles(&ge[i + n], c->verts, c->stride, 0xFFFFu, c->index,
                c->wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16, 1);
      memset(&range[i + n], 0, sizeof(range[0]));
      range[i + n].primitiveCount = count[i + n] = c->tris;
    }
    memset(&bi[made], 0, sizeof(bi[0]));
    bi[made].sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
    bi[made].type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR;
    bi[made].flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    bi[made].geometryCount = n;
    bi[made].pGeometries = &ge[i];
    ranges[made] = &range[i];
    memset(&size, 0, sizeof(size));
    size.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
    g.vkGetAccelerationStructureBuildSizesKHR(g.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi[made],
                                              &count[i], &size);
    if (at + size.accelerationStructureSize > r->blasStore.bytes ||
        scratch + size.buildScratchSize > g.scratch.bytes - g.scratchAlign)
    {
      g.dropped += n;
      continue;
    }
    r->blas[made] = as_make(&r->blasStore, at, size.accelerationStructureSize,
                            VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, &where);
    if (!r->blas[made])
    {
      g.dropped += n;
      continue;
    }
    bi[made].dstAccelerationStructure = r->blas[made];
    bi[made].scratchData.deviceAddress = up(g.scratch.at, g.scratchAlign) + scratch;
    at += up(size.accelerationStructureSize, 256u);
    scratch += up(size.buildScratchSize, g.scratchAlign);
    memset(&to[made], 0, sizeof(to[0]));
    memcpy(to[made].transform.matrix, g.group[group], sizeof(g.group[0]));
    to[made].instanceCustomIndex = 0xFFFFFFu; // DYNAMIC in rtx_helper.glsl
    to[made].mask = 0xFFu;
    to[made].flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
    to[made].accelerationStructureReference = where;
    made++;
  }
  r->blasCount = made;
  if (made)
  {
    g.vkCmdBuildAccelerationStructuresKHR(cmd, made, bi, ranges);
    barrier(cmd, AS_STAGE, AS_WRITE, AS_STAGE, AS_READ | AS_WRITE);
  }
  return made;
}

// Builds the acceleration structure for the current frame if necessary, otherwise it returns.
void vk_rtx_build(VkCommandBuffer cmd, u32 width, u32 height)
{
  struct ring* r = &g.ring[g.frame % RTX_RING];
  struct world* w = g.world;
  VkAccelerationStructureGeometryKHR ge;
  VkAccelerationStructureBuildGeometryInfoKHR bi;
  VkAccelerationStructureBuildSizesInfoKHR size;
  VkAccelerationStructureBuildRangeInfoKHR range;
  const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
  u32 i, n;

  if (g.built || !w)
  {
    return;
  }
  casters_settle();
  g.built = 1;
  if ((!g.scratch.buffer && !buf_make(&g.scratch, RTX_SCRATCH_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, 0)) ||
      (!r->blasStore.buffer &&
       !buf_make(&r->blasStore, RTX_DYNAMIC_BYTES, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0)))
  {
    goto refused;
  }
  // The GPU is done with this entry: it was last used RTX_RING frames ago.
  for (i = 0; i < r->blasCount; i++)
  {
    g.vkDestroyAccelerationStructureKHR(g.dev, r->blas[i], NULL);
  }
  r->blasCount = 0;
  if (r->instRoom < w->instCount + RTX_GROUPS)
  {
    buf_free(&r->inst);
    r->instRoom = 0;
    if (!buf_make(&r->inst, (VkDeviceSize)(w->instCount + RTX_GROUPS) * sizeof(*w->inst),
                  VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, 1))
    {
      goto refused;
    }
    r->instRoom = w->instCount + RTX_GROUPS;
  }
  // the vertices this frame's uploads brought, and the scratch the last frame's build used
  barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | AS_STAGE, VK_ACCESS_TRANSFER_WRITE_BIT | AS_WRITE, AS_STAGE,
          VK_ACCESS_SHADER_READ_BIT | AS_READ | AS_WRITE);
  if (!w->built && !world_build(cmd, w))
  {
    goto refused;
  }
  w->built = 1;
  world_textures(cmd, w);
  memcpy(r->inst.map, w->inst, w->instCount * sizeof(*w->inst));
  n = w->instCount + casters_build(cmd, r, (VkAccelerationStructureInstanceKHR*)r->inst.map + w->instCount);

  memset(&ge, 0, sizeof(ge));
  ge.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
  ge.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
  ge.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
  ge.geometry.instances.data.deviceAddress = r->inst.at;
  memset(&bi, 0, sizeof(bi));
  bi.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR;
  bi.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
  bi.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
  bi.geometryCount = 1;
  bi.pGeometries = &ge;
  memset(&size, 0, sizeof(size));
  size.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR;
  g.vkGetAccelerationStructureBuildSizesKHR(g.dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bi,
                                            &r->instRoom, &size);
  if (r->tlasBytes < size.accelerationStructureSize || !r->tlas)
  {
    if (r->tlas)
    {
      g.vkDestroyAccelerationStructureKHR(g.dev, r->tlas, NULL);
      r->tlas = VK_NULL_HANDLE;
    }
    buf_free(&r->tlasStore);
    r->tlasBytes = size.accelerationStructureSize;
    if (!buf_make(&r->tlasStore, r->tlasBytes, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, 0))
    {
      goto refused;
    }
    r->tlas = as_make(&r->tlasStore, 0, r->tlasBytes, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, NULL);
  }
  if (!r->tlas || size.buildScratchSize > g.scratch.bytes - g.scratchAlign)
  {
    goto refused;
  }
  bi.dstAccelerationStructure = r->tlas;
  bi.scratchData.deviceAddress = up(g.scratch.at, g.scratchAlign);
  memset(&range, 0, sizeof(range));
  range.primitiveCount = n;
  g.vkCmdBuildAccelerationStructuresKHR(cmd, 1, &bi, &ranges);
  barrier(cmd, AS_STAGE, AS_WRITE, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, AS_READ);
  if (g.stores)
  {
    history_ready(cmd, width, height);
  }
  set_write(r, w);
  if (g.frame - g.saidFrame >= 600u || !g.saidFrame)
  {
    g.saidFrame = g.frame ? g.frame : 1u;
    printf("vkdev rt: frame %u effects %u instances %u moving %u draw(s) in %u group(s), dropped %u, without a "
           "matrix %u, of another shape %u, the map's own %u, late eye %u, in hand %u, eye %.0f %.0f %.0f sun %.2f %.2f %.2f, shadow eye %s\n",
           g.frame, g.effects, n, g.casters, r->blasCount, g.dropped, g.oddCaster, g.oddShape,
           g.still, g.lateEye, g.heldDraws, g.eye[0], g.eye[1],
           g.eye[2], g.sun[0], g.sun[1], g.sun[2], g.shadowEyeIsOurs ? "ours" : "its own");
    fflush(stdout);
  }
  return;

refused:
  printf("vkdev rt: off for this map, its scene did not fit on the device\n");
  fflush(stdout);
  g.refused = 1; // vk_rtx_live answers 0 until another map comes
}

// Where the pixels of a draw are, and what its rays need: rows 240.. of the pixel constants.
void vk_rtx_constants(const struct vk_draw_bind* b, const VkViewport* vp)
{
  float* c = (float*)b->psConsts + 240u * 4u; // the draw state's own block, on the draw state's own thread
  const float* v = b->vsConsts + (u32)b->vsViewProj * 4u;
  const float* r[3];
  float inv[3][3], det;
  u32 i, k;
  int held = 0;

  r[0] = v;       // clip x = r0 . (p, 1)
  r[1] = v + 4u;  // clip y
  r[2] = v + 12u; // clip w
  for (i = 0; i < 3u; i++) // cofactors of the 3x3 the three rows make
  {
    const float *p = r[(i + 1u) % 3u], *q = r[(i + 2u) % 3u];

    for (k = 0; k < 3u; k++)
    {
      inv[k][i] = p[(k + 1u) % 3u] * q[(k + 2u) % 3u] - p[(k + 2u) % 3u] * q[(k + 1u) % 3u];
    }
  }
  det = r[0][0] * inv[0][0] + r[0][1] * inv[1][0] + r[0][2] * inv[2][0];
  det = fabsf(det) > 1e-12f ? 1.0f / det : 0.0f;
  for (k = 0; k < 3u; k++)
  {
    float x = inv[k][0] * det, y = inv[k][1] * det, w = inv[k][2] * det;

    c[0 + k] = x;                                             // DX
    c[4 + k] = y;                                             // DY
    c[8 + k] = w;                                             // D1
    c[12 + k] = -(x * r[0][3] + y * r[1][3] + w * r[2][3]);   // D0
  }
  if (map_draw(b) && b->vsWorld >= 0 && plain_axes(b->vsConsts + (u32)b->vsWorld * 4u))
  {
    for (k = 0; k < 3u; k++)
    {
      g.eye[k] = -b->vsConsts[(u32)b->vsWorld * 4u + k * 4u + 3u];
    }
    if (!g.eyeSeen && g.shadowEyeSeen)
    {
      g.shadowEyeIsOurs = fabsf(g.eye[0] - g.passEye[0]) + fabsf(g.eye[1] - g.passEye[1]) +
                              fabsf(g.eye[2] - g.passEye[2]) < 0.01f;
    }
    g.eyeSeen = 1;
    for (i = 0; i < 3u; i++)
    {
      memcpy(g.now.clip[i], r[i], sizeof(g.now.clip[i]));
    }
    memcpy(g.now.eye, g.eye, sizeof(g.now.eye));
    g.now.seen = 1;
    held = 0;
  }
  else if (g.now.seen || g.before.seen)
  {
    held = !same_lens(r[0], g.now.seen ? &g.now : &g.before); // the weapon in hand has a lens of its own ...
  }
  if (vp->maxDepth < 0.1f) // ... but not at a field of view of 65. Always its own: the front 1/64 of the depth range
  {
    held = 1;
  }
  g.heldDraws += held;
  if (!g.eyeSeen && g.shadowEyeSeen && g.shadowEyeIsOurs)
  {
    memcpy(g.eye, g.passEye, sizeof(g.eye)); // a model before any of the map: the shadow maps know the eye
  }
  else
  {
    g.lateEye += !g.eyeSeen; // last frame's eye, for that draw
  }
  if (b->psSunDir >= 0 && (b->rtSamplers.sun & b->shadowMask))
  {
    const float* s = b->psConsts + (u32)b->psSunDir * 4u;
    float l = sqrtf(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);

    for (k = 0; l > 0.0f && k < 3u; k++)
    {
      g.sun[k] = s[k] / l;
    }
  }
  c[3] = 1.0f; // every pixel traces, unless it has settled (below)
  c[7] = (float)b->rt;
  c[11] = 16384.0f; // how far a sun ray goes
  c[15] = 0.012f;   // the sun's disc: a little wider than the real one, soft at ten steps
  c[19] = 72.0f;    // how far an ambient ray goes: six feet
  c[23] = 1.0f;     // sun rays: a new place takes twice as many, a known one has its past frames too
  for (k = 0; k < 3u; k++)
  {
    c[16 + k] = g.eye[k];
    c[20 + k] = g.sun[k];
  }
  c[24] = vp->x;
  c[25] = vp->y;
  c[26] = vp->width > 0.0f ? 2.0f / vp->width : 0.0f;
  c[27] = vp->height > 0.0f ? 2.0f / vp->height : 0.0f;
  c[28] = c[29] = c[30] = c[31] = 0.0f;
  for (i = 0; b->rtSamplers.reflect && i < 16u; i++)
  {
    if ((b->rtSamplers.reflect & (1u << i)) && g.world)
    {
      for (k = 0; k < g.world->probeCount; k++)
      {
        if (g.world->probe[k].texture == b->tex[i])
        {
          memcpy(&c[28], g.world->probe[k].origin, 12);
          c[31] = 1.0f;
          break;
        }
      }
    }
  }
  c[32] = 1.0f;  // ambient rays, likewise
  // Measured on an RX 9070 at 1080p, Estate from five places and Rust: twice the speed of two rays each everywhere, and
  // a still picture that changes less from frame to frame.
  c[52] = 1500.0f; // the ambient dimming, an effect of inches, fades out from here ...
  c[53] = 2500.0f; // ... to here
  c[54] = 800.0f;  // leaves and glass beyond this get the plain light
  c[55] = 7.5f;    // so many frames, and a pixel's light has settled
  c[33] = 0.9f;  // how much of the ambient light they may take
  c[34] = 1.0f;  // reflections
  c[35] = 0.0f;  // the noise stands still, unless something averages it over frames
  memset(&c[36], 0, 16u * sizeof(*c));
  c[51] = held ? 2.0f : 0.0f;
  if (b->rt & (VK_RTX_HISTORY | VK_RTX_READS))
  {
    c[35] = b->rt & VK_RTX_HISTORY ? (float)(g.frame % 64u) : 0.0f;
    c[3] = 8.0f; // a settled pixel traces every eighth frame
    for (i = 0; i < 3u; i++)
    {
      memcpy(&c[36 + i * 4u], g.before.clip[i], sizeof(g.before.clip[i]));
    }
    memcpy(&c[48], g.before.eye, sizeof(g.before.eye));
    c[51] = held ? 2.0f : g.before.seen && g.histFrame == g.frame ? 1.0f : 0.0f;
  }
}

// Resets various global state variables and increments the frame counter if certain conditions are met.
void vk_rtx_present(void)
{
  if (!g.asked)
  {
    return;
  }
  if (g.built && g.stores && g.hist.w)
  {
    g.histFrame = g.frame + 1u;
  }
  g.before = g.now;
  g.now.seen = 0;
  g.frame++;
  g.built = 0;
  g.casters = g.groups = 0;
  g.eyeSeen = g.passEyeSeen = g.shadowEyeSeen = 0;
  g.waits = 0;
  g.pass = 0;
  if (g.tried)
  {
    world_take();
  }
}
