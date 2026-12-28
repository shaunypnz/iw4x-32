#ifndef IW4X32_VK_TARGET_H
#define IW4X32_VK_TARGET_H
// IW4x-32: vk_target - the draw target of our own IDirect3DDevice9 (phase 5.1d).
//
// 5.1a put a device object in the engine's slots, 5.1b put its textures and buffers on the loader's
// Vulkan device, 5.1c kept its draw state and built the VkPipeline every combination resolves to.
// None of it had anything to draw INTO: no VkImage, no render pass instance, no command buffer, no
// present. This file is that layer, on the SAME logical device and queue the resources and pipelines
// live on (objects of two devices cannot be combined), against the SAME render pass 5.1c built its
// pipelines against (a pipeline is only drawable in the pass it was created for).
//
// What the engine's slots become:
//
//   BeginScene        acquire the frame's command buffer and begin the render pass
//   Clear             vkCmdClearAttachments (a pass that began with LOAD: the engine's clear is the
//                     first thing that touches the image, exactly as in D3D9)
//   SetViewport /
//   SetScissorRect    the dynamic state, defaulted to the whole extent (D3D9's own default, and the
//                     run's census says the engine never calls either one)
//   Draw*Primitive    bind the pipeline, the streams, the index buffer, the sampler descriptors and
//                     the constant blocks, then vkCmdDraw / vkCmdDrawIndexed
//   EndScene          end the pass, end the command buffer
//   Present           submit it and wait: the box's desktop is not what the gates read, and a frame
//                     that has not been submitted has no pixels anywhere to compare
//
// The way back out to the host: the DLL's shot channel asks for the frame with
// GetRenderTargetData / GetFrontBufferData / StretchRect into a SYSTEMMEM surface, so this layer can
// copy the render target out of the image (image -> staging buffer -> host) and the device answers
// those three calls with the bytes that copy produced. That is also how the frame gates measure what
// OUR device drew - they read those bytes, not the display.
//
// A target of 0x0 or of an extent the device refuses is refused out loud (vk_target_why), and every
// draw that finds no target is counted, so "nothing was drawn" is always a number in the run and
// never an absent line.
//

#include "../win32.h"

// IW4x-32 step 2: VkFormat and VkImage in the two declarations at the bottom - the header asks for
// vulkan.h itself, the same door vk_res.h uses (win32.h first, so the platform define is in before
// the first read), because a source may reach these types through THIS header alone.
#include <vulkan/vulkan.h>

// D3DCLEAR_TARGET / _ZBUFFER / _STENCIL (d3d9types.h), what Clear's Flags word holds.
#define VK_TARGET_CLEAR_TARGET 1u
#define VK_TARGET_CLEAR_ZBUFFER 2u
#define VK_TARGET_CLEAR_STENCIL 4u

// The layer's own numbers, printed by vk_target_report and read by a probe.
struct vk_target_counts
{
  u32 opens;        // targets built (one per CreateDevice / Reset extent)
  u32 resizes;      // of those, at an extent that changed
  u32 openRefused;  // extents refused, each with a `vkdev target refuse ...` line
  u32 begins;       // BeginScene calls that got a pass
  u32 ends;         // EndScene calls that closed one
  u32 clears;       // clears recorded
  u32 clearsZ;      // of those, the Clear named D3DCLEAR_ZBUFFER (the depth is cleared by the engine)
  u32 draws;        // draw calls met
  u32 drawsDrawn;   // of those, recorded into the pass
  u32 drawsRefused; // of those, refused - the reason is counted per kind below
  u32 noTarget;     // draws with no target at all
  u32 noPipeline;   // draws whose state has no pipeline (the pipeline layer names why)
  u32 noBuffers;    // draws whose streams or index buffer have no VkBuffer
  u32 noSlots;      // draws with no set / constant slot left in the frame's pool
  u32 verts;        // vertices + indices submitted
  u32 submits;      // command buffer submissions (Present and every read-back)
  u32 badSubmits;   // a submission the device did not answer VK_SUCCESS to
  u32 readbacks;    // image -> host copies
  u32 readbackBytes;
  u32 readbackEmpty;   // a copy that answered the marker in every byte: nothing came back
  u32 upStaged;     // the UP variants' host bytes staged into a device buffer
  u32 upBytes;
  u32 samplers;     // VkSamplers made from the engine's sampler states
  u32 sets;         // descriptor sets written
  u32 missingTex;   // bound textures with no VkImage (a white placeholder is drawn, and said)
  u32 badCommands;  // a recorded command the device refused
};
void vk_target_counts(struct vk_target_counts* out);

// IW4x-32: the engine's occlusion queries (the sun's glare asks one).
u32 vk_target_occ_new(void);
void vk_target_occ_free(u32 id);
void vk_target_occ_issue(u32 id, int begin);
u32 vk_target_occ_pixels(u32 id);

// The target for an extent CreateDevice / Reset named. Idempotent: the same extent keeps the target
// it has; a new extent rebuilds it. 1 = ready, 0 with `why` naming the refusal.
int vk_target_open(u32 width, u32 height, char* why, size_t whySize);
int vk_target_ready(void);
const char* vk_target_why(void);
int vk_target_device_lost(void); // IW4x-32: the driver reset the card; nothing can be drawn any more
u32 vk_target_width(void);
u32 vk_target_height(void);

// The frame. Each answers 1 when it recorded something; a refusal prints its reason once and counts.
int vk_target_begin(char* why, size_t whySize);
// IW4x-32: the engine's render targets. MAIN is this layer's own colour / depth image (the frame the
// window gets), SURFACE a level of one of the engine's images, NONE no attachment.
#define VK_TARGET_MAIN 0
#define VK_TARGET_SURFACE 1
#define VK_TARGET_NONE 2
struct vk_res_slot;
void vk_target_bind(int depth, int kind, struct vk_res_slot* slot, u32 level, u32 layer);
void vk_target_unbind(const struct vk_res_slot* slot);
int vk_target_finish(char* why, size_t whySize);
// Rectangles are left, top, right, bottom; NULL is the whole level. 0 = not copied.
int vk_target_stretch(struct vk_res_slot* src, u32 srcLevel, u32 srcLayer, const int* srcRect,
                      struct vk_res_slot* dst, u32 dstLevel, u32 dstLayer, const int* dstRect, int linear);
int vk_target_clear(u32 flags, u32 color, float z, u32 stencil, const int* rects, u32 rectCount,
                    char* why, size_t whySize);
void vk_target_viewport(float x, float y, float w, float h, float zNear, float zFar);
void vk_target_scissor(long left, long top, long right, long bottom); // D3D9's RECT corners
int vk_target_end(char* why, size_t whySize);

// Submit the open command buffer (closing the pass first when the engine has not). Present calls it,
// and so does a read-back.
int vk_target_submit(char* why, size_t whySize);
struct vk_res_slot;
// IW4x-32: a write over bytes an already recorded draw reads: 1 = recorded in its place among them.
int vk_target_buffer_write(struct vk_res_slot* slot, u32 offset, u32 len, const void* bits);

// IW4x-32 step 2: the frame out to the window. src/vkwin_frame.c owns the swap chain on the game's
// HWND; these two are how the drawn frame gets onto one of its images: the colour the window must
// match, and the one scaled copy, submitted and waited for (the image comes back in PRESENT_SRC_KHR).
VkFormat vk_target_color_format(void);
// IW4x-32: neither submit is waited for any more. `*done` is the semaphore the present of image
// `index` has to wait on (VK_NULL_HANDLE when the device made none: then the copy WAS waited for).
int vk_target_blit_to(VkImage dst, u32 index, u32 dstW, u32 dstH, VkSemaphore* done, char* why,
                      size_t whySize);
// IW4x-32: FSR 1 on that copy. The policy answers 1 and AMD's constants when a frame of inW x inH is to be
// enlarged to outW x outH with FSR 1; without it (or when the pass cannot be built) the copy is linear.
struct iw4x32_fsr1_con;
typedef int (*vk_target_fsr1_policy)(struct iw4x32_fsr1_con* con, unsigned int inW, unsigned int inH,
                                     unsigned int outW, unsigned int outH);
void vk_target_set_fsr1_policy(vk_target_fsr1_policy policy);
unsigned int vk_target_fsr1_frames(void); // frames FSR 1 has enlarged since the start
// IW4x-32: SMAA and the HDR output (post/scenefx_vk.h). The settings may come from any thread. scene_done is the
// render thread's word that the 3D picture is finished and the HUD comes next: SMAA runs there, and HDR keeps
// that picture so it can tell the world from the HUD.
void vk_target_scene_settings(int smaa, int hdr, float paperNits, float peakNits);
void vk_target_scene_done(void);
// IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap (post/bloom_vk.h). The two
// dvars' values (r_bloomQuality, r_tonemap), pushed when either changes; at 0/0 scene_done runs
// nothing. May come from any thread.
void vk_target_set_postfx_policy(int quality, int tonemap);
unsigned int vk_target_postfx_frames(void); // frames graded since the start
// IW4x-32: bullet wounds on the bodies (post/wounds_vk.h), painted at scene_done. The list may come from any thread and
// holds until the next one; an empty one costs nothing. wounds() answers 0 once the device has refused the pass.
struct iw4x32_wound;
void vk_target_set_wounds(const struct iw4x32_wound* list, unsigned int count, const float* eye);
int vk_target_wounds(unsigned int* drawn, unsigned int* frames);
// Why not: pictures with a list, those whose view no draw told, draws looked at, the nearest of them to the eye.
void vk_target_wounds_why(unsigned int* asked, unsigned int* unseen, unsigned int* looked, float* nearest);
int vk_target_hdr_wanted(void);        // asked for, and the passes for it have not been refused
void vk_target_hdr_space(int space);   // what the window's swap chain takes: 0 SDR, 1 HDR10 (PQ), 2 scRGB
float vk_target_hdr_peak(void);
void vk_target_scene_counts(unsigned int* smaa, unsigned int* hdr, int* space); // frames since the start
// IW4x-32: where the render thread's time goes, for the IW4X32_VK_COST line. Totals since the start.
struct vk_target_cost
{
  u64 waitUs;   // waiting for the GPU to give a frame slot back
  u64 drawUs;   // recording draws
  u32 frames;   // presents
  u32 srgbTurns; // passes begun because the engine turned the sRGB write on or off
  u32 splits;   // frames that outgrew a slot and went on in the next one
  u32 setsMade; // descriptor sets written; the other draws reused one
};
void vk_target_cost(struct vk_target_cost* out);
u64 vk_target_now_us(void);

// IW4x-32 framegen: the attachment objects themselves, for the scene capture in
// src/vk_present_framegen.c (VK_NULL_HANDLE / 0 until a target is open). The capture blits out of
// these at the UI boundary and puts them back in their attachment layouts before the next draw.
VkImage vk_target_color_image(void);
VkImage vk_target_depth_image(void);
VkFormat vk_target_depth_format(void);

// The render target's bytes out to the host. `dst` gets min(dstBytes, w*h*4) bytes in B8G8R8A8 order
// - which is what D3D9's A8R8G8B8 looks like in memory - and `*got` counts them.
int vk_target_pixels(void* dst, u32 dstBytes, u32* got, char* why, size_t whySize);
// IW4x-32: the finished picture at the window's size, w*h*4 bytes, scaled as a presented frame is
int vk_target_window_pixels(void* dst, u32 w, u32 h, char* why, size_t whySize);

// A draw. `b` is the state resolved by vk_draw_resolve (the pipeline AND its bindings); the geometry
// arguments are the D3D9 draw's own. The UP variants first hand their host bytes to
// vk_target_stage_up, which puts them in a device buffer and re-points the bind record at it.
struct vk_draw_bind;
int vk_target_draw(const struct vk_draw_bind* b, int indexed, u32 baseVertex, u32 startIndex,
                   u32 primCount, char* why, size_t whySize);
int vk_target_stage_up(const void* verts, u32 vertBytes, const void* indices, u32 indexCount,
                       u32 d3d9IndexFormat, struct vk_draw_bind* b, char* why, size_t whySize);

// One "vkdev target ..." line: the extent, what it made, and the counters above.
void vk_target_report(void);

#endif // IW4X32_VK_TARGET_H
