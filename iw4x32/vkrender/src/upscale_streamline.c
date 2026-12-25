/* IW4x-32: upscale_streamline.c - finding NVIDIA's Streamline runtime, and nothing beyond finding it.
 *
 * `r_upscaler dlss` cannot mean "we ship DLSS": the code that resolves the frame is NVIDIA's, it is
 * NGX-licensed, and we may not put it in a download. It CAN mean "we ask the machine for NVIDIA's own
 * runtime and use it if it is there", which is what every game that ships DLSS does, and what makes
 * the DLSS version a player's choice rather than a build of ours. Streamline is the door NVIDIA built
 * for exactly that: one runtime DLL of theirs, a list of plain C exports, and the feature libraries
 * (nvngx_dlss.dll today, the next one whenever it lands) loaded behind it by them, not by us.
 *
 * So this file is discovery only, and the reason it stops there is written in upscale.h and repeated
 * at the bottom of this comment: every Streamline entry point worth calling takes NVIDIA's tagged C++
 * structs, and this tree compiles nothing against their headers. Handing a guessed struct layout to a
 * DLL that can only be run on hardware this project does not have is how you ship a DLSS that
 * corrupts memory on the machines it is supposed to help. The calls belong to step 2 of the renderer,
 * which is the first moment there is a device and a scene to initialise against, and they will come
 * with the vendor's headers in the build. Until then IW4X32_SL_CALLS_MADE is 0, iw4x32_sl_probe()
 * reports it, and check_mvec.py refuses a record that claims otherwise.
 *
 * Nothing here is an import. `sl.interposer.dll`, `slim.dll` and `nvngx_dlss.dll` in an import table
 * would be a client that does not start on every AMD and Intel box on the network, which is most of
 * them; check_mvec.py reads the built DLL's import table for exactly these names. They are asked for
 * with LoadLibraryExA when - and only when - a player asks for the mode, and the handle is handed
 * straight back: a status command that leaves a vendor runtime mapped in the game for the rest of the
 * session is not a status command.
 *
 * The names are copied from NVIDIA's own header and recorded with it, verbatim, in
 * reference/streamline_exports.txt (repo, commit, sha256). The checker reads that file and compares.
 *
 */

/* IW4x-32: as in upscale.c, the host test build compiles this file where <windows.h> does not exist
 * and no loader is there to ask. The Win32 half sits behind IW4X32_SL_WIN32; the name table, the
 * state machine and the sentences are the same source either way, which is what lets the checker read
 * the list out of a host build of the probe and still compare it with the vendor's declaration. */
#ifdef _MSC_VER
#define IW4X32_SL_WIN32 1
#include "vk_win32.h"
#endif

#include <stdio.h>
#include <string.h>

#include "../upscale.h"

/* What this file does at the boundary: no calls. One place spells it, so the record
 * (reference/upscaler_backends.json, `streamline.calls_made`), the probe answer and the checker all
 * read the same fact instead of each keeping its own copy of a promise. */
#define IW4X32_SL_CALLS_MADE 0

/* The exports the discovery resolves. Every name here is declared `extern "C"` in NVIDIA's
 * include/sl_core_api.h, quoted verbatim in reference/streamline_exports.txt; `required` is our own
 * judgement and says which of them a super-resolution path cannot run without - the rest answer a
 * question we would only ask to make the log better, and their absence costs a line, not a mode.
 *
 * They are looked up, never called (see the top of this file), so the argument types of the vendor's
 * declarations appear nowhere in this tree - which is also why the list below is names and flags and
 * not a table of function pointers. */
struct iw4x32_sl_export
{
  const char* name;
  int required;
};

static const struct iw4x32_sl_export iw4x32_sl_exports[] = {
    {"slInit", 1},                /* bring the runtime up against a device - step 2's call */
    {"slShutdown", 1},            /* and take it back down: a mode that cannot clean up cannot be toggled */
    {"slIsFeatureSupported", 1},  /* will this feature run on THIS adapter */
    {"slIsFeatureLoaded", 1},     /* is its library actually resident */
    {"slGetFeatureVersion", 1},   /* which version the player's runtime gives us: the point of loading
                                   * NVIDIA's DLLs is that this answer moves without a rebuild */
    {"slGetFeatureFunction", 1},  /* the per-feature entry points, resolved by name for the same reason */
    {"slAllocateResources", 1},
    {"slFreeResources", 1},
    {"slEvaluateFeature", 1},     /* the pass itself */
    {"slGetNewFrameToken", 1},    /* history lives on the frame token, so a temporal pass needs it */
    {"slGetFeatureRequirements", 0}, /* nice to know (recommended input sizes) before we ask */
    {"slSetConstants", 0},
    {"slSetD3DDevice", 0}         /* the D3D half of the device handover: our path is Vulkan, so this one
                                   * is looked up for the log and never needed */
};

#define IW4X32_SL_EXPORT_COUNT ((int)(sizeof(iw4x32_sl_exports) / sizeof(iw4x32_sl_exports[0])))

// Returns the total count of exported items for the upscale streamline module.
int iw4x32_sl_export_count(void)
{
  return IW4X32_SL_EXPORT_COUNT;
}

// Retrieves the name of an export by checking if the provided index is within the valid range.
const char* iw4x32_sl_export_name(int index)
{
  if (index < 0 || index >= IW4X32_SL_EXPORT_COUNT)
  {
    return "";
  }

  return iw4x32_sl_exports[index].name;
}

// Checks if a specific export by index is required, returning zero if the index is out of bounds.
int iw4x32_sl_export_required(int index)
{
  if (index < 0 || index >= IW4X32_SL_EXPORT_COUNT)
  {
    return 0;
  }

  return iw4x32_sl_exports[index].required;
}

/* Append `name` to the comma list of required exports that did not resolve, keeping it inside the
 * buffer by dropping the tail rather than running past it: the list is a log line, and a log line
 * that overflows is worse than a log line that stops. Win32 only, because that is the only build
 * with a loader to miss a name in. */
#ifdef IW4X32_SL_WIN32
// Appends a comma and a provided name string to an output buffer if there is enough space.
static void iw4x32_sl_note_missing(char* out, int size, int* used, const char* name)
{
  int need = (int)strlen(name);

  if (*used + need + 2 >= size)
  {
    return;
  }

  if (*used)
  {
    out[(*used)++] = ',';
  }

  memcpy(out + *used, name, (size_t)need);
  *used += need;
  out[*used] = '\0';
}
#endif /* IW4X32_SL_WIN32 */

/* The two names a Streamline runtime answers to: `sl.interposer.dll` is what an application is told
 * to ship alongside (it forwards to the plugins NVIDIA's installer drops), `slim.dll` is the same
 * door for an application that would rather not have an interposer in the middle of its own imports.
 * Either one is the runtime. A machine with only `nvngx_dlss.dll` has the DLSS library and nothing
 * that can drive it, which is a different sentence and is said differently below.
 *
 * Named here and nowhere else: `r_upscaler dlss` asks the loader with these, the licence record
 * (reference/upscaler_backends.json) carries the same list, and check_mvec.py refuses the two parting
 * company. Outside the Win32 guard because the names are a fact a host build can still be asked for. */
static const char* const iw4x32_sl_runtime_dlls[2] = {"sl.interposer.dll", "slim.dll"};
static const char* const iw4x32_sl_dlss_library = "nvngx_dlss.dll";

// Returns an array of two strings representing required runtime DLL names.
const char* const* iw4x32_sl_runtime_dll_names(int* count)
{
  if (count)
  {
    *count = 2;
  }

  return iw4x32_sl_runtime_dlls;
}

// Returns the string literal name of the DLSS library used for upscaling.
const char* iw4x32_sl_dlss_library_name(void)
{
  return iw4x32_sl_dlss_library;
}

#ifdef IW4X32_SL_WIN32

// Tells if a DLL can be loaded, and unloads it again.
static int iw4x32_sl_loads(const char* name)
{
  HMODULE found = LoadLibraryExA(name, NULL, 0);

  if (!found)
  {
    return 0;
  }

  FreeLibrary(found);
  return 1;
}

/* Is there an NVIDIA display adapter in this machine? Asked of user32 through its module handle
 * rather than called directly, so this file adds no import of its own.
 *
 * The struct is the platform header's own DISPLAY_DEVICEA and nothing of ours, for once: this is the
 * one vendor layout this file touches, and it is taken from the header of the OS we are running on
 * rather than guessed. That is the difference between this and the Streamline structs - if we are
 * wrong about DISPLAY_DEVICEA we are wrong on the machine we can test on, and it shows at once.
 *
 * The answer is decoration on a sentence, never a gate: a machine with a GeForce and no runtime needs
 * "get it from NVIDIA", a GeForce behind a driver too old for NGX needs the same words, and an AMD box
 * needs to hear that dlss is not for it. None of that is decided here - the loader probe is the gate. */
static int iw4x32_sl_nvidia_adapter(void)
{
  typedef BOOL(WINAPI* enum_display_devices_a)(DWORD, DWORD, LPDISPLAY_DEVICEA, DWORD);
  enum_display_devices_a enumerate;
  DISPLAY_DEVICEA device;
  DWORD i;

  enumerate = (enum_display_devices_a)(void*)GetProcAddress(GetModuleHandleA("user32.dll"),
                                                            "EnumDisplayDevicesA");
  if (!enumerate)
  {
    return -1; /* no question askable here */
  }

  for (i = 0; i < 8; ++i)
  {
    memset(&device, 0, sizeof(device));
    device.cb = sizeof(device);

    if (!enumerate(i, 0, &device, 0))
    {
      break;
    }

    if (strstr(device.DeviceString, "NVIDIA") != NULL)
    {
      return 1;
    }
  }

  return 0;
}

#else /* the host test build: no Win32 loader, so nothing here is askable */

// Returns -1, indicating that the NVIDIA adapter is not supported.
static int iw4x32_sl_nvidia_adapter(void)
{
  return -1;
}

#endif /* IW4X32_SL_WIN32 */

// Checks for and reports the status of the Streamline runtime and required exports for the mod.
struct iw4x32_sl_probe iw4x32_sl_probe(void)
{
  struct iw4x32_sl_probe probe;
#ifdef IW4X32_SL_WIN32
  int i;
  int used = 0;
#endif

  memset(&probe, 0, sizeof(probe));
  probe.nvidia_adapter = iw4x32_sl_nvidia_adapter();
  probe.calls_made = IW4X32_SL_CALLS_MADE;
  probe.runtime = "";
  probe.exports_found = 0;
  probe.required_missing = 0;
  probe.missing[0] = '\0';
  probe.state = IW4X32_SL_NO_LOADER;
  probe.why = "this build has no Win32 loader to ask (host test build), so nothing was discovered";

#ifdef IW4X32_SL_WIN32
  /* 1. Which of NVIDIA's own runtime DLLs loads? The first that answers is the one we speak to, and
   *    the order is theirs: the interposer is what an application is told to ship. */
  for (i = 0; i < 2; ++i)
  {
    if (iw4x32_sl_loads(iw4x32_sl_runtime_dlls[i]))
    {
      probe.runtime = iw4x32_sl_runtime_dlls[i];
      break;
    }
  }

  if (!probe.runtime[0])
  {
    /* No runtime. If the DLSS library itself is sitting there that is worth saying: somebody (this
     * game's installer or another one's) put nvngx_dlss.dll where we can see it and there is nothing
     * to drive it - a different fix than "nothing NVIDIA here at all". */
    probe.state = iw4x32_sl_loads(iw4x32_sl_dlss_library) ? IW4X32_SL_DLSS_ONLY : IW4X32_SL_NO_RUNTIME;

    if (probe.state == IW4X32_SL_DLSS_ONLY)
    {
      probe.why = "nvngx_dlss.dll is present but no Streamline runtime (sl.interposer.dll / slim.dll) "
                  "is there to drive it";
    }
    else
    {
      probe.why = probe.nvidia_adapter == 1
                      ? "no NVIDIA Streamline runtime installed (an NVIDIA display adapter is present: "
                        "the runtime comes from NVIDIA's own download)"
                      : "no NVIDIA Streamline runtime installed and no NVIDIA display adapter here";
    }

    return probe;
  }

  /* 2. Ask the names. A scope of its own, so no handle outlives the branch that opened it. */
  {
    HMODULE runtime = LoadLibraryExA(probe.runtime, NULL, 0);

    if (!runtime)
    {
      /* It loaded a moment ago and not now: memory pressure, or the file moved between the two asks.
       * Said as what it is; the mode falls back like every other answer in this file. */
      probe.state = IW4X32_SL_NO_RUNTIME;
      probe.why = "the Streamline runtime stopped loading";
      return probe;
    }

    for (i = 0; i < IW4X32_SL_EXPORT_COUNT; ++i)
    {
      if (GetProcAddress(runtime, iw4x32_sl_exports[i].name))
      {
        probe.exports_found++;
      }
      else if (iw4x32_sl_exports[i].required)
      {
        probe.required_missing++;
        iw4x32_sl_note_missing(probe.missing, IW4X32_SL_MAX_MISSING, &used, iw4x32_sl_exports[i].name);
      }
    }

    FreeLibrary(runtime);
  }

  if (probe.required_missing)
  {
    probe.state = IW4X32_SL_MISSING_EXPORTS;
    probe.why = "it does not export every name a DLSS pass needs (iw4x32_sl_describe names them)";
  }
  else
  {
    probe.state = IW4X32_SL_DISCOVERED;
    probe.why = "";
  }
#endif /* IW4X32_SL_WIN32 */

  return probe;
}

/* The sentence the upscaler's status line and the console both ask for: state plus names, no path, no
 * host, no serial number. Kept here rather than assembled at each call site so "DLSS is not
 * available" cannot mean two things in one log. */
void iw4x32_sl_describe(const struct iw4x32_sl_probe* probe, char* out, int out_size)
{
  static const char* const states[] = {
      "no Win32 loader here",
      "no NVIDIA Streamline runtime",
      "the DLSS library is present but nothing drives it",
      "the Streamline runtime answered, but not every name is in it",
      "Streamline runtime discovered"};

  if (!out || out_size <= 0)
  {
    return;
  }

  out[0] = '\0';

  if (!probe)
  {
    snprintf(out, (size_t)out_size, "dlss: no Streamline probe was run");
    return;
  }

  if (probe->state < 0 || probe->state >= (int)(sizeof(states) / sizeof(states[0])))
  {
    snprintf(out, (size_t)out_size, "dlss: unknown Streamline state %d", probe->state);
    return;
  }

#ifdef IW4X32_SL_WIN32
  if (probe->state == IW4X32_SL_MISSING_EXPORTS)
  {
    snprintf(out, (size_t)out_size, "dlss: %s exports %d of the %d names we ask for and is missing %s",
             probe->runtime, probe->exports_found, IW4X32_SL_EXPORT_COUNT, probe->missing);
    return;
  }

  if (probe->state == IW4X32_SL_DISCOVERED)
  {
    snprintf(out, (size_t)out_size, "dlss: %s exports all %d names we ask for (%d calls made)",
             probe->runtime, IW4X32_SL_EXPORT_COUNT, probe->calls_made);
    return;
  }
#endif /* IW4X32_SL_WIN32 */

  snprintf(out, (size_t)out_size, "dlss: %s%s%s", states[probe->state],
           (probe->why && probe->why[0]) ? " - " : "", probe->why ? probe->why : "");
}
