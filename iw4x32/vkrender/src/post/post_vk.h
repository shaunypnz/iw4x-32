#ifndef IW4X32_POST_VK_H
#define IW4X32_POST_VK_H
// IW4x-32: the Vulkan half of the phase-g pass: the offscreen target, the two pipelines and the frame.
//
//
// This is the renderer-foundation shape of GRAPHICS.md g2 ("one resolve into our own texture, one
// full-screen pass, then present"): the frame is drawn into an image THIS pass owns, and exactly one
// full-screen pass resolves it into the swapchain image with the effects applied. r_post 0 skips the
// resolve and the pass counts it by not counting a resolve at all.
//
// It rides the direct Vulkan backend's objects (its device, queue, swapchain, command pool, staging
// buffer and fences) rather than making a second set: one device, one queue, one set of semaphores, so
// the counters a check reads cannot disagree with the frame that was presented.
//
// Not here: depth, MSAA, more than one resolve target, or the game's own frames. The game still renders
// through DXVK-native; nothing in this file touches that path, and nothing may report this pass as the
// game's image being changed (tests/live_local.sh is the half that talks about the live game).

#include "../backend/vk_backend.h"
#include "post.h"

#define IW4X32_POST_MAX_TARGETS VK_BACKEND_MAX_IMAGES // one framebuffer per swapchain image
// the pattern's vertices: one ground quad plus up to IW4X32_POST_MAX_CELLS flat cells, 6 per rectangle
#define IW4X32_POST_VERTEX_COUNT (6u * (1u + IW4X32_POST_MAX_RAMPS + IW4X32_POST_MAX_CELLS))
#define IW4X32_POST_VERTEX_FLOATS 11u // pos.xy, the two colours, and the rectangle's marker
// the pattern pipeline's push block, in floats: checkerEven, checkerOdd, cellPx, imageSize, rampRect,
// rampFrom, rampTo - the same order the GLSL block declares them in
#define IW4X32_POST_PATTERN_PUSH_FLOATS 24u

struct iw4x32_post_vk
{
  struct vk_backend* vk; // borrowed: the backend owns the device this runs on

  // the image the frame is drawn into before the resolve reads it
  VkImage image;
  VkDeviceMemory imageMemory;
  VkImageView view;
  VkSampler sampler;
  VkDescriptorSetLayout dsLayout;
  VkDescriptorPool dsPool;
  VkDescriptorSet ds;

  VkRenderPass patternPass;
  VkPipelineLayout patternLayout;
  VkPipeline patternPipeline;
  VkFramebuffer patternFramebuffer;
  VkBuffer vertices;
  VkDeviceMemory verticesMemory;
  VkDeviceSize verticesSize;

  VkRenderPass postPass;
  VkPipelineLayout postLayout;
  VkPipeline postPipeline;
  VkFramebuffer postFramebuffers[IW4X32_POST_MAX_TARGETS];

  unsigned int width, height;
  unsigned int vertexCount; // the pattern's vertices, as built
  int ready;
};

// Build the pass's objects on a backend that already has a device and a swapchain. `pattern` is the
// frame's geometry and colours (its cells become the vertex buffer; its checker size becomes a push
// constant, so the shader and the C table cannot drift apart). On failure everything built so far is
// released and `err` names the step.
int iw4x32_post_vk_init(struct iw4x32_post_vk* post, struct vk_backend* vk,
                        const struct iw4x32_post_pattern* pattern, char* err, size_t errSize);

// One frame: draw the pattern, then resolve it - with exactly the effects the plan says run - into the
// swapchain image, present it, and (on the last frame) copy the presented image back so the caller can
// capture and measure the pixels rather than the numbers this file printed. `stats` counts what ran.
int iw4x32_post_vk_frame(struct iw4x32_post_vk* post, const struct iw4x32_gfx_settings* settings,
                         const struct iw4x32_gfx_plan* plan, const struct iw4x32_post_pattern* pattern,
                         unsigned int frame, unsigned int frames, struct iw4x32_post_stats* stats,
                         int copyBack, char* err, size_t errSize);

// Tear the pass's objects down (safe twice, safe after a partial init). The backend's own objects stay
// its business - see vk_backend_close.
void iw4x32_post_vk_close(struct iw4x32_post_vk* post);

#endif
