#ifndef IW4X32_VK_PRESENT_FRAMEGEN_H
#define IW4X32_VK_PRESENT_FRAMEGEN_H
// IW4x-32: vk_present_framegen - the MVFG frame generator sitting in the x64 present path.
//
// mvfg_vk.h builds the seven compute passes and says what a frame PAIR has to look like for them to
// run; this file is the renderer half of that contract, on the device the game really draws with.
//
// One frame, with r_framegen mvfg on (the calls, in the engine's own order):
//
//   BeginScene      vk_target_begin -> vk_framegen_begin: this frame's latches start closed
//   SetViewport     a view smaller than the target is the scaled 3D scene (r_scaleViewport); the
//                   first full-size view after it is the UI boundary. vk_target_viewport - holding
//                   its lock, its render pass open - ends the pass, calls
//                   vk_framegen_capture_record() (the scene's picture and depth copied into this
//                   frame's slot, in the frame's command stream between the last 3D draw and the
//                   first UI draw) and begins the pass again. The HUD cannot be inside the captured
//                   scene because the copy is taken where the HUD has not been drawn yet; the UI
//                   the window shows rides the presented copies of BOTH frame kinds, rendered and
//                   generated, because it is drawn into the shown target after generation rather
//                   than being part of what the generator interpolates (task item 5).
//   Present         vk_d3d9_note_present ->
//                     vk_framegen_pre_submit()  pair bookkeeping, the engine clock; no GPU work
//                     vk_target_submit()        the engine's frame, submitted AND waited (frame N
//                                               is complete from this line on)
//                     vk_framegen_show()        record the generated frame into the output, submit
//                                               it, wait it, blit it onto the swap-chain image and
//                                               present it, then wait the even-pacing half
//                                               interval so the rendered frame that follows lands
//                                               half a frame later on the timeline
//                     the rendered frame's own blit + present, exactly as it always ran
//
// A generated frame is therefore recorded only after the rendered frame that fed it is complete,
// and shown before that rendered frame goes up - the pair (N-1, N) produces the generated frame
// that sits BETWEEN them on the timeline, so "between" on the timeline and "not before N is
// complete" are both satisfied by the same order. Pacing is the same half-interval the shipped
// ratio promises (iw4x32_framegen_per_render: 2), bounded so a stalling engine never stalls the
// window.
//
// Cut detection: captures are stamped with the engine's frame count. A pair is only used when its
// two captures landed on consecutive engine frames; a gap (the 3D view hidden by a map load, a
// killcam or a spectator switch, the menu between rounds, a vid_restart's own rebuild of this
// ring) means the next pair is marked noHistory - mvfg's show-b case, the generated frame is B
// as-is. A cut that hides nothing from the window for even one frame is invisible to this file by
// construction, and the comment at the cut check says so rather than pretending otherwise.
//
// The vectors: the engine's own 3D pixels, captured at the scale origin (its top-left at texel
// 0,0), ARE the previous frame's motion vectors for the static world - a point that moved right by
// k pixels carries what was at it yesterday k pixels to the left, red-minus-1 per pixel, which is
// the larp convention (vector A(p + m(p)) = B(p), m in render pixels) with vectorScale (255, 255).
// Moving objects read wrong in it, and mvfg's own occlusion/gap rules treat a wrong vector as a
// hole to heal rather than a smear - the safe direction. When the renderer gains a real velocity
// output it replaces the motion binding of the slot and nothing else here changes.
//
// What is NOT here: the pipelines (mvfg_vk.c), the r_framegen setting (SceneUpscale.cpp -> the
// iw4x32_framegen_* table in upscale.c), and any Vulkan object created when r_framegen is off:
// every entry point starts at vk_framegen_enabled() or the ring's own existence.
//

#include "win32.h" // IW4x-32: same folder, like every other header here - ../win32.h is a path that
                   // does not exist and cost the last build three C1083s (2026-12-16).

#include <vulkan/vulkan.h>

// ---- the setting, across the C/C++ seam ----

// The component that reads r_framegen (SceneUpscale::SyncFrameGenScene) says which generator the player
// asked for; the renderer never reads a dvar. `want` is 1 for mvfg, 0 for off.
void vk_framegen_set_enabled(int want);
int vk_framegen_enabled(void);

// 1 when this file has what the generator's slot model needs: two of each scene target, the
// vector binding, the output. vk_framegen_why() names what is missing when it is 0.
// SceneUpscale::SyncFrameGenScene feeds iw4x32_framegen_scene() from here, so the player's status line
// says what the renderer actually has.
int vk_framegen_pair_ready(void);
const char* vk_framegen_why(void);

// ---- the frame, in the engine's order ----

// vk_d3d9: the target for an extent opened (CreateDevice / Reset). Builds or rebuilds the pair for
// that size (the rebuild is vid_restart's own cut). 1 = the pair stands for this extent. With
// r_framegen off it creates NOTHING - it only records the extent, so turning the setting on later
// (vk_framegen_set_enabled) can build the pair at once, on an extent the engine has already shown.
int vk_framegen_scene_open(u32 width, u32 height, char* why, size_t whySize);

// vk_target: a frame's render pass began, with the target's submits counter as the frame line.
// The first BeginScene after a Present resets this frame's latches; further scenes in the SAME
// frame do not, because a capture recorded for the current frame must survive them.
void vk_framegen_begin(u32 submits);

// vk_target: a depth Clear happened; z is the engine's own far value (1.0 standard, 0.0 reversed).
void vk_framegen_clear_z(float z);

// vk_target (its lock held, its render pass OPEN): is this viewport the UI boundary?
// A view smaller than the target remembers this frame's scaled 3D scene; the first full-size view
// after one answers 1, and the caller then ends its pass, calls vk_framegen_capture_record(), and
// begins the pass again.
int vk_framegen_viewport_is_boundary(u32 w, u32 h);

// vk_target (its lock held, its pass ENDED, its command buffer OPEN): record this frame's scene
// capture into its slot. 1 = captured (the frame is now a candidate B of a pair).
int vk_framegen_capture_record(void* cmd);

// vk_d3d9: at Present, BEFORE the frame's command buffer is submitted. Pair bookkeeping and the
// engine clock only - nothing is recorded yet. 1 = a generated frame is wanted for this present
// (a fresh, consecutive pair exists); the show path must call vk_framegen_show() after the
// rendered frame's submit-and-wait and before the rendered frame's own show.
int vk_framegen_pre_submit(void);

// vkwin_frame: between the rendered frame's acquire and the rendered frame's own blit+present.
// When `wanted` (pre_submit's answer, surfaced by vk_framegen_show_wanted()) is 1: record the
// generated frame of the pair, submit and wait it, blit it onto the ACQUIRED image the caller
// hands over (a second swap-chain image this present took for the purpose - the swap chain and
// its image list belong to vkwin_frame.c), present it on genIndex, and wait the remaining pacing
// half so the rendered frame that goes up next sits half a rendered interval after it. Any
// refusal returns 0 and the caller shows the rendered frame unchanged - the window is never held
// hostage to the generator.
int vk_framegen_show(int wanted, VkImage genDst, u32 extentW, u32 extentH, VkQueue queue,
                     VkSwapchainKHR swap, unsigned int genIndex);

// pre_submit's answer, still standing (the show path asks; vk_framegen_show consumes it).
int vk_framegen_show_wanted(void);

// One clause for the run's status line: what the generator did, or what the pair is waiting for.
void vk_framegen_line(char* out, size_t outSize);

#endif // IW4X32_VK_PRESENT_FRAMEGEN_H
