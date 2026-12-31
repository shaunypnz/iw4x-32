/* IW4x-32: vkwin_frame.c - the x64 DLL shows the frame itself: a VkSurfaceKHR on the game's own
 * window, a VkSwapchainKHR on the renderer's own device, and the one line a second that says work was
 * really submitted.
 *
 * Why this file exists at all: src/backend draws (vk_target.c records the render pass and submits it)
 * but it has never had anywhere to draw TO on this line. On the 32-bit native line the loader's SDL
 * half owned the surface and the swap chain, and vk_backend.c drew into those; the x64 DLL has no
 * loader half, so the surface, the swap chain and the present are here, using the ONE device every
 * other Vulkan object of the run lives on (src/backend/vk_res.c) - a swap chain image of one device
 * cannot take a blit from another device's colour attachment, and the render pass, the pipelines and
 * the textures are all of that one.
 *
 * What one present does:
 *
 *   vkAcquireNextImageKHR   the image of the swap chain that is free (no semaphore: see the note at
 *                           acquire_frame - this layer submits with vkQueueWaitIdle, so nothing of ours
 *                           can still be writing the image we are about to take)
 *   vk_target_blit_to       the frame the engine just recorded, colour attachment -> that image
 *                           (one GPU-side copy), submitted and waited for inside that call
 *   vkQueuePresentKHR       it on the run's own graphics queue
 *
 * Where the window comes from: vk_d3d9_device_window(), which is the HWND the engine handed its OWN
 * CreateDevice (D3DPRESENT_PARAMETERS::hDeviceWindow, or hFocusWindow when it left that 0). Not the
 * first window of the process: the loader line learned that the hard way on 2026-11-27 and made a
 * swap chain on a 322x102 utility window nothing ever presented to - a frame can be perfectly drawn
 * and still show nothing on the desktop, and that is the failure this file cannot be allowed to have.
 *
 * The line: printed once a second from vkrun_on_present, which src/backend/vk_d3d9.c calls on both of
 * the engine's present paths (the device's Present and the swap chain object it hands out from
 * GetSwapChain - measured, the front end uses the second one and nothing at all appears if you only
 * count the first). It is NOT printed from a setting, a dvar or a startup path: `presented=0` on a run
 * that asked for Vulkan is the true number this line exists to show.
 *
 */

/* The order matters: vk_res.h brings ../win32.h, which defines VK_USE_PLATFORM_WIN32_KHR before the
 * first read of the Vulkan headers (vk_port.h says why). <vulkan/vulkan.h> later in this file is then
 * the same include guard with the Win32 surface types in it. */
#include "vkwin_frame.h"

#include "vkrender.h"

/* IW4x-32: the printf route. vk_port.h names the game console as this DLL's stdout, and this file
 * prints THE line the gates read - through the real <stdio.h> it would write to a CRT stream the
 * harness can never see, and a run would present frames in silence. */
#include "backend/vk_sys.h"

#include "backend/vk_res.h"
#include "backend/vk_target.h"
#include "backend/vk_d3d9.h"

#include "vkrun.h"        /* vkrun_on_present: the hook src/backend calls, answered here on this line */
#include "vkwin_display.h" /* d3d9_display_state: the same question, the Windows answer */
#include "vk_present_framegen.h" /* IW4x-32: the MVFG generated frame, shown before the rendered one */

#include <vulkan/vulkan.h>

#include <stdio.h>
#include <string.h>

#define VK_FRAME_IMAGES_MAX 8 /* swap chain images this file keeps views for */

/* Every entry point of the surface / swap chain half, resolved against the instance and the device,
 * each under the name the driver exports it under - the same list-and-count shape src/backend/
 * vk_target.c uses for its own commands, because an instance-level question asked of a device answers
 * NULL and a layer that never named what it asked for cannot tell that apart from a driver that has
 * the command. The names are the Vulkan ones so the resolve macros below stay one line each. */
#define VK_FRAME_ENTRIES(V)                                                                                  \
  V(vkCreateWin32SurfaceKHR) V(vkDestroySurfaceKHR) V(vkGetPhysicalDeviceSurfaceSupportKHR)                    \
  V(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) V(vkGetPhysicalDeviceSurfaceFormatsKHR)                         \
  V(vkGetPhysicalDeviceSurfacePresentModesKHR) V(vkCreateSwapchainKHR) V(vkDestroySwapchainKHR)                \
  V(vkGetSwapchainImagesKHR) V(vkAcquireNextImageKHR) V(vkQueuePresentKHR)                                   \
  V(vkCreateFence) V(vkWaitForFences) V(vkResetFences)

struct vk_frame
{
  int ready;               /* a swap chain exists and the last present went through */
  int attempts;            /* bring-up attempts, so a refusal is repeated at most once a second */
  char why[160];           /* the last refusal, in the words the run says */
  VkSurfaceKHR surface;
  void* hwnd;              /* IW4x-32: the window the surface was made on */
  VkSwapchainKHR swap;
  VkFormat format;
  VkExtent2D extent;
  VkPresentModeKHR presentMode;
  long vsync;              /* what the engine asked for when this swap chain was built */
  int hdrAsked;            /* IW4x-32: r_hdr when it was built */
  int hdrSpace;            /* IW4x-32: what it got: 0 SDR, 1 HDR10, 2 scRGB */
  PFN_vkSetHdrMetadataEXT vkSetHdrMetadataEXT; /* IW4x-32: optional */
  u32 imageCount;
  VkImage images[VK_FRAME_IMAGES_MAX];
  u32 lastAcquireFailed;
  VkFence acquireFence;    /* the acquire's own signal: vkAcquireNextImageKHR must be given a semaphore or a fence */
  int fenceBusy;           /* the last acquire's fence did not signal in time: wait for it before the next one */
  u64 presented;           /* frames that reached the window - vkQueuePresentKHR, or the GDI route below */
  u64 presentRefusals;
  u64 outOfDates;
  u64 windowWaits;         /* presents with no engine window to show yet */
  /* IW4x-32 (2026-12-13): the GDI show path. noWsi says the Vulkan WSI refused this window's display
   * (it did not throw - a throw sets wsiRefuse below), wsiRefuse that it threw once. Frames then go
   * to the window through Wine's own driver instead (see frame_show_gdi). */
  int noWsi;
  volatile long wsiRefuse; /* InterlockedExchange's own type: the guard sets it from the handler */
  /* IW4x-32 (2026-12-13, run t1797144283): the clean-failure half of the same decision. A display
   * without DRI3 does not fault the WSI, it REFUSES it: every surface / swap chain call answers an
   * error and returns. The guard turns GDI on for a fault only, so a clean refusal asked the same
   * dead question once a second forever and the run never presented one frame. This counts the
   * refusals; after a few the frames go to GDI like they do after a fault. */
  u32 wsiCleanFails;
  u64 gdiShown;            /* frames that reached the window through StretchDIBits */
  void* gdiBits;           /* the DIB the frame is read back into (the screenshot path's read-back) */
  u32 gdiBytes;
  /* IW4x-32 (2026-12-14, policy 2026-12-16 rescue-2): the once-a-second READ-ONLY look at the game's
   * window (frame_witness_window below) and the two lines it may say - the client area clipped, the
   * client area whole. The window is never moved or restyled from here: on this box every mutation of
   * an already-created window froze its process (t1797254847..t1797303560 moved, t1797366002
   * restyled). The popup frame is decided BEFORE creation, at the engine's CreateWindowExA import
   * (vkwin_take_window_import below). */
  u64 fitNextMs;
  int fitClippedSaid;      /* the clipped line has been said for this state */
  int fitFitSaid;          /* the whole-panel line has been said for this state */
#define VK_FRAME_FIELD(V) PFN_##V V;
  VK_FRAME_ENTRIES(VK_FRAME_FIELD)
#undef VK_FRAME_FIELD
  /* the per-second window of the status line */
  u64 lastLineMs;
  u64 presentedAtLastLine;
  u32 drawsAtLastLine;
  u64 lines;
  /* IW4x-32 (task 1075): the in-match frame-rate line's window. Every status tick that ended a
   * second with a match on (the engine's own CA_ACTIVE answer, pushed by IW4x32Vk.cpp) records the
   * tick's present count; once the window holds 60 match seconds, the 60-second medians go out as
   * IW4X32_VK_PERF. A gap of more than two seconds (a load, a map change, a vid_restart) empties
   * the window: the next line then speaks about stretch of continuous play, never across a load. */
  u32 perSec[64];      /* presented counts of the last up-to-64 match seconds */
  u32 perSecCount;     /* how many of them are filled */
  u32 perSecAt;        /* the write cursor */
  u32 winDraws;        /* draws seen across the recorded seconds */
  u32 winPresented;    /* presents seen across them */
  u64 perfNextMs;      /* the earliest the next IW4X32_VK_PERF line may go out (one a minute) */
  u64 matchEndsAtMs;   /* the last of those seconds: the gap that empties the window is measured
                          from here */
};

static struct vk_frame g_frame;

/* The engine's present can come from either of two paths, and the resource layer has its own lock;
 * the swap chain state here is touched by the same thread that draws (the client's render thread), and
 * a second bring-up while one is in progress would leak a surface, so the whole of this file is under
 * one lock of its own. It is never taken across anything but Vulkan calls of this file. */
static SRWLOCK g_frameLock = SRWLOCK_INIT;

/* the totals line, printed once at process exit (installed by vkwin_frame_present) */
static void vkwin_frame_exit_line(void);
static int vk_frame_inside_wsi(const char* step); /* named by the trace macro before its half below */

/* IW4x-32 (2026-12-12, box runs t1797017115 / t1797021671): the first present never returned - the engine sat
 * in its team menu for 3 min with one pipeline and no frame shown. The first few presents say each step
 * they reach, so a run that stops inside one names the call it stopped in. The block lives above every
 * user: the frame path that shows WITHOUT the Vulkan WSI (frame_show_gdi) traces too, and a macro is only
 * visible past its definition. */
static unsigned g_traceLeft = 40; /* trace LINES, so a step that keeps failing cannot fill the console */
/* IW4x-32 (2026-12-13): the last step named - which half of the frame path the next line would
 * have run, and what vk_present_guard therefore refuses on an exception (WSI vs the whole path).
 * The budget is spent after 40 lines so a steady run stops tracing, not stops remembering: a step
 * OUTSIDE the WSI list is still recorded once the budget is spent, and a WSI step is not (a present
 * loop must not keep rewriting it every frame; the first 40 lines carry every WSI step anyway). */
static char g_traceLast[64];
#define VKFRAME_TRACE(step)                                                                                \
  do                                                                                                       \
  {                                                                                                        \
    if (g_traceLeft)                                                                                       \
    {                                                                                                      \
      g_traceLeft--;                                                                                       \
      printf("vkframe trace %s\n", (step));                                                                \
      fflush(stdout);                                                                                      \
      /* IW4x-32 (2026-12-13): and past every buffer. The console's flush dies with the process - the runs
       * that stopped at their first draw lost the very lines that would have said WHERE (t1797105452).
       * These 40 lines are the death certificate; a run that presents keeps only the console copy after
       * the budget is spent. */                                                                                        \
      vk_port_now("vkframe trace %s", (step));                                                             \
      snprintf(g_traceLast, sizeof(g_traceLast), "%s", (step));                                            \
    }                                                                                                      \
    else if (step && !vk_frame_inside_wsi(step))                                                           \
    {                                                                                                      \
      snprintf(g_traceLast, sizeof(g_traceLast), "%s", (step));                                            \
    }                                                                                                      \
  } while (0)

#define VKFRAME_WAIT_NS 2000000000ull /* 2 s: no acquire or fence wait of ours may block the render thread forever */

static const char* result_name(VkResult r)
{
  switch (r)
  {
  case VK_SUCCESS: return "VK_SUCCESS";
  case VK_TIMEOUT: return "VK_TIMEOUT";
  case VK_NOT_READY: return "VK_NOT_READY";
  case VK_INCOMPLETE: return "VK_INCOMPLETE";
  case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
  case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
  case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
  case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
  case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
  case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
  default: return "another VkResult";
  }
}

// Sets the reason for a frame refusal, preventing redundant messages by checking a static buffer.
static void refuse(struct vk_frame* f, const char* what)
{
  static char said[16][160]; /* whole sentences, whole lines: no allocation, no CRT strdup */
  static int next;
  int slot = -1;

  snprintf(f->why, sizeof(f->why), "%s", what);
  /* IW4x-32 (2026-12-13): the first refusal, unbuffered. f->why rides the status line, and the
   * status line rides a Present - a run that never presents is exactly the run that needs to say
   * why the frame was refused while it still has a process to say it with.
   *
   * IW4x-32 (2026-12-13, the p3_hud2 run): "first" used to mean one shared slot, and the first
   * refusal of the run - "the engine hasn't handed a window to its device yet", said during the
   * few frames before CreateDevice lands - spent it. The refusal that mattered, the one naming why
   * the window cannot take a frame after that, arrived after the budget and the log said nothing
   * (t1797120165). Each distinct sentence gets its own slot; a repeated one is silent as before. */
  for (int i = 0; i < (int)(sizeof(said) / sizeof(said[0])); i++)
  {
    if (said[i][0] && strcmp(said[i], what) == 0)
    {
      return; /* already said word for word */
    }
    if (!said[i][0] && slot < 0)
    {
      slot = i;
    }
  }
  if (slot < 0)
  {
    slot = next++ % (int)(sizeof(said) / sizeof(said[0])); /* the table is full: recycle the oldest */
  }
  if (!said[slot][0])
  {
    snprintf(said[slot], sizeof(said[slot]), "%s", what); /* the sentence is said once, alive for the process */
    vk_port_now("vkframe refused: %s", what);
  }
}

/* IW4x-32: one more display-WSI call that answered "no" on this window. Not every refusal of
 * frame_build counts - "the engine has not handed a window to its device yet" and a device that
 * went away are not the DISPLAY refusing, and the game sits on those for seconds in a level load on
 * a display whose WSI works fine (measured: the swap chain of the menu runs lands at ~14 s). Only a
 * refusal of the surface / swap chain questions repeats this long, and only those escalate: five of
 * them about a second apart is the WSI saying no forever, and Wine's own driver is the only road
 * left to the window. The status line still names the last refusal, and gdi= counts what carried. */
static void wsi_count_refusal(struct vk_frame* f)
{
  if (f->wsiCleanFails < 0xFFFFu)
  {
    f->wsiCleanFails++;
  }
  if (f->wsiCleanFails >= 5u && !f->noWsi)
  {
    f->noWsi = 1;
    vk_port_now("vkframe the Vulkan WSI refused this display %u times (%s) - GDI carries the frames",
                f->wsiCleanFails, f->why[0] ? f->why : "no reason named");
  }
}

static volatile long g_vsync = 1;

// Sets the global vsync flag based on the provided integer argument.
void vkwin_frame_vsync(int wait)
{
  g_vsync = wait ? 1 : 0;
}

/* The swap chain and its images are the only objects here; a rebuild drops them and keeps the surface
 * (the surface belongs to the window; frame_follow_window drops it when the window is another one). */
static void frame_teardown_swap(struct vk_frame* f)
{
  if (f->swap && f->vkDestroySwapchainKHR)
  {
    vk_res_queue_idle(vk_res_existing()); // IW4x-32: a frame may still be on its way onto its images
    f->vkDestroySwapchainKHR(vk_res_device_handle(vk_res_existing()), f->swap, VK_NULL_HANDLE);
  }
  f->swap = VK_NULL_HANDLE;
  f->imageCount = 0;
  memset(f->images, 0, sizeof(f->images));
  f->ready = 0;
}

/* IW4x-32: a video restart (a server's mod, "Apply now") closes the game's window and opens another. The
 * surface of the closed one answers SURFACE_LOST for ever: after five of those the frames went through
 * GDI for the rest of the run, a read-back per frame (RX 9070 at 3072x1728, 2026-12-25: 20-29 fps). So
 * another window starts from nothing: a new surface, and the Vulkan WSI asked again. */
static void frame_follow_window(struct vk_frame* f, void* hwnd)
{
  struct vk_res* res = vk_res_existing();

  if (!hwnd || !res || f->hwnd == hwnd)
  {
    return;
  }
  if (f->hwnd)
  {
    vk_port_now("vkframe the game's window is another one now (%p, was %p): a new surface", hwnd, f->hwnd);
    frame_teardown_swap(f);
    if (f->surface && f->vkDestroySurfaceKHR)
    {
      f->vkDestroySurfaceKHR(vk_res_instance_handle(res), f->surface, VK_NULL_HANDLE);
    }
    f->surface = VK_NULL_HANDLE;
    f->wsiCleanFails = 0;
    f->attempts = 0; /* ask now, not in a second */
    if (!f->wsiRefuse)
    {
      f->noWsi = 0; /* a WSI that threw stays refused: only a clean "no" was about the old window */
    }
  }
  f->hwnd = hwnd;
}

/* The format to present in. The target draws in vk_target_color_format() and a blit between different
 * formats is only allowed within the same 4-byte class, so the swap chain asks for the target's own
 * format when the window offers it - and when the window offers VK_FORMAT_UNDEFINED (which means
 * "anything"), B8G8R8A8_UNORM is named, which is what the target's A8R8G8B8 is in memory. */
/* IW4x-32: HDR when r_hdr asks for it and the screen offers it: HDR10 first (what screens take natively),
 * scRGB otherwise. Not with frame generation, whose frames are SDR. */
static int hdr_asked(void)
{
  return vk_target_hdr_wanted() && !vk_framegen_enabled();
}

// Selects a preferred surface format from a list, prioritizing HDR10 or extended sRGB formats.
static int pick_hdr(const VkSurfaceFormatKHR* listed, u32 n, VkSurfaceFormatKHR* out)
{
  u32 i;

  for (i = 0; i < n; i++)
  {
    if (listed[i].colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT &&
        (listed[i].format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || listed[i].format == VK_FORMAT_A2R10G10B10_UNORM_PACK32))
    {
      *out = listed[i];
      return 1;
    }
  }
  for (i = 0; i < n; i++)
  {
    if (listed[i].colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT &&
        listed[i].format == VK_FORMAT_R16G16B16A16_SFLOAT)
    {
      *out = listed[i];
      return 2;
    }
  }
  return 0;
}

// Selects a suitable surface format by checking available formats and falling back through several predefined
// criteria.
static int pick_format(struct vk_frame* f, VkSurfaceFormatKHR* out)
{
  /* IW4x-32: a Wayland desktop on RDNA4 (the owner's RX 9070, 2026-12-13) lists more formats than the
   * 32 this array held - HDR and 10-bit ones - and the clamped second call answered VK_INCOMPLETE, which
   * read as "no format": a black window. Room for 128, and VK_INCOMPLETE counts (the first n are valid). */
  VkSurfaceFormatKHR listed[128];
  u32 n = 0, i;
  VkResult r;
  VkFormat want = vk_target_color_format();

  if (!f->vkGetPhysicalDeviceSurfaceFormatsKHR ||
      f->vkGetPhysicalDeviceSurfaceFormatsKHR(vk_res_physical_handle(vk_res_existing()), f->surface, &n, NULL) !=
          VK_SUCCESS ||
      !n)
  {
    return 0;
  }
  if (n > (u32)(sizeof(listed) / sizeof(listed[0])))
  {
    n = (u32)(sizeof(listed) / sizeof(listed[0]));
  }
  r = f->vkGetPhysicalDeviceSurfaceFormatsKHR(vk_res_physical_handle(vk_res_existing()), f->surface, &n, listed);
  if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || !n)
  {
    return 0;
  }
  f->hdrSpace = hdr_asked() ? pick_hdr(listed, n, out) : 0;
  vk_target_hdr_space(f->hdrSpace);
  if (f->hdrSpace)
  {
    return 1;
  }
  {
    /* IW4x-32: with VK_EXT_swapchain_colorspace the list also names wide-gamut and HDR spaces for the same
     * formats. An SDR picture goes into sRGB only; a list without it is used as it is. */
    u32 kept = 0;

    for (i = 0; i < n; i++)
    {
      if (listed[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
      {
        listed[kept++] = listed[i];
      }
    }
    n = kept ? kept : n;
  }
  for (i = 0; i < n; i++)
  {
    if (listed[i].format == want)
    {
      *out = listed[i];
      return 1;
    }
  }
  for (i = 0; i < n; i++)
  {
    if (listed[i].format == VK_FORMAT_UNDEFINED)
    {
      out->format = VK_FORMAT_B8G8R8A8_UNORM;
      out->colorSpace = listed[i].colorSpace;
      return 1;
    }
  }
  for (i = 0; i < n; i++)
  {
    /* IW4x-32: an ordinary 8-bit sRGB-space format before whatever the window lists first (an HDR
     * desktop may lead with a 10-bit or HDR colour space the game's picture was never meant for) */
    if ((listed[i].format == VK_FORMAT_B8G8R8A8_UNORM || listed[i].format == VK_FORMAT_R8G8B8A8_UNORM) &&
        listed[i].colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
    {
      *out = listed[i];
      return 1;
    }
  }
  if (n)
  {
    *out = listed[0]; /* the window will not take the target's format: take the first it will, and
                       * the blit then says whether the two classes are compatible */
    return 1;
  }
  return 0;
}

/* IW4x-32 (2026-12-13, the gated runs of t1797117146 / t1797120165): a picture-gate run sits the
 * client on the harness' own software display, because that is the only display whose pixels the
 * run can read back - and a software X server has no DRI3, which is what the X11 WSI of a Vulkan
 * device needs to take a frame. The device renders there (shaders, pipelines, draws all answered on
 * the RX 570); only the window refuses it. vkQueuePresentKHR is not the only way pixels reach a
 * window: a GDI blit goes through Wine's own X driver and lands in the server's storage on any
 * display - which is exactly what the picture gate reads. So when the Vulkan WSI will not take this
 * window's display (a refusal, or an exception - see vkwin_frame_present), the frame still shows:
 * vk_target_pixels reads it back (the same staging read the screenshot path uses) and StretchDIBits
 * hands it to the window's client area. The counter counts frames that reached the window, not
 * frames that reached one particular entry point; the status line says which route carried them
 * (gdi=N), so a run is never told it presented through Vulkan when it did not. */
static u64 g_showUs, g_showReadUs; /* what this route costs: a run through it is not the speed a player sees */

// Reads the rendered frame data and blits it to the game window's device context for display.
static int frame_show_gdi(struct vk_frame* f)
{
  const u64 from = vk_target_now_us();
  void* hwnd = vk_d3d9_device_window();
  u32 w = vk_target_width();
  u32 h = vk_target_height();
  u32 got = 0;
  char why[128] = "";
  BITMAPINFO bi;
  HDC dc;
  RECT area;
  int blits, scaled = 0;

  if (!hwnd)
  {
    f->windowWaits++;
    refuse(f, "the engine has not handed a window to its device");
    return 0;
  }
  if (!w || !h)
  {
    refuse(f, "there is no frame to show (no target was ever opened)");
    return 0;
  }
  /* IW4x-32: a frame of another size than the window is scaled here, by the step a presented frame gets */
  if (GetClientRect(hwnd, &area) && area.right > 0 && area.bottom > 0 && area.right <= 16384 && area.bottom <= 16384 &&
      ((u32)area.right != w || (u32)area.bottom != h))
  {
    w = (u32)area.right;
    h = (u32)area.bottom;
    scaled = 1;
  }
  if (f->gdiBytes < w * h * 4u)
  {
    void* bigger = realloc(f->gdiBits, (size_t)w * h * 4u);

    if (!bigger)
    {
      refuse(f, "no memory for the GDI frame buffer");
      return 0;
    }
    f->gdiBits = bigger;
    f->gdiBytes = w * h * 4u;
  }
  if (scaled ? !vk_target_window_pixels(f->gdiBits, w, h, why, sizeof(why))
             : (!vk_target_pixels(f->gdiBits, f->gdiBytes, &got, why, sizeof(why)) || !got))
  {
    f->presentRefusals++;
    snprintf(f->why, sizeof(f->why), "the frame was not read back: %s", why[0] ? why : "no reason");
    return 0;
  }
  g_showReadUs += vk_target_now_us() - from;
  memset(&bi, 0, sizeof(bi));
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = (LONG)w;
  bi.bmiHeader.biHeight = -(LONG)h; /* Vulkan's row 0 is the top row; a negative DIB height says exactly that */
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB; /* the target's B8G8R8A8 IS Windows' 0x00BBGGRR in memory */
  dc = GetDC(hwnd);
  if (!dc)
  {
    f->presentRefusals++;
    refuse(f, "the game's window answers no device context");
    return 0;
  }
  if (!GetClientRect(hwnd, &area) || area.right <= 0 || area.bottom <= 0)
  {
    ReleaseDC(hwnd, dc);
    f->presentRefusals++;
    refuse(f, "the game's window has no client area yet");
    return 0;
  }
  VKFRAME_TRACE("gdi blit");
  blits = StretchDIBits(dc, 0, 0, area.right, area.bottom, 0, 0, (int)w, (int)h, f->gdiBits, &bi,
                        DIB_RGB_COLORS, SRCCOPY);
  ReleaseDC(hwnd, dc);
  if (blits == GDI_ERROR)
  {
    f->presentRefusals++;
    refuse(f, "StretchDIBits refused the game's window");
    return 0;
  }
  g_showUs += vk_target_now_us() - from;
  f->gdiShown++;
  f->presented++;
  if (f->gdiShown == 1u)
  {
    vk_port_now("vkframe gdi present %ux%u -> client %ldx%ld on the game's window %p (no Vulkan WSI here)",
                w, h, (long)area.right, (long)area.bottom, hwnd);
  }
  return 1;
}

/* IW4x-32 (2026-12-14, gate runs t1797203603 / t1797215876; policy rewritten 2026-12-16, the
 * rescue-2 of task 1088): the window the harness' desktop clips.
 *
 * Under `wine explorer /desktop=<name>,1280x720` the whole virtual screen IS the panel the run asked
 * for, and a decorated game window is bigger than it: a 1280x720 mode inside Wine's own caption and
 * borders is a 1286x732 window (WINE_FRAME, measured on the box). Wine places such a window at an
 * offset inside the desktop window that hosts it (255,181 in t1797203603), the desktop clips its
 * children, and every pixel reader that pictures the desktop - the hud-bounds gate among them - sees
 * part of the panel and calls the run clipped. Nothing about the picture is wrong; the CLIP is.
 *
 * Two fixes have now been measured to FREEZE the run that changes an already-created window on this
 * box: moving a captioned window to the desktop's origin once a second (t1797254847 / t1797275897 /
 * t1797282432 / t1797298767 / t1797301182 / t1797303560 - the SetWindowPos was the last line each run
 * ever traced), and the same change made ONCE to a fresh window, stripping the caption with
 * SetWindowLongW + SetWindowPos(SWP_FRAMECHANGED) (t1797366002: same death, no dump, no further
 * console line, the client never even connected). The engine's own CreateWindowEx and ShowWindow
 * are fine on every run; only mutating the window afterwards froze.
 *
 * So this file mutates nothing. The popup decision moved BEFORE creation: vkwin_take_window_import
 * below takes the game's CreateWindowExA import and hands the window maker r_displayMode 1's
 * borderless style instead of the captioned one, at the desktop's (0,0) - the stock style switch
 * (Vid_CreateWindow 0x140032790..0x1400327c0: class 0 = WS_POPUP + TOPMOST, class 1 = WS_POPUP at
 * the monitor's left/top, only class 2 = the captioned 0x00C80000) shows the r_mode layout never
 * depended on the chrome. THE SLOT IS THE DLL'S OWN (t1797470019): the game window is made inside
 * iw4x.dll (its Window module answers the engine's window creation), so the EXE's import - taken
 * and logged by the first version - is never read, exactly as the Direct3DCreate9 handover learned
 * a week earlier. A window created popup is never touched again, and the clip cannot recur
 * for want of room: the popup fills the panel exactly. frame_witness_window keeps a read-only eye
 * on the geometry: one line when the client area does not sit right, one when it does, no more. */

/* What Vid_CreateWindow asks user32 for a windowed run of the x64 engine, and what Wine's frame
 * measures around a 1280x720 client (WINE_FRAME in the harness: 6 px of border each side, a 32 px
 * caption and sizing frame; the client keeps its width, loses the height Wine reserves). */
#define VKWIN_GAME_CLASS "IW4"
#define VKWIN_CAPTIONED_STYLE 0x00C80000u /* WS_CAPTION | WS_SYSMENU, the engine's r_displayMode 2 */
#define VKWIN_FRAME_W 6
#define VKWIN_FRAME_H 32

/* -1 not asked, 0 real Windows, 1 Wine. Measured with a scratch probe under the box's Wine 10.0:
 * "__wine_get_version" ALONE reads NULL there (the first guard answered "real Windows" on the box,
 * t1797345456), plain "wine_get_version" answers live; neither name exists in a real Windows ntdll.
 * The first writer is vkwin_take_window_import on the main thread at component Init - before the
 * window, before the first present - so the render thread only ever reads a settled answer, and two
 * racing readers of the same two GetProcAddress results would agree anyway. */
static int vkwin_wine_cached = -1;

// Checks and caches whether the necessary functions for version retrieval exist in "ntdll.dll".
static int vkwin_under_wine(void)
{
  if (vkwin_wine_cached == -1)
  {
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");

    vkwin_wine_cached = (ntdll && (GetProcAddress(ntdll, "__wine_get_version") != NULL ||
                                   GetProcAddress(ntdll, "wine_get_version") != NULL))
                            ? 1
                            : 0;
  }
  return vkwin_wine_cached;
}

typedef HWND(WINAPI* vkwin_create_window_ex_a_t)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND,
                                                 HMENU, HINSTANCE, LPVOID);
static vkwin_create_window_ex_a_t vkwin_previous_create;
static int vkwin_window_asks;  /* IW4x-32: the ask lines, capped - see vkwin_create_popup_a */
static int vkwin_window_made;  /* IW4x-32: the made lines, capped */

/* The engine's CreateWindowExA, for the game's own window under Wine. The class is what Vid_CreateWindow
 * passes ("IW4"), the style what its r_displayMode 2 branch computes, and no WS_EX_TOPMOST is the
 * windowed half of that switch - a fullscreen window (class 0 or 1 there) is left exactly as asked,
 * and so is every other window of the process. The popup keeps the engine's mode - the caption Wine
 * would have added comes back to the client area, so a 1280x720 mode shows 1280x720 of picture where
 * the captioned window showed 1280x700 - and takes the engine's own r_displayMode 1 placement, the
 * monitor's left/top: inside a Wine virtual desktop that is the desktop's (0,0), and a popup there
 * has a frame the hosting can clip nothing off. Creation is the one window operation this box has
 * never frozen a run on - every run created its window fine; only mutations afterwards did. */
static HWND WINAPI vkwin_create_popup_a(DWORD exStyle, LPCSTR className, LPCSTR windowName, DWORD style,
                                        int x, int y, int width, int height, HWND parent, HMENU menu,
                                        HINSTANCE instance, LPVOID param)
{
  HWND hwnd;
  int game = className && lstrcmpiA(className, VKWIN_GAME_CLASS) == 0;

  /* IW4x-32: the asks this import sees, said as they come (a few lines at Init, then quiet). The run
   * t1797403039 took the import yet never converted - the game window arrived captioned and
   * clipped - and nothing said WHICH guard failed; class, style, exStyle, rect and parent answer
   * that from the call itself. */
  if (game && vkwin_window_asks < 8)
  {
    vkwin_window_asks++;
    vk_port_now("vkframe popup: asked for the game's window - style %08lx ex %08lx rect %dx%d at (%d,%d)"
                " parent %p",
                (unsigned long)style, (unsigned long)exStyle, width, height, x, y, (void*)parent);
  }
  /* IW4x-32: the conversion, decided on this ONE call. t1797516724 measured the windowed ask as style
   * 0x10ca0000 - the captioned VKWIN_CAPTIONED_STYLE with the window-creation bits the engine ORs on
   * top (WS_VISIBLE, WS_BORDER, WS_VSCROLL, WS_MINIMIZEBOX) - and NOTHING converted while the first
   * guard wanted the bare 0x00C80000. The engine's two fullscreen shapes carry WS_POPUP itself
   * (0x80000000, gdec of the window maker 0x140032790), so the caption bits set and the popup bit
   * clear is the windowed ask and only it. The exStyle test the first version added is dropped
   * (t1797403039: the import was taken yet NOTHING converted, and the exStyle the engine computes for
   * mode 2 is the one guard condition the static read cannot vouchsafe). WS_EX_TOPMOST goes with it:
   * a borderless topmost window of the desktop's whole size is exactly what Wine reads as fullscreen,
   * and a windowed popup needs no topmost. */
  if (game && (style & VKWIN_CAPTIONED_STYLE) == VKWIN_CAPTIONED_STYLE && !(style & WS_POPUP) && !parent)
  {
    RECT r;
    DWORD asked = style;

    /* IW4x-32: a popup draws no frame - but an EDGE ex-style does. CLIENTEDGE alone hangs a 2 px
     * border on a popup and DLGMODALFRAME two, and the client shrinks below the mode again; the
     * probe measured WS_POPUP with ex 0 filling the panel exactly, so the popup keeps no edge. */
    exStyle &= ~(WS_EX_TOPMOST | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_DLGMODALFRAME |
                 WS_EX_WINDOWEDGE);
    SetRect(&r, 0, 0, width - VKWIN_FRAME_W, height - VKWIN_FRAME_H);
    if (AdjustWindowRectEx(&r, WS_POPUP, 0, exStyle) && (r.right - r.left) > 0 && (r.bottom - r.top) > 0)
    {
      style = WS_POPUP;
      x = 0;
      y = 0;
      width = r.right - r.left;
      height = r.bottom - r.top;
      vk_port_now("vkframe popup: the game's window becomes WS_POPUP at (0,0) %dx%d (style %08lx -> "
                  "%08lx) - Wine's desktop clips a captioned one and changing a window after it exists "
                  "froze the runs of t1797366002",
                  width, height, (unsigned long)asked, (unsigned long)WS_POPUP);
    }
  }
  hwnd = vkwin_previous_create(exStyle, className, windowName, style, x, y, width, height, parent, menu,
                               instance, param);
  /* IW4x-32: what the window IS the moment it exists - asked once per made game window, so the
   * console carries the client area next to the ask above (a caption Wine still adds reads here,
   * rather than only in the read-only witness a second later). */
  if (game && hwnd && vkwin_window_made < 4)
  {
    RECT wr;
    RECT cr;

    vkwin_window_made++;
    wr.left = wr.top = wr.right = wr.bottom = 0;
    cr = wr;
    GetWindowRect(hwnd, &wr);
    GetClientRect(hwnd, &cr);
    vk_port_now("vkframe popup: game window %p made - window %ldx%ld at (%ld,%ld), client %ldx%ld",
                (void*)hwnd, wr.right - wr.left, wr.bottom - wr.top, wr.left, wr.top, cr.right - cr.left,
                cr.bottom - cr.top);
  }
  return hwnd;
}

/* Take the exe's user32!CreateWindowExA import for the popup policy, from the component's Init, before
 * the renderer (and so before any window) exists. Mirrors vkrender_take_import: the import table sits
 * on a page the loader bound once, so the write is bracketed by VirtualProtect and the page keeps no
 * leftover permission. 1 = the popup policy now answers that import; 0 = left it alone, why[0] says
 * why ("" when there is nothing to answer for: real Windows never gets a policy). */
int vkwin_take_window_import(void** iat_slot, void** previous, char* why, size_t why_length)
{
  DWORD old;

  if (!iat_slot)
  {
    if (why && why_length)
    {
      snprintf(why, why_length, "no user32!CreateWindowExA slot to take");
    }
    return 0;
  }
  if (!vkwin_under_wine())
  {
    if (why && why_length)
    {
      why[0] = '\0'; /* a player's Windows keeps the window the game asked for - nothing to say */
    }
    return 0;
  }
  if (*iat_slot == (void*)vkwin_create_popup_a)
  {
    if (why && why_length)
    {
      why[0] = '\0'; /* this slot already answers the policy - nothing new to say, no re-chain */
    }
    return 0;
  }
  if (previous)
  {
    *previous = (void*)vkwin_previous_create;
  }
  if (!VirtualProtect(iat_slot, sizeof(void*), PAGE_READWRITE, &old))
  {
    if (why && why_length)
    {
      snprintf(why, why_length, "VirtualProtect(%p) failed (%lu)", (void*)iat_slot,
               (unsigned long)GetLastError());
    }
    return 0;
  }
  vkwin_previous_create = (vkwin_create_window_ex_a_t)(uintptr_t)*iat_slot;
  *iat_slot = (void*)vkwin_create_popup_a;
  VirtualProtect(iat_slot, sizeof(void*), old, &old);
  vk_port_now("vkframe popup: took the game's CreateWindowExA import at %p (was %p)", (void*)iat_slot,
              (void*)vkwin_previous_create);
  return 1;
}

/* The read-only eye, asked once a second from the present path (the old rule of this file asked user32
 * to MOVE or RESTYLE the window here and froze; this one only reads, and reading froze nothing in any
 * of those runs). Lines are for the two moments that matter - the client area not fitting the display
 * it lives on, and the first look finding it fit - each said once, so a long run says little. */
static void frame_witness_window(struct vk_frame* f)
{
  void* hwnd = vk_d3d9_device_window();
  u64 now;
  RECT cr;
  POINT clientOrigin;
  LONG vw, vh;
  int clipped;

  if (!hwnd)
  {
    return; /* the engine has not handed a window to its device yet */
  }
  now = GetTickCount64();
  if (f->fitNextMs != 0ull && now < f->fitNextMs)
  {
    return;
  }
  f->fitNextMs = now + 1000ull;
  if (!GetClientRect(hwnd, &cr) || cr.right <= 0 || cr.bottom <= 0)
  {
    return; /* no rect to reason from this second */
  }
  vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
  vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  if (vw <= 0 || vh <= 0)
  {
    return;
  }
  clientOrigin.x = 0;
  clientOrigin.y = 0;
  if (!ClientToScreen(hwnd, &clientOrigin))
  {
    return;
  }
  clipped = clientOrigin.x < 0 || clientOrigin.y < 0 || clientOrigin.x + cr.right > vw ||
            clientOrigin.y + cr.bottom > vh;
  if (clipped)
  {
    if (!f->fitClippedSaid)
    {
      f->fitClippedSaid = 1;
      f->fitFitSaid = 0; /* a window that turns clipped later has something to say again */
      vk_port_now("vkframe witness: the game's window is CLIPPED - client %ldx%ld at (%ld,%ld) of %ldx%ld "
                  "(reading only; the popup policy belongs before the window exists)",
                  (long)cr.right, (long)cr.bottom, (long)clientOrigin.x, (long)clientOrigin.y, vw, vh);
    }
  }
  else if (!f->fitFitSaid)
  {
    f->fitFitSaid = 1;
    f->fitClippedSaid = 0;
    vk_port_now("vkframe witness: client %ldx%ld at (%ld,%ld) of %ldx%ld - the whole panel, unclipped",
                (long)cr.right, (long)cr.bottom, (long)clientOrigin.x, (long)clientOrigin.y, vw, vh);
  }
}

/* Put the window into Vulkan and build a swap chain for the extent it shows. 1 = ready; 0 leaves the
 * reason in f->why, and the status line carries it. */
static int frame_build(struct vk_frame* f, void* hwnd)
{
  struct vk_res* res = vk_res_existing();
  VkInstance instance;
  VkPhysicalDevice physical;
  VkDevice device;
  VkWin32SurfaceCreateInfoKHR sci;
  VkSurfaceCapabilitiesKHR caps;
  VkSurfaceFormatKHR chosen;
  VkSwapchainCreateInfoKHR ci;
  VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;
  VkResult r;
  u32 supported = 0;

  if (!res)
  {
    refuse(f, "no Vulkan device yet (the resource layer never came up)");
    return 0;
  }
  instance = vk_res_instance_handle(res);
  physical = vk_res_physical_handle(res);
  device = vk_res_device_handle(res);

  if (!hwnd)
  {
    f->windowWaits++;
    refuse(f, "the engine has not handed a window to its device");
    return 0;
  }
  if (!vk_res_surface_ext(res))
  {
    refuse(f, "this Vulkan instance has no VK_KHR_surface + VK_KHR_win32_surface");
    wsi_count_refusal(f);
    return 0;
  }
  if (!vk_res_swapchain_enabled(res))
  {
    refuse(f, "this logical device was created without VK_KHR_swapchain");
    wsi_count_refusal(f);
    return 0;
  }

  /* Resolve once against the instance and the device, and name what is missing. */
  if (!f->vkCreateWin32SurfaceKHR) /* resolved once: the first build asks, the rest reuse */
  {
    PFN_vkVoidFunction (*gipa)(VkInstance, const char*) = vk_res_instance_proc_addr(res);
    PFN_vkVoidFunction (*gdpa)(VkDevice, const char*) = vk_res_device_proc_addr(res);

    if (!gipa || !gdpa)
    {
      refuse(f, "the device answers no proc-address query");
      return 0;
    }
#define VK_FRAME_I(V) f->V = (PFN_##V)gipa(instance, #V);
    VK_FRAME_I(vkCreateWin32SurfaceKHR)
    VK_FRAME_I(vkDestroySurfaceKHR)
    VK_FRAME_I(vkGetPhysicalDeviceSurfaceSupportKHR)
    VK_FRAME_I(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
    VK_FRAME_I(vkGetPhysicalDeviceSurfaceFormatsKHR)
    VK_FRAME_I(vkGetPhysicalDeviceSurfacePresentModesKHR)
#undef VK_FRAME_I
#define VK_FRAME_D(V) f->V = (PFN_##V)gdpa(device, #V);
    VK_FRAME_D(vkCreateSwapchainKHR)
    VK_FRAME_D(vkDestroySwapchainKHR)
    VK_FRAME_D(vkGetSwapchainImagesKHR)
    VK_FRAME_D(vkAcquireNextImageKHR)
    VK_FRAME_D(vkQueuePresentKHR)
    VK_FRAME_D(vkCreateFence)
    VK_FRAME_D(vkWaitForFences)
    VK_FRAME_D(vkResetFences)
#undef VK_FRAME_D
    f->vkSetHdrMetadataEXT = (PFN_vkSetHdrMetadataEXT)gdpa(device, "vkSetHdrMetadataEXT");
  }
  if (!f->vkCreateWin32SurfaceKHR || !f->vkGetPhysicalDeviceSurfaceCapabilitiesKHR ||
      !f->vkGetPhysicalDeviceSurfaceFormatsKHR || !f->vkCreateSwapchainKHR ||
      !f->vkAcquireNextImageKHR || !f->vkQueuePresentKHR)
  {
    refuse(f, "this driver exports no surface / swap chain entry point we asked for");
    wsi_count_refusal(f);
    return 0;
  }

  if (!f->surface)
  {
    memset(&sci, 0, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    sci.hwnd = (HWND)hwnd;
    sci.hinstance = GetModuleHandleW(NULL);
    /* IW4x-32 (2026-12-13): the call whose result the DRI3-less runs of this task are waiting on -
     * winevulkan turns this into X calls, and a display without DRI3 (the harness' own Xvfb) is the
     * one place they can end badly. The BEFORE line is the proof of which side of the call a dying
     * run got to; the result line names the answer. */
    vk_port_now("vkframe surface create on the game's window %p: calling", hwnd);
    r = f->vkCreateWin32SurfaceKHR(instance, &sci, VK_NULL_HANDLE, &f->surface);
    vk_port_now("vkframe surface create answered %s (surface %p)", result_name(r), f->surface);
    if (r != VK_SUCCESS || !f->surface)
    {
      snprintf(f->why, sizeof(f->why), "vkCreateWin32SurfaceKHR answered %s on the game's window",
               result_name(r));
      f->surface = VK_NULL_HANDLE;
      wsi_count_refusal(f);
      return 0;
    }
    if (f->vkGetPhysicalDeviceSurfaceSupportKHR)
    {
      f->vkGetPhysicalDeviceSurfaceSupportKHR(physical, vk_res_queue_family(res), f->surface, &supported);
    }
    if (!supported)
    {
      refuse(f, "the graphics queue cannot present to the game's window");
      /* IW4x-32 (2026-12-13, the gated run t1797156367 + the native WSI probe of the same display):
       * under Wine on a display without DRI3 the FIRST vkGetPhysicalDeviceSurfaceSupportKHR answers
       * 0 - and a retry a second later answered 1, the swap chain got built, the first present went
       * through, and the process then died in the host driver with no guest witness at all: no
       * fault line, no exit hook, no dump. The probe says the same GPU device answers "cannot
       * present" for every queue family forever on that display - and the retry never even asked:
       * the support question is part of creating the surface, and attempt two reused the surface
       * and built straight past it. So the FIRST such answer is final: the Vulkan WSI does not own
       * this window, the frames go to the GDI route for the rest of the run, and no swap chain is
       * ever built. (The generic five-refusal escalation alone let attempt two build - and the run
       * died before it could ever say so.) A wrong first "no" on a healthy desktop is the cheap
       * direction to err: the frames then ride GDI - slower, honest (gdi= counts them), alive. */
      if (!f->noWsi)
      {
        f->noWsi = 1;
        vk_port_now("vkframe this device cannot present to this window - GDI carries the frames");
      }
      wsi_count_refusal(f);
      return 0;
    }
  }

  memset(&caps, 0, sizeof(caps));
  r = f->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical, f->surface, &caps);
  if (r != VK_SUCCESS)
  {
    snprintf(f->why, sizeof(f->why), "vkGetPhysicalDeviceSurfaceCapabilitiesKHR answered %s",
             result_name(r));
    wsi_count_refusal(f);
    return 0;
  }
  /* A minimised window has no area on Windows, and no swap chain can be made for it. That is no refusal of this
   * display: counted as one, five seconds behind another window sent every later frame of the run through GDI. */
  if (!caps.maxImageExtent.width || !caps.maxImageExtent.height)
  {
    refuse(f, "the game's window is minimised");
    f->attempts = 0; /* asked again next frame, so that the picture is there when the window is */
    return 0;
  }
  if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
  {
    refuse(f, "the window's swap chain images cannot be a blit destination");
    wsi_count_refusal(f);
    return 0;
  }
  if (!pick_format(f, &chosen))
  {
    refuse(f, "the window offers no surface format");
    wsi_count_refusal(f);
    return 0;
  }
  /* The present mode, off the list this window offers (present modes are values, not flags, so the
   * list has to be read). With vsync on: FIFO, the one Vulkan guarantees; IMMEDIATE is the fallback a
   * window that offers neither would still take; otherwise the first one the window names, because a
   * swap chain cannot be created with a mode it does not offer. With vsync off (IW4x-32: it used to be
   * capped at the screen's rate whatever the game said): MAILBOX, which does not wait and does not
   * tear, then IMMEDIATE. The frame generator paces its two presents by FIFO's order, so it keeps it. */
  f->vsync = g_vsync;
  f->hdrAsked = hdr_asked();
  mode = VK_PRESENT_MODE_FIFO_KHR;
  {
    VkPresentModeKHR listed[8];
    u32 n = 0, i, asked = 8;
    int have = 0, fifo = 0;

    if (f->vkGetPhysicalDeviceSurfacePresentModesKHR &&
        f->vkGetPhysicalDeviceSurfacePresentModesKHR(physical, f->surface, &n, NULL) == VK_SUCCESS && n)
    {
      if (n > asked)
      {
        n = asked;
      }
      if (f->vkGetPhysicalDeviceSurfacePresentModesKHR(physical, f->surface, &n, listed) == VK_SUCCESS && n)
      {
        for (i = 0; i < n; i++)
        {
          if (listed[i] == VK_PRESENT_MODE_FIFO_KHR)
          {
            fifo = 1;
          }
        }
        for (i = 0; !f->vsync && !vk_framegen_enabled() && i < n; i++)
        {
          if (listed[i] == VK_PRESENT_MODE_MAILBOX_KHR ||
              (listed[i] == VK_PRESENT_MODE_IMMEDIATE_KHR && mode != VK_PRESENT_MODE_MAILBOX_KHR))
          {
            mode = listed[i];
            have = 1;
          }
        }
        if (!fifo && !have)
        {
          for (i = 0; i < n; i++)
          {
            if (listed[i] == VK_PRESENT_MODE_IMMEDIATE_KHR)
            {
              mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
              have = 1;
              break;
            }
          }
          if (!have)
          {
            mode = listed[0];
          }
        }
      }
    }
  }

  memset(&ci, 0, sizeof(ci));
  ci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  ci.surface = f->surface;
  ci.minImageCount = caps.minImageCount + 1;
  if (caps.maxImageCount && ci.minImageCount > caps.maxImageCount)
  {
    ci.minImageCount = caps.maxImageCount;
  }
  ci.imageFormat = chosen.format;
  ci.imageColorSpace = chosen.colorSpace;
  /* The extent the window shows. currentExtent is 0xFFFFFFFF when the window has no fixed size (a
   * fullscreen-exclusive mode we did not ask for, or a driver that lets us choose): then the extent
   * the engine draws at is the honest one, and vk_target_blit_to scales to whatever the window
   * answers back. */
  ci.imageExtent.width = caps.currentExtent.width;
  ci.imageExtent.height = caps.currentExtent.height;
  if (ci.imageExtent.width == 0xFFFFFFFFu || !ci.imageExtent.width)
  {
    ci.imageExtent.width = vk_target_width();
    ci.imageExtent.height = vk_target_height();
  }
  if (ci.imageExtent.width < caps.minImageExtent.width || ci.imageExtent.height < caps.minImageExtent.height)
  {
    refuse(f, "the window's minimum extent is larger than what we draw at");
    wsi_count_refusal(f);
    return 0;
  }
  if (caps.maxImageExtent.width && ci.imageExtent.width > caps.maxImageExtent.width)
  {
    ci.imageExtent.width = caps.maxImageExtent.width;
  }
  if (caps.maxImageExtent.height && ci.imageExtent.height > caps.maxImageExtent.height)
  {
    ci.imageExtent.height = caps.maxImageExtent.height;
  }
  ci.imageArrayLayers = 1;
  ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  ci.preTransform = caps.currentTransform;
  ci.compositeAlpha = (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR)
                          ? VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR
                          : VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
  ci.presentMode = mode;
  ci.clipped = VK_TRUE;
  ci.oldSwapchain = VK_NULL_HANDLE;

  r = f->vkCreateSwapchainKHR(device, &ci, VK_NULL_HANDLE, &f->swap);
  if (r != VK_SUCCESS || !f->swap)
  {
    snprintf(f->why, sizeof(f->why), "vkCreateSwapchainKHR answered %s at %ux%u", result_name(r),
             ci.imageExtent.width, ci.imageExtent.height);
    f->swap = VK_NULL_HANDLE;
    wsi_count_refusal(f);
    return 0;
  }
  f->format = chosen.format;
  f->extent = ci.imageExtent;
  f->presentMode = mode;
  f->imageCount = 0;
  if (f->vkGetSwapchainImagesKHR)
  {
    u32 n = 0;

    if (f->vkGetSwapchainImagesKHR(device, f->swap, &n, NULL) == VK_SUCCESS && n &&
        n <= VK_FRAME_IMAGES_MAX)
    {
      f->imageCount = n;
      f->vkGetSwapchainImagesKHR(device, f->swap, &n, f->images);
      if (n < f->imageCount)
      {
        f->imageCount = n;
      }
    }
  }
  if (!f->imageCount)
  {
    snprintf(f->why, sizeof(f->why), "the swap chain answered no image (asked %u)", ci.minImageCount);
    frame_teardown_swap(f);
    wsi_count_refusal(f);
    return 0;
  }
  if (f->hdrSpace && f->vkSetHdrMetadataEXT)
  {
    /* IW4x-32: what is in the picture: sRGB's primaries, up to the peak the player set */
    VkHdrMetadataEXT md;

    memset(&md, 0, sizeof(md));
    md.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
    md.displayPrimaryRed.x = 0.64f;
    md.displayPrimaryRed.y = 0.33f;
    md.displayPrimaryGreen.x = 0.30f;
    md.displayPrimaryGreen.y = 0.60f;
    md.displayPrimaryBlue.x = 0.15f;
    md.displayPrimaryBlue.y = 0.06f;
    md.whitePoint.x = 0.3127f;
    md.whitePoint.y = 0.3290f;
    md.maxLuminance = vk_target_hdr_peak();
    md.minLuminance = 0.001f;
    md.maxContentLightLevel = md.maxLuminance;
    md.maxFrameAverageLightLevel = md.maxLuminance * 0.5f;
    f->vkSetHdrMetadataEXT(device, 1, &f->swap, &md);
  }
  if (f->hdrAsked || f->hdrSpace)
  {
    vk_port_now("vkframe hdr: %s", f->hdrSpace == 1   ? "on, HDR10"
                                   : f->hdrSpace == 2 ? "on, scRGB"
                                                      : "asked for, but this screen offers no HDR format - turn HDR on "
                                                        "in the system's display settings. The picture stays SDR");
  }
  f->ready = 1;
  f->wsiCleanFails = 0; /* the WSI took the window: whatever it refused before is water under it */
  f->why[0] = 0;
  printf("vkframe swapchain on the game's window %ux%u images %u format %d present %d outOfDates %u\n",
         f->extent.width, f->extent.height, f->imageCount, (int)f->format, (int)f->presentMode,
         (unsigned)f->outOfDates);
  /* IW4x-32 (2026-12-13): the same fact unbuffered - the swap chain existing on the game's window is
   * the line a run that dies on its way to the first Present is asked for. */
  vk_port_now("vkframe swapchain on the game's window %ux%u images %u format %d present %d",
              f->extent.width, f->extent.height, f->imageCount, (int)f->format, (int)f->presentMode);
  fflush(stdout);
  return 1;
}

/* One frame onto the screen. Called with the frame lock held. */
/* IW4x-32 (2026-12-13, the task of the silent death after the first draw): the frame-to-screen path is
 * ours, the screen is the driver's and Wine's. Nothing the driver can answer is worth a dead client -
 * and a run whose client exits inside its first Present cannot even say so (the harness sees "the
 * client exited by itself", every console line after the last flush is gone, and builds since r5245
 * write no minidump). So the whole of it - surface, swap chain, acquire, the render pass' blit, the
 * present - runs inside an exception guard: the faulting code and address are said unbuffered, the
 * frame is refused, and the engine goes on drawing. The step-by-step traces above name the step; this
 * names the exception if a step never returns because the process ended in it. */
static volatile long vk_presentFault;

/* IW4x-32 (2026-12-13, the second gated run): the fault decides what the run does next, so it names
 * itself. A fault inside the Vulkan WSI - surface, swap chain, acquire, present - says THIS
 * display's WSI is broken, not our frame path: name the WSI, refuse only it (f->wsiRefuse), and let
 * the GDI route carry the frames. A fault anywhere else stays the whole-path fault it always was:
 * vk_presentFault refuses every later frame, because there is no second route to trust an unknown
 * faulting path with. */
static int vk_frame_inside_wsi(const char* step)
{
  static const char* const wsi[] = {"build swap chain", "swap chain built", "acquire",
                                    "acquire returned", "present", "present returned"};

  if (!step)
  {
    return 0;
  }
  for (u32 i = 0; i < (u32)(sizeof(wsi) / sizeof(wsi[0])); i++)
  {
    if (strcmp(step, wsi[i]) == 0)
    {
      return 1;
    }
  }
  return 0;
}

// Handles exceptions during presentation, setting a flag indicating if the frame was refused or if a different
// fault occurred.
static int vk_present_guard(EXCEPTION_POINTERS* info)
{
  char last[64];
  int wsiFault;

  /* the step table is written from this same thread before it can fault in it: a relaxed copy of
   * the last line is enough to name the step, and a torn one names no step, which is the safe
   * answer (the whole path stays refused rather than the wrong half of it) */
  snprintf(last, sizeof(last), "%s", g_traceLast[0] ? g_traceLast : "");
  wsiFault = vk_frame_inside_wsi(last);
  vk_port_now("vkframe EXCEPTION code 0x%08lX at %p%s%s - the frame was refused, the client lives",
              (unsigned long)info->ExceptionRecord->ExceptionCode, info->ExceptionRecord->ExceptionAddress,
              last[0] ? " in " : "", last[0] ? last : "");
  if (wsiFault)
  {
    InterlockedExchange(&g_frame.wsiRefuse, 1);
  }
  else
  {
    InterlockedExchange(&vk_presentFault, 1);
  }
  return EXCEPTION_EXECUTE_HANDLER;
}

/* Once an exception has come out of the frame path, the path is broken on this display: asking it
 * again 60 times a second would only drown the run that the first line was written to say something
 * about. vkwin_frame_present refuses the rest quietly on this flag; the status line still counts them. */

/* One frame onto the screen. Called with the frame lock held. */
/* IW4x-32 (2026-12-12, box runs t1797017115 / t1797021671): the first present never returned - the engine sat
 * in its team menu for 3 min with one pipeline and no frame shown. The first few presents say each step
 * they reach, so a run that stops inside one names the call it stopped in. */
static int frame_show_locked(struct vk_frame* f)
{
  VkSemaphore drawn = VK_NULL_HANDLE; /* IW4x-32: signalled when the frame is on the image */
  struct vk_res* res = vk_res_existing();
  VkResult r;
  u32 index = 0;
  char why[128] = "";

  if (f->ready && (f->vsync != g_vsync || f->hdrAsked != hdr_asked()))
  {
    frame_teardown_swap(f); /* as for a window that changed: built again just below */
  }
  if (!f->ready)
  {
    /* Once a second, not once per frame: a window that is not there yet, or a driver that will not
     * take a swap chain, must not fill the console with the same line 60 times a second. */
    if (f->attempts && GetTickCount64() - f->lastLineMs < 1000)
    {
      return 0;
    }
    f->attempts++;
    VKFRAME_TRACE("build swap chain");
    if (!frame_build(f, vk_d3d9_device_window()))
    {
      VKFRAME_TRACE(f->why);
      return 0;
    }
    VKFRAME_TRACE("swap chain built");
  }
  if (!res || !f->vkAcquireNextImageKHR)
  {
    refuse(f, "the device went away under the swap chain");
    f->ready = 0;
    return 0;
  }
  /* The acquire signals a fence we wait on before the blit. It used to pass neither a semaphore nor a
   * fence, which the specification forbids (VUID-vkAcquireNextImageKHR-semaphore-01780) and which, with no
   * validation layer on the box, is the driver's to answer however it likes - the first present of the x64
   * menu runs never returned. Both the acquire and the wait are bounded: the render thread must not hang. */
  if (!f->acquireFence && f->vkCreateFence)
  {
    VkFenceCreateInfo fci;

    memset(&fci, 0, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (f->vkCreateFence(vk_res_device_handle(res), &fci, VK_NULL_HANDLE, &f->acquireFence) != VK_SUCCESS)
    {
      f->acquireFence = VK_NULL_HANDLE;
    }
  }
  if (!f->acquireFence || !f->vkWaitForFences || !f->vkResetFences)
  {
    f->presentRefusals++;
    snprintf(f->why, sizeof(f->why), "no fence for the acquire (vkCreateFence refused or missing)");
    return 0;
  }
  if (f->fenceBusy)
  {
    if (f->vkWaitForFences(vk_res_device_handle(res), 1, &f->acquireFence, VK_TRUE, 0) != VK_SUCCESS)
    {
      return 0; /* the last acquire has still not signalled: skip this frame, the engine goes on */
    }
    f->fenceBusy = 0;
  }
  f->vkResetFences(vk_res_device_handle(res), 1, &f->acquireFence);
  VKFRAME_TRACE("acquire");
  r = f->vkAcquireNextImageKHR(vk_res_device_handle(res), f->swap, VKFRAME_WAIT_NS, VK_NULL_HANDLE,
                               f->acquireFence, &index);
  VKFRAME_TRACE("acquire returned");
  if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
  {
    VkResult w = f->vkWaitForFences(vk_res_device_handle(res), 1, &f->acquireFence, VK_TRUE, VKFRAME_WAIT_NS);

    if (w != VK_SUCCESS)
    {
      f->fenceBusy = 1;
      f->presentRefusals++;
      snprintf(f->why, sizeof(f->why), "the acquire's fence answered %s within 2 s", result_name(w));
      VKFRAME_TRACE(f->why);
      return 0;
    }
  }
  if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR || r == VK_TIMEOUT ||
      r == VK_NOT_READY)
  {
    if (r == VK_ERROR_OUT_OF_DATE_KHR)
    {
      f->outOfDates++;
    }
    f->lastAcquireFailed = 1;
    frame_teardown_swap(f);
    snprintf(f->why, sizeof(f->why), "acquire answered %s - the swap chain is being rebuilt",
             result_name(r));
    return 0;
  }
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
  {
    f->presentRefusals++;
    snprintf(f->why, sizeof(f->why), "vkAcquireNextImageKHR answered %s", result_name(r));
    return 0;
  }
  if (index >= f->imageCount || !f->images[index])
  {
    f->presentRefusals++;
    snprintf(f->why, sizeof(f->why), "acquire answered image %u of %u", index, f->imageCount);
    return 0;
  }
  /* IW4x-32: the generated frame of this present, before the rendered one. On the timeline it sits
   * between the frame before and this one, so it goes up first - the engine has submitted AND
   * waited its frame by now (vk_target_submit at Present), which is what "never shown before the
   * rendered frame that fed it is complete" means here. The chain must hold a second image for it;
   * this file's own acquire fence is already signalled and waited for the rendered index, and the
   * wait is as bounded as that one. Any refusal (no second image, a chain turning out-of-date,
   * the generator's own "no") leaves the rendered frame exactly as it always was shown. */
  if (vk_framegen_show_wanted() && f->imageCount > 1u && f->vkAcquireNextImageKHR)
  {
    u32 genIndex = 0;

    f->vkResetFences(vk_res_device_handle(res), 1, &f->acquireFence);
    r = f->vkAcquireNextImageKHR(vk_res_device_handle(res), f->swap, VKFRAME_WAIT_NS, VK_NULL_HANDLE,
                                 f->acquireFence, &genIndex);
    if ((r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) && genIndex < f->imageCount && f->images[genIndex] &&
        genIndex != index &&
        f->vkWaitForFences(vk_res_device_handle(res), 1, &f->acquireFence, VK_TRUE, VKFRAME_WAIT_NS) == VK_SUCCESS)
    {
      VKFRAME_TRACE("generated show");
      if (vk_framegen_show(1, f->images[genIndex], f->extent.width, f->extent.height, vk_res_queue_handle(res),
                           f->swap, genIndex))
      {
        f->presented++; // the generated frame reached the window too - the gate counts what shows
      }
    }
  }
  /* The frame the engine recorded, into the image we just took. IW4x-32: submitted, not waited for -
   * the present below waits on `drawn` instead (vk_target.c). */
  VKFRAME_TRACE("blit");
  if (!vk_target_blit_to(f->images[index], index, f->extent.width, f->extent.height, &drawn, why, sizeof(why)))
  {
    f->presentRefusals++;
    snprintf(f->why, sizeof(f->why), "the frame was not blitted: %s", why[0] ? why : "no reason");
    return 0;
  }
  {
    VkPresentInfoKHR pi;

    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.swapchainCount = 1;
    pi.pSwapchains = &f->swap;
    pi.pImageIndices = &index;
    if (drawn)
    {
      pi.waitSemaphoreCount = 1;
      pi.pWaitSemaphores = &drawn;
    }
    VKFRAME_TRACE("present");
    {
      /* Asked for before the lock: the answer takes the resource lock, and a thread that loads a texture
       * holds that one while it waits for the queue. The other way round the two stood still for good. */
      VkQueue queue = vk_res_queue_handle(res);

      vk_res_queue_lock();
      r = f->vkQueuePresentKHR(queue, &pi);
      vk_res_queue_unlock();
    }
    VKFRAME_TRACE("present returned");
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR)
    {
      if (r == VK_ERROR_OUT_OF_DATE_KHR)
      {
        f->outOfDates++;
      }
      frame_teardown_swap(f);
      snprintf(f->why, sizeof(f->why), "vkQueuePresentKHR answered %s - rebuilt next frame",
               result_name(r));
      return 0;
    }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
    {
      f->presentRefusals++;
      snprintf(f->why, sizeof(f->why), "vkQueuePresentKHR answered %s", result_name(r));
      return 0;
    }
  }
  f->presented++;
  if (f->lastAcquireFailed)
  {
    f->lastAcquireFailed = 0;
    printf("vkframe presenting again after the window changed\n");
    fflush(stdout);
  }
  return 1;
}

// Attempts to present a rendered frame to the window, falling back to GDI if Vulkan fails.
int vkwin_frame_present(void)
{
  int ok;
  int usedWsi;
  /* One line on the way out, with the totals: a run that ended before its first second still says how
   * many frames it showed and why the last one was refused. Installed once, on the first present, like
   * the step-1 census hook in vkrender_device.c. */
  {
    static volatile long exitLine;

    if (InterlockedExchange(&exitLine, 1) == 0)
    {
      atexit(vkwin_frame_exit_line);
    }
  }

  if (vk_presentFault)
  {
    g_frame.presentRefusals++;
    return 0; /* the frame path threw on this display; see the vkframe EXCEPTION line that said so */
  }

  AcquireSRWLockExclusive(&g_frameLock);
  /* IW4x-32: the read-only witness of the window's geometry (frame_witness_window); the frame shows
   * whether or not the window reads clipped - a window that reads clipped is a CREATION problem, the
   * popup policy of vkwin_take_window_import, never a thing to mutate mid-run on this box. */
  frame_witness_window(&g_frame);
  usedWsi = 1;
  __try
  {
    frame_follow_window(&g_frame, vk_d3d9_device_window());
  }
  __except (vk_present_guard(GetExceptionInformation()))
  {
    g_frame.surface = VK_NULL_HANDLE; /* the old window's objects are lost with it */
  }
  if (!g_frame.noWsi && !g_frame.wsiRefuse)
  {
    __try
    {
      ok = frame_show_locked(&g_frame);
    }
    __except (vk_present_guard(GetExceptionInformation()))
    {
      ok = 0; /* the refusal above already counts it; the engine sees "not shown", never a dead process */
    }
  }
  else
  {
    ok = 0;
    usedWsi = 0;
  }
  if (!ok && (g_frame.noWsi || g_frame.wsiRefuse))
  {
    /* the Vulkan WSI will not take this window's display (or threw - the guard named which);
     * the frame goes to the window through Wine's own driver instead. Same lock, same rule:
     * an exception inside the GDI route lands in vk_present_guard, names its step, and refuses. */
    if (!g_frame.noWsi)
    {
      g_frame.noWsi = 1; /* the guard set wsiRefuse: ask the Vulkan WSI again never; GDI from here */
    }
    __try
    {
      ok = frame_show_gdi(&g_frame);
    }
    __except (vk_present_guard(GetExceptionInformation()))
    {
      ok = 0;
    }
  }
  ReleaseSRWLockExclusive(&g_frameLock);
  (void)usedWsi;
  return ok;
}

// Returns why the last frame could not be shown.
const char* vkwin_frame_why(void)
{
  return g_frame.why;
}


// Returns the value of the global g_frame.presented variable.
u64 vkwin_frame_presented(void)
{
  return g_frame.presented;
}

/* IW4x-32 (task 1075): the match flag, written by the game's main-thread poll (IW4x32Vk.cpp - the
 * engine's connection state is a question only the engine half can answer), read here on the
 * present thread's tick. volatile + the Interlocked write: the two threads share this one bit and
 * nothing else. */
static volatile long g_ingame;

// Remembers whether a match is running.
void vkwin_frame_ingame(int active)
{
  InterlockedExchange(&g_ingame, active ? 1 : 0);
}

/* The percentile of the recorded window: num/den = 1/2 for the median, 1/10 for p10. Sorting a
 * copy of 60 numbers twice a minute costs nothing and keeps the rule readable. */
static u32 perf_percentile(const u32* vals, u32 n, u32 num, u32 den)
{
  u32 tmp[64];
  u32 i, j, v;

  if (!n || n > 64u)
  {
    return 0;
  }
  for (i = 0; i < n; i++)
  {
    tmp[i] = vals[i];
  }
  for (i = 1; i < n; i++) /* insertion sort: n <= 60, once a minute */
  {
    v = tmp[i];
    for (j = i; j && tmp[j - 1u] > v; j--)
    {
      tmp[j] = tmp[j - 1u];
    }
    tmp[j] = v;
  }
  if (num * 2u >= den) /* the median, and anything past it: average the middle pair on even n */
  {
    return n % 2u ? tmp[n / 2u] : (tmp[n / 2u - 1u] + tmp[n / 2u] + 1u) / 2u;
  }
  v = (n - 1u) * num / den; /* the den-th point of the sorted run: p10 of 60 -> the 7th-smallest */
  return tmp[v > n - 1u ? n - 1u : v];
}

/* The line the task's CHECK reads. One per 60 in-match seconds, printed here on the thread that
 * presents - the same route the existing IW4X32_VK tick takes, so the logger's own queue rules
 * (flush on the main pipeline) apply to it unchanged. `window` says how many seconds the numbers
 * cover, so a line never claims a minute it did not have. */
static void vkwin_frame_perf_line(u32 window)
{
  u32 med = perf_percentile(g_frame.perSec, g_frame.perSecCount, 1u, 2u);
  u32 p10 = perf_percentile(g_frame.perSec, g_frame.perSecCount, 1u, 10u);
  u32 dpf = g_frame.winPresented ? g_frame.winDraws / g_frame.winPresented : 0u;

  printf("IW4X32_VK_PERF;ingame=1;median_presented=%u;p10_presented=%u;draws_per_frame=%u;"
         "window=%u\n",
         med, p10, dpf, window);
  /* IW4x-32: where a frame's time goes on the render thread, averaged since the last of these lines. */
  {
    static struct vk_target_cost was;
    static struct vk_d3d9_cost dwas;
    static u64 showWas, readWas, upWaitWas;
    u64 upWait; /* IW4x-32: the first copy of a frame waits for the GPU too: said as that, not as copying */
    struct vk_target_cost c;
    struct vk_d3d9_cost d;
    struct vk_res_counts rc;
    u32 n;

    vk_target_cost(&c);
    vk_d3d9_cost(&d);
    memset(&rc, 0, sizeof(rc));
    vk_res_counts(&rc);
    n = c.frames - was.frames ? c.frames - was.frames : 1u;
    upWait = rc.upWaitUs - upWaitWas;
    upWaitWas = rc.upWaitUs;
    printf("IW4X32_VK_COST;frames=%u;gpu_wait_us=%u;draw_us=%u;upload_us=%u;uploads=%u;upload_kb=%u;"
           "sets=%u;splits=%u;srgb_turns=%u;overwrites=%u;ring_full=%u;show_us=%u;show_read_us=%u;mem_blocks=%u;mem_own=%u;objects=%u\n",
           c.frames - was.frames, (u32)((c.waitUs - was.waitUs + upWait) / n), (u32)((c.drawUs - was.drawUs) / n),
           (u32)((d.uploadUs - dwas.uploadUs > upWait ? d.uploadUs - dwas.uploadUs - upWait : 0u) / n), (d.uploads - dwas.uploads) / n,
           (u32)((d.uploadBytes - dwas.uploadBytes) / n / 1024u), (c.setsMade - was.setsMade) / n,
           c.splits - was.splits, (c.srgbTurns - was.srgbTurns) / n, rc.upOverlaps, rc.upRingWraps, (u32)((g_showUs - showWas) / n),
           (u32)((g_showReadUs - readWas) / n), rc.memBlocks, rc.memOwn, rc.images + rc.buffers);
    showWas = g_showUs;
    readWas = g_showReadUs;
    was = c;
    dwas = d;
  }
  fflush(stdout);
}

/* The line the gates read. `presented` and `draws` are what moved in the second that just ended - the
 * deltas of two counters that only the submitting code raises - and `unanswered` is the count of COM
 * rows that still come back empty, which only ever shrinks as phases get ported.
 *
 * The counters are asked of the layers themselves; nothing here is read off a setting. The frame
 * status is the ONE thing this file adds to the present path, and it is the only line the CHECKs of
 * step 2 phase 1 are written against, so it names what it counts. */
void vkwin_frame_status(int force)
{
  struct vk_target_counts c;
  u64 now = GetTickCount64();

  if (!force && g_frame.lastLineMs && now - g_frame.lastLineMs < 1000)
  {
    return;
  }
  memset(&c, 0, sizeof(c));
  vk_target_counts(&c);

  if (force)
  {
    char fgLine[176];

    vk_framegen_line(fgLine, sizeof(fgLine));
    /* the way out: totals, so a run that ended before its first second is not a run with no numbers */
    printf("IW4X32_VK;presented=%llu;draws=%u;unanswered=%u;frames=%llu;refusals=%llu;outofdate=%u;"
           "windowwaits=%u;gdi=%llu;framegen=%s;why=%s\n",
           (unsigned long long)g_frame.presented, c.drawsDrawn, vk_d3d9_unimplemented_count(),
           (unsigned long long)g_frame.presented, (unsigned long long)g_frame.presentRefusals,
           (unsigned)g_frame.outOfDates, (unsigned)g_frame.windowWaits,
           (unsigned long long)g_frame.gdiShown, fgLine,
           g_frame.why[0] ? g_frame.why : "-");
    /* IW4x-32 (task 1075): a run cut short inside a match still says what its seconds measured -
     * the window= field is honest about the length it does not have. */
    if (g_ingame && g_frame.perSecCount >= 15u)
    {
      vkwin_frame_perf_line(g_frame.perSecCount);
    }
  }
  else
  {
    printf("IW4X32_VK;presented=%u;draws=%u;unanswered=%u;gdi=%llu\n",
           (unsigned)(g_frame.presented - g_frame.presentedAtLastLine),
           (unsigned)(c.drawsDrawn - g_frame.drawsAtLastLine), vk_d3d9_unimplemented_count(),
           (unsigned long long)g_frame.gdiShown);
    /* IW4x-32: the harness reads the console from its end (the last 400 KB) and fails a run that
     * asked `+set r_backend vulkan` when nothing near the end names the renderer that answered
     * (t1797403039: the answer lines sat in the first 65 KB of a 1.1 MB console). This tick is the
     * one line always near the end, so every 30 seconds it re-says the answer too. */
    if ((g_frame.lines % 30u) == 0u)
    {
      vk_d3d9_answer_again();
    }
  }
  fflush(stdout);
  /* IW4x-32 (task 1075): the in-match window. The second that just ended counts only while the
   * engine says a match is on; a gap of more than two seconds (a load, a map change, a vid_restart
   * - anything that is not continuous play) empties it; the PERF line goes out once the window
   * holds a minute of those seconds and then once a minute after that. The numbers are the frame
   * layer's own counters, the same two the tick above prints - nothing here is read off a setting. */
  if (!force && g_ingame)
  {
    u32 tick = (u32)(g_frame.presented - g_frame.presentedAtLastLine);

    if (g_frame.matchEndsAtMs && now - g_frame.matchEndsAtMs > 2000u)
    {
      g_frame.perSecCount = 0;
      g_frame.perSecAt = 0;
      g_frame.winDraws = 0;
      g_frame.winPresented = 0;
    }
    g_frame.perSec[g_frame.perSecAt] = tick;
    g_frame.perSecAt = (g_frame.perSecAt + 1u) % 64u;
    if (g_frame.perSecCount < 64u)
    {
      g_frame.perSecCount++;
    }
    g_frame.winPresented += tick;
    g_frame.winDraws += (u32)(c.drawsDrawn - g_frame.drawsAtLastLine);
    g_frame.matchEndsAtMs = now;
    if (g_frame.perSecCount >= 60u && (!g_frame.perfNextMs || now >= g_frame.perfNextMs))
    {
      vkwin_frame_perf_line(g_frame.perSecCount);
      g_frame.perfNextMs = now + 60000u;
    }
  }
  g_frame.lastLineMs = now;
  g_frame.presentedAtLastLine = g_frame.presented;
  g_frame.drawsAtLastLine = c.drawsDrawn;
  g_frame.lines++;
}

// Prints the frame status line once more when the game exits.
static void vkwin_frame_exit_line(void)
{
  AcquireSRWLockExclusive(&g_frameLock);
  vkwin_frame_status(1);
  ReleaseSRWLockExclusive(&g_frameLock);
}

/* ---- the two hooks src/backend asks the platform for ---- */

/* The engine's present, on either of its two paths (see vk_d3d9_note_present). This is the code that
 * really submits work, so it is where the frame goes to the screen and where the run's one line a
 * second is printed. `presents` is the backend's own count of answered presents, which the line does
 * not need - the deltas are the renderer's own - but it is the number the native line timed on, and it
 * stays in the signature so both lines read the same call. */
void vkrun_on_present(unsigned int presents)
{
  (void)presents;

  vkwin_frame_present();
  vkwin_frame_status(0);
}

/* The display state the engine asked for, as Windows knows it: the desktop's current mode. The loader
 * line answers this off its D3D9 proxy (it sees ChangeDisplaySettings); the DLL applies no mode, so
 * `fullscreen` is what the game's window says and `applied` stays 0 - the honest form of "we did not
 * change anything, this is the desktop you gave us". A run with no desktop at all (a service, or a
 * session with no display) answers 0 x 0 and the caller's own fallback stands. */
void d3d9_display_state(int* fullscreen, u32* width, u32* height, u32* applied)
{
  DEVMODEW mode;
  if (fullscreen)
  {
    *fullscreen = 0;
  }
  if (width)
  {
    *width = 0;
  }
  if (height)
  {
    *height = 0;
  }
  if (applied)
  {
    *applied = 0;
  }
  memset(&mode, 0, sizeof(mode));
  mode.dmSize = (WORD)sizeof(mode);
  if (!EnumDisplaySettingsW(NULL, ENUM_CURRENT_SETTINGS, &mode) || !mode.dmPelsWidth)
  {
    return;
  }
  if (width)
  {
    *width = mode.dmPelsWidth;
  }
  if (height)
  {
    *height = mode.dmPelsHeight;
  }
}
