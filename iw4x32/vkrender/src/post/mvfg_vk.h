#ifndef IW4X32_MVFG_VK_H
#define IW4X32_MVFG_VK_H
// IW4x-32: MVFG on Vulkan - frames generated between two rendered ones from the renderer's motion vectors and depth.
//
//
// Ported from larp (github.com/gamingwithhomie/larp, crates/larp-gpu/src/mvfg.rs + mvfg.hlsl at eb85fe3,
// GPL-3.0-or-later): the same passes in the same order, the same pyramid (LEVELS steps down, then back up), the same
// per-frame constants. The shader is shaders/mvfg_comp.glsl; it says what changed for Vulkan.
//
// It needs neither vendor's runtime, so it is the frame generator r_upscaler's table can offer on every card,
// the GPU box's RX 570 included. Its inputs are the ones upscale.h already names for FSR 2/3: the picture, its depth
// and its motion vectors, at render size, plus the near and far planes.
//
// What is different from larp's host side:
//   - no history copies. larp copies each frame's picture, depth and vectors into textures of its own, to be "A" next
//     time. The renderer here owns its scene targets and keeps two of each anyway (one being drawn, one being shown),
//     so the caller hands both frames in: a "slot" is one (A, B) arrangement of its targets, written once with
//     iw4x32_mvfg_vk_inputs() and named at record time. With two targets of each, two slots cover every frame.
//   - no interface pass (larp's pass 7): the UI is drawn after generation, onto every frame.
//   - rgba8 output only for now (no F_HDR).
//
// Layout contract of iw4x32_mvfg_vk_record():
//   in:  both slots' pictures, depths and vectors are in SHADER_READ_ONLY_OPTIMAL with their writes visible to
//        compute reads; the outputs are in GENERAL and nothing still reads or writes them.
//   out: the outputs are still GENERAL, written by the compute stage.
// The generator's own images live in GENERAL from the first record on; record() keeps their barriers, and its first
// barrier also orders it after any earlier record on the same queue.
//
// Motion vectors (larp's convention): in render pixels after vectorScale, pointing from B (the newer frame) to A:
// A(p + m(p)) = B(p). Depth: rz = depth if depthInverted (1 near, 0 far), else 1 - depth.

#include <stddef.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

#define IW4X32_MVFG_PASSES 7   // shader passes 0..6
#define IW4X32_MVFG_LEVELS 6   // pyramid steps: LEVELS + 1 images, each half the one before (larp's LEVELS)
#define IW4X32_MVFG_MOST 5     // generated frames per rendered one (larp's MOST: 2x to 6x)
#define IW4X32_MVFG_SLOTS 2    // (A, B) arrangements of the caller's targets
#define IW4X32_MVFG_GROUP 8u   // 8x8 invocations a group, every pass
#define IW4X32_MVFG_PUSH_BYTES 64u

#define IW4X32_MVFG_OUTPUT_FORMAT VK_FORMAT_R8G8B8A8_UNORM
#define IW4X32_MVFG_WORK_FORMAT VK_FORMAT_R16G16B16A16_SFLOAT

// The shader's pass numbers.
enum iw4x32_mvfg_pass
{
  IW4X32_MVFG_CLEAR = 0,
  IW4X32_MVFG_PREP = 1,
  IW4X32_MVFG_KEYS = 2,
  IW4X32_MVFG_SCATTER = 3,
  IW4X32_MVFG_DOWN = 4,
  IW4X32_MVFG_UP = 5,
  IW4X32_MVFG_RESOLVE = 6,
};

// The shader's flags. The rules (NOGAP..NOFRINGE) are on unless the caller turns them off, as LARP_MVFG_OFF does.
#define IW4X32_MVFG_F_DEPTH_INVERTED 1u
#define IW4X32_MVFG_F_HDR 2u
#define IW4X32_MVFG_F_SHOW_B 4u
#define IW4X32_MVFG_F_NOGAP 8u
#define IW4X32_MVFG_F_NOEDGE 16u
#define IW4X32_MVFG_F_NOSHADE 32u
#define IW4X32_MVFG_F_NOCORE 64u
#define IW4X32_MVFG_F_NOBOTH 128u
#define IW4X32_MVFG_F_MVFLIP 256u
#define IW4X32_MVFG_F_NOCLARITY 512u
#define IW4X32_MVFG_F_NOFRINGE 0x80000000u
#define IW4X32_MVFG_RULES                                                                                          \
  (IW4X32_MVFG_F_NOGAP | IW4X32_MVFG_F_NOEDGE | IW4X32_MVFG_F_NOSHADE | IW4X32_MVFG_F_NOCORE | IW4X32_MVFG_F_NOBOTH |  \
   IW4X32_MVFG_F_MVFLIP | IW4X32_MVFG_F_NOCLARITY | IW4X32_MVFG_F_NOFRINGE)

// The push block (MvfgPush in the shader), 64 bytes.
struct iw4x32_mvfg_push
{
  uint32_t rsz[2];
  uint32_t rszA[2];
  uint32_t osz[2];
  float vscale[2];
  float vscaleA[2];
  float t;
  uint32_t level;
  uint32_t flags;
  float nearp;
  float farp;
  uint32_t pad0;
};

struct iw4x32_mvfg_vk_device
{
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
};

// One rendered frame as the generator reads it: the picture at output size, its depth and motion vectors at render
// size (renderW x renderH in use, at most the size given to init), and the scale that makes its vectors render pixels.
struct iw4x32_mvfg_side
{
  VkImageView picture;
  VkImageView depth;   // a sampled view whose .x is the depth (a depth image's DEPTH aspect, or a colour copy)
  VkImageView vectors; // .xy
  unsigned int renderW, renderH;
  float vectorScale[2];
};

// Per record: the planes, the depth convention, and whether there is a frame before at all.
struct iw4x32_mvfg_params
{
  float nearPlane, farPlane;
  int depthInverted; // 1: depth is 1 at the near plane (reversed Z)
  int noHistory;     // 1: first frame or a cut - every generated frame is B (the slot's A may be B's own views)
  uint32_t rulesOff; // IW4X32_MVFG_F_NO* bits (and MVFLIP): larp's LARP_MVFG_OFF, for comparing
};

struct iw4x32_mvfg_vk_fn
{
  PFN_vkGetPhysicalDeviceFormatProperties GetPhysicalDeviceFormatProperties;
  PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties;
  PFN_vkCreateShaderModule CreateShaderModule;
  PFN_vkDestroyShaderModule DestroyShaderModule;
  PFN_vkCreateSampler CreateSampler;
  PFN_vkDestroySampler DestroySampler;
  PFN_vkCreateDescriptorSetLayout CreateDescriptorSetLayout;
  PFN_vkDestroyDescriptorSetLayout DestroyDescriptorSetLayout;
  PFN_vkCreatePipelineLayout CreatePipelineLayout;
  PFN_vkDestroyPipelineLayout DestroyPipelineLayout;
  PFN_vkCreateComputePipelines CreateComputePipelines;
  PFN_vkDestroyPipeline DestroyPipeline;
  PFN_vkCreateDescriptorPool CreateDescriptorPool;
  PFN_vkDestroyDescriptorPool DestroyDescriptorPool;
  PFN_vkAllocateDescriptorSets AllocateDescriptorSets;
  PFN_vkUpdateDescriptorSets UpdateDescriptorSets;
  PFN_vkCreateImage CreateImage;
  PFN_vkDestroyImage DestroyImage;
  PFN_vkGetImageMemoryRequirements GetImageMemoryRequirements;
  PFN_vkCreateBuffer CreateBuffer;
  PFN_vkDestroyBuffer DestroyBuffer;
  PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
  PFN_vkBindBufferMemory BindBufferMemory;
  PFN_vkAllocateMemory AllocateMemory;
  PFN_vkFreeMemory FreeMemory;
  PFN_vkBindImageMemory BindImageMemory;
  PFN_vkCreateImageView CreateImageView;
  PFN_vkDestroyImageView DestroyImageView;
  PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
  PFN_vkCmdBindPipeline CmdBindPipeline;
  PFN_vkCmdBindDescriptorSets CmdBindDescriptorSets;
  PFN_vkCmdPushConstants CmdPushConstants;
  PFN_vkCmdDispatch CmdDispatch;
};

struct iw4x32_mvfg_work
{
  VkImage image;
  VkDeviceMemory memory;
  VkImageView view;
  unsigned int w, h;
};

struct iw4x32_mvfg_vk
{
  struct iw4x32_mvfg_vk_device dev;
  struct iw4x32_mvfg_vk_fn fn;

  VkSampler sampler; // linear, clamp-to-edge
  VkDescriptorSetLayout setLayout[3]; // 0: frames + state, 1: a pyramid pair, 2: an output
  VkPipelineLayout layout;
  VkPipeline pipeline[IW4X32_MVFG_PASSES];
  VkDescriptorPool pool;
  VkDescriptorSet inputs[IW4X32_MVFG_SLOTS];
  VkDescriptorSet pairs[IW4X32_MVFG_LEVELS]; // pairs[l]: level l (fine) and l + 1 (coarse)
  VkDescriptorSet outputs[IW4X32_MVFG_MOST];

  struct iw4x32_mvfg_work dilated; // B's motion dilated by nearest depth
  struct iw4x32_mvfg_work level[IW4X32_MVFG_LEVELS + 1];
  VkBuffer keys; // one uint a render pixel: the scatter's winners
  VkDeviceMemory keysMemory;

  unsigned int outW, outH;       // the pictures' size
  unsigned int renderW, renderH; // the most render size the work images hold
  struct iw4x32_mvfg_side a[IW4X32_MVFG_SLOTS], b[IW4X32_MVFG_SLOTS];
  int slotReady[IW4X32_MVFG_SLOTS];
  int outputReady[IW4X32_MVFG_MOST];
  int fresh; // the work images have not left UNDEFINED yet
  int ready;
  unsigned int generated; // frames generated since init
};

// Build the pipelines and the work images for pictures of outW x outH and render sizes up to renderW x renderH.
int iw4x32_mvfg_vk_init(struct iw4x32_mvfg_vk* mvfg, const struct iw4x32_mvfg_vk_device* dev, unsigned int outW,
                        unsigned int outH, unsigned int renderW, unsigned int renderH, char* err, size_t errSize);

// Write slot `slot` (0..SLOTS-1): A is the frame before, B the frame just rendered. Not while a record that used the
// slot is still pending.
int iw4x32_mvfg_vk_inputs(struct iw4x32_mvfg_vk* mvfg, unsigned int slot, const struct iw4x32_mvfg_side* a,
                          const struct iw4x32_mvfg_side* b, char* err, size_t errSize);

// Point output `index` (0..MOST-1) at a view of IW4X32_MVFG_OUTPUT_FORMAT made with STORAGE usage.
int iw4x32_mvfg_vk_output(struct iw4x32_mvfg_vk* mvfg, unsigned int index, VkImageView view, char* err,
                          size_t errSize);

// Record `count` generated frames (1..MOST) between slot `slot`'s A and B into outputs 0..count-1, at even steps:
// output k is time (k + 1) / (count + 1). Returns 0 (records nothing) when a slot or output is not written.
int iw4x32_mvfg_vk_record(struct iw4x32_mvfg_vk* mvfg, VkCommandBuffer cmd, unsigned int slot, unsigned int count,
                          const struct iw4x32_mvfg_params* params);

// The push block record() would use for generated frame k of `count` (for checks; no GPU involved).
void iw4x32_mvfg_vk_push(const struct iw4x32_mvfg_vk* mvfg, unsigned int slot, unsigned int k, unsigned int count,
                         const struct iw4x32_mvfg_params* params, struct iw4x32_mvfg_push* out);

// Release everything the generator created (safe twice, safe after a failed init).
void iw4x32_mvfg_vk_close(struct iw4x32_mvfg_vk* mvfg);

#ifdef __cplusplus
}
#endif

#endif
