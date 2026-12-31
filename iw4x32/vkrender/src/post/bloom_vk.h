#ifndef IW4X32_BLOOM_VK_H
#define IW4X32_BLOOM_VK_H
// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap, the two effects that need
// the finished 3D picture before the HUD is drawn.
//
//   bloom    frame -> soft-knee threshold -> 5-level mip chain down -> 9-tap tent back up, with
//            per-level weights that shrink what travels further up: the chain adds the bright
//            parts' light and cannot blow the frame out just by existing (each level's weight is
//            1/(1+level), normalised over the five; see kIW4X32_BloomWeightRaw)
//   tonemap  frame + bloom*intensity -> the selected curve: 0 stock/gamma (identity), 1 ACES
//            (Narkowicz' rational fit), 2 AgX (the fit curve's toe and shoulder in log2 exposure)
//
// Both run at scene_done - the 3D picture is finished, the HUD is not drawn yet - and write the
// result back over the frame's colour, so the HUD on top stays crisp. The caller owns the frame's
// colour image and copies the module's `out` back over it; the module records every barrier of its
// own images. Inputs are SHADER_READ_ONLY_OPTIMAL; `out` is left in GENERAL.
//
// With r_bloomQuality 0 and r_tonemap 0 nothing here runs at all (the caller does not call), which
// is the stock path: one frame costs exactly what it cost before this module existed.

#include <stddef.h>
#include <stdint.h>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

// The mip chain's depth: 5 levels, the first at half the frame, the last at 1/32 of it. The TASK
// names five; lighting_math.h's BLOOM_MIPS (6) is the paused p2 line's own count and is left alone.
#define IW4X32_BLOOM_LEVELS 5

// The set's bindings: 0..2 sampled, 3 storage - the scenefx module's shape with one spare sampled
// slot, so every pass names the same four and every one of them is written.
#define IW4X32_BLOOM_BINDINGS 4

// One level's weight in the chain: 1/(1+level), the shape lighting_math.h's BloomWeights carry.
// Normalised over the 5 levels the sum is 1/(1+0)+...+1/(1+4) = 137/60, and each weight is that
// level's share of it. The up passes compound: an up adds the level below at ITS share, so a
// level's light reaches the top multiplied by the weights between - 1, w1, w1*w2, ... - and the
// top accumulation holds under 1.26 times the bright pass's light, however many levels there are.
static const float kIW4X32_BloomWeightRaw[IW4X32_BLOOM_LEVELS] = { 1.0f, 0.5f, 0.33333334f, 0.25f, 0.2f };

struct iw4x32_bloom_device
{
  PFN_vkGetInstanceProcAddr gipa;
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
};

struct iw4x32_bloom_image
{
  VkImage image;
  VkDeviceMemory memory;
  VkImageView view;
  unsigned int w, h;
};

struct iw4x32_bloom_fn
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

enum
{
  IW4X32_BLOOM_PREFILTER,
  IW4X32_BLOOM_DOWN,
  IW4X32_BLOOM_UP,
  IW4X32_BLOOM_TONEMAP_GAMMA,
  IW4X32_BLOOM_TONEMAP_ACES,
  IW4X32_BLOOM_TONEMAP_AGX,
  IW4X32_BLOOM_PASSES
};

// The descriptor sets, one per USE (a pipeline serves several): set 0 prefilter, sets 1..4 the
// downs (level k into k+1), sets 5..8 the ups (level k+1 back into k), sets 9..11 the tonemap's
// three variants. IW4X32_BLOOM_LEVELS - 1 downs and the same number of ups between them.
#define IW4X32_BLOOM_SETS (1 + (IW4X32_BLOOM_LEVELS - 1) * 2 + 3)
#define IW4X32_BLOOM_SET_DOWN(k) (1 + (k))
#define IW4X32_BLOOM_SET_UP(k) (1 + (IW4X32_BLOOM_LEVELS - 1) + (k))
#define IW4X32_BLOOM_SET_TONEMAP(mode) (1 + (IW4X32_BLOOM_LEVELS - 1) * 2 + (mode))

// The module's own constants: the knee's centre and width in the frame's units, the composite's
// intensity (1.0 = the chain's own energy, the weights are normalised), and the pre-curve exposure
// for the two curves that scale before they roll off. The caller builds the policy from these; no
// player-facing dvar touches them (r_bloomQuality picks the chain, r_tonemap the curve).
#define IW4X32_BLOOM_THRESHOLD 0.8f
#define IW4X32_BLOOM_KNEE 0.4f
#define IW4X32_BLOOM_INTENSITY 1.0f
#define IW4X32_BLOOM_EXPOSURE 1.0f

// What the frame is asked to do. quality/tonemap are the dvars' values (r_bloomQuality, r_tonemap);
// the rest are the chain's constants, set once by the module's own defaults and never by a player.
struct iw4x32_bloom_policy
{
  int quality;     // 0: stock bloom (nothing runs); 1: the threshold chain
  int tonemap;     // 0: stock/gamma, 1: ACES, 2: AgX
  float threshold; // the soft knee's centre, in the frame's own 0..1 units
  float knee;      // the knee's width, in the same units
  float intensity; // the chain's light at the composite (1.0 = the chain's own energy)
  float exposure;  // the pre-curve exposure for ACES/AgX (1.0 = none)
};

struct iw4x32_bloom
{
  struct iw4x32_bloom_device dev;
  struct iw4x32_bloom_fn fn;
  VkSampler sampler;              // linear, clamp to edge
  VkDescriptorSetLayout setLayout; // 0..2 sampled, 3 storage (IW4X32_BLOOM_BINDINGS)
  VkPipelineLayout layout;
  VkPipeline pipe[IW4X32_BLOOM_PASSES];
  VkDescriptorPool pool;
  VkDescriptorSet set[IW4X32_BLOOM_SETS]; // one per use: prefilter, downs, ups, tonemaps
  struct iw4x32_bloom_image mips[IW4X32_BLOOM_LEVELS]; // half the frame and below, R16G16B16A16: the LIGHT chain
  struct iw4x32_bloom_image acc[IW4X32_BLOOM_LEVELS - 1]; // the ACCUMULATION chain: level k's light plus everything below it spread up. Beside the light chain, never inside it - an image read and written in the same dispatch is undefined, so the up passes write here and read the level below from here too
  struct iw4x32_bloom_image out;                       // full frame, R8G8B8A8: the composite
  int ready;
};

int iw4x32_bloom_init(struct iw4x32_bloom* fx, const struct iw4x32_bloom_device* dev, char* err, size_t errSize);

// The mips and `out`, and the sets pointed at them. The queue must be idle; `color` is the frame's
// colour (any size: the mips follow it, halving and clamping at 1 texel).
int iw4x32_bloom_size(struct iw4x32_bloom* fx, VkImageView color, unsigned int w, unsigned int h, char* err,
                      size_t errSize);

// The whole chain plus the composite, in one call: color must be SHADER_READ_ONLY_OPTIMAL, the mips
// are the module's own, and `out` ends in GENERAL holding frame + bloom through the tonemap. The
// caller copies `out` back over the frame and leaves it SHADER_READ_ONLY_OPTIMAL.
int iw4x32_bloom_run(struct iw4x32_bloom* fx, VkCommandBuffer cmd, VkImageView color,
                     const struct iw4x32_bloom_policy* policy);

// The chain's weight for one level, normalised over IW4X32_BLOOM_LEVELS (1.0f's share of 137/60's
// family): the same number the upsample's push constant carries. Exposed for the checks.
float iw4x32_bloom_weight(int level);

void iw4x32_bloom_drop(struct iw4x32_bloom* fx); // the images; the queue must be idle
void iw4x32_bloom_close(struct iw4x32_bloom* fx);

#ifdef __cplusplus
}
#endif

#endif
