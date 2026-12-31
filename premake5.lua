-- Visual Studio solution of the client and its third-party libraries.
--
-- Generate it in build/ with, for example:
--
--   tools\premake5 vs2022
--
-- Note that the third-party libraries come from the submodules in upstream/,
-- which generate.bat and generate-linux.sh fetch first.
--
local module_directory = path.join (_MAIN_SCRIPT_DIR, "premake")

local target_set = dofile (path.join (module_directory, "target.lua"))
local revision   = dofile (path.join (module_directory, "revision.lua"))
local c_literal  = dofile (path.join (module_directory, "c-literal.lua"))

-- The build directory holds the solution along with everything the build
-- produces. Files generated from the sources go into src/ under it, which
-- mirrors their place in the source tree.
--
-- Note that a MinGW-w64 build with Tracy gets its own directory, since make
-- doesn't notice changed compiler flags and we would otherwise have to
-- rebuild everything each time we switch. The Visual Studio solution stays
-- in build/ since generate-linux.sh expects it there.
--
local mingw = _OPTIONS["mingw"]
local build_directory = path.join (_MAIN_SCRIPT_DIR, "build",
                                   mingw and (_OPTIONS["profile"] and "mingw-profile" or "mingw") or "")
local generated_directory = path.join (build_directory, "src")

-- Return the path to a bundled Linux tool, relative to the build directory.
-- If the host cannot run the bundled tools, then return the tool's name, in
-- which case make searches for it in PATH.
--
local function bundled_tool (name)
  if os.host () == "linux" and os.hostarch () == "x86_64" then
    return path.getrelative (build_directory,
                             path.join (_MAIN_SCRIPT_DIR, "tools/linux", name))
  end

  return name
end

newoption
{
  trigger     = "mingw",
  description = "Generate a 64-bit MinGW-w64 GNU Make build"
}

newoption
{
  trigger     = "copy-to",
  value       = "PATH",
  description = "Copy the binaries into PATH after each build"
}

newoption
{
  trigger     = "copy-pdb",
  description = "Copy the debug information as well (requires --copy-to)"
}

newoption
{
  trigger     = "disable-binary-check",
  description = "Don't verify that the game executable is the supported one"
}

newoption
{
  trigger     = "sentry-dsn",
  value       = "URL",
  description = "Submit crash reports to URL (compiled out by default)"
}

newoption
{
  trigger     = "no-buildinfo",
  description = "Don't regenerate the build information before each build"
}

newoption
{
  trigger     = "profile",
  description = "Build with Tracy (see README.md)"
}

-- Note that the version action exits as soon as it is done, so that the
-- version is the last line of its output (premake reports the completion of
-- an action otherwise).
--
newaction
{
  trigger     = "version",
  description = "Print the version of the source tree",

  execute = function ()
    print (revision.load (_MAIN_SCRIPT_DIR):version ())
    os.exit (0)
  end
}

newaction
{
  trigger     = "generate-buildinfo",
  description = "Generate the build information header (version.hpp)",

  execute = function ()
    local r = revision.load (_MAIN_SCRIPT_DIR)

    print ("info: generating build information for " .. r:version ())

    r:write (generated_directory)
  end
}

-- Verify the options before we act on them.
--
if _OPTIONS["copy-pdb"] and not _OPTIONS["copy-to"] then
  premake.error ("--copy-pdb specified without --copy-to")
end

if mingw and _ACTION and _ACTION ~= "gmake" and _ACTION ~= "generate-buildinfo" then
  premake.error ("--mingw requires the gmake action")
end

if mingw and _OPTIONS["copy-to"] then
  premake.error ("--copy-to is only supported by the Visual Studio build")
end

if mingw then
  -- Premake adds /usr/lib64 for x86_64 GCC, which is a host directory and
  -- should not be searched when cross-compiling with MinGW.
  --
  premake.override (premake.tools.gcc.libraryDirectories.architecture,
                    "x86_64",
                    function () return {} end)
end

-- Load the third-party targets.
--
-- Note that we skip sdl2 and vulkan: the 32-bit native line keeps those
-- two scripts untracked in the shared checkout, and a fresh worktree of this one gets
-- them linked into upstream/premake, where the loader above runs them and they die on
-- the `dependencies` global only that line's premake setup defines. Nothing here names
-- either library: the x64 DLL's window is the game's own HWND, and its Vulkan renderer
-- (iw4x32/vkrender) takes every entry point from vulkan-1.dll at run time, with the
-- headers vendored under iw4x32/vkrender/include. (Before r5550 this list also named
-- iw4-open-formats, which upstream has dropped along with the zone tools.)
--
local targets = target_set.new (path.join (_MAIN_SCRIPT_DIR, "upstream"))
targets:load (path.join (_MAIN_SCRIPT_DIR, "upstream/premake"),
              {"sdl2", "vulkan"})

workspace "iw4x"
  location (build_directory)
  objdir "%{wks.location}/obj"
  targetdir "%{wks.location}/bin/%{cfg.platform}/%{cfg.buildcfg}"
  startproject "iw4x"

  -- The game is a 64-bit Windows executable, so this is the only platform.
  --
  configurations {"Debug", "Release"}
  platforms {"x64"}
  architecture "x86_64"
  systemversion "latest"

  if mingw then
    system "windows"
    toolset "gcc"
    gccprefix "x86_64-w64-mingw32-"
    makesettings {".DELETE_ON_ERROR:"}
    omitframepointer "Off"
    linkoptions {"-static"}
  end

  language "C++"
  cppdialect "C++20"
  characterset "ASCII"
  staticruntime "On"
  defines {"_WINDOWS", "WIN32"}

  -- Treat warnings as errors in both configurations. CI builds both and
  -- we want a local debug build to fail on the same warnings as CI
  -- does.
  --
  warnings "Extra"
  fatalwarnings {"All"}

  -- Don't warn about the headers in the external include directories,
  -- which are those of the third-party libraries (see premake/target.lua).
  -- GCC doesn't warn about them either way.
  --
  externalwarnings "Off"

  -- Produce debug information in both configurations since we symbolicate
  -- the crash reports with it.
  --
  symbols "On"
  editandcontinue "Off"

  incrementallink "Off"
  minimalrebuild "Off"
  multiprocessorcompile "On"

  filter "configurations:Debug"
    optimize "Debug"
    defines {"DEBUG", "_DEBUG"}

  -- Note that a release build has no RTTI. The debug build keeps it for the
  -- component names that it prints (see Components::Component).
  --
  -- With link-time code generation the code is generated by the linker,
  -- which then issues the unreachable code warnings (C4702). We ignore them
  -- for now.
  --
  -- @@ Find out which code they come from and whether it is ours.
  --
  -- Keep the frame pointers since the crash reports walk the stacks with
  -- them.
  --
  filter "configurations:Release"
    -- Size optimization emitted unresolved constructor calls with MinGW GCC.
    optimize (mingw and "Speed" or "Size")
    omitframepointer "Off"
    rtti "Off"
    defines {"NDEBUG"}

    -- GCC failed during LTO when linking the 32-bit MinGW DLL.
    --
    -- @@ See if it links the 64-bit one.
    --
    -- IW4x-32: LTCG off for the local test build. The whole-program code generation of
    -- the Release DLL leaves link.exe at 1.9 G resident (sampled per-process VmHWM,
    -- task-runs/ltcgoff_samples1.jsonl), which sits the bounded build scope at its own
    -- MemoryHigh and gets the unit killed under slice pressure - the exit 137. The driver
    -- script rewrites the element off the generated projects; "On" made it write
    -- <LinkTimeCodeGeneration>UseLinkTimeCodeGeneration</LinkTimeCodeGeneration>, the
    -- rewrite turned it into the invalid "false", and every sentry link died (measured,
    -- task-runs/ltcgoff_build1.log). "Off" emits no element for either property, so the
    -- rewrite finds nothing to poison, and it costs only codegen: no /GL, no /LTCG, no
    -- step over 700 M (measured 1.8 G scope peak cold, task-runs/oomfix_r2_build1.log).
    -- CI generates vs2022
    -- and keeps its full-LTCG release DLL exactly as before; only the script's vs2026
    -- generation is ours here.
    --
    if not mingw then
      if _ACTION ~= "vs2026" then
        linktimeoptimization "On"
      end
      linkoptions {"/IGNORE:4702"}
    end

  filter {}

  -- IW4x-32: our own Vulkan renderer.
  --
  -- Behind r_backend it draws with a frame of our own: src/backend (the resource, shader, draw and
  -- target layers) is compiled in since step 2, and src/vkwin_frame.c puts a swap chain on the
  -- game's own window - so `+set r_backend vulkan` gets pixels, not an adapter answer with nothing
  -- behind it. Note that it answers d3d9 rather than sitting on one: nothing here links
  -- d3d9, DXVK or wined3d, and its Vulkan entry points come out of vulkan-1.dll at run time with
  -- the headers vendored under iw4x32/vkrender/include, so the DLL keeps no import the client did
  -- not already have.
  --
  -- It is its own project because it is C, every source of the DLL around it is C++ behind a
  -- precompiled header that no source of this one can include, and the generated vtables are the
  -- object's own - iw4x32/vkrender/tools/gen_vk_d3d9_slots.py writes them and
  -- iw4x32/vkrender/tools/check_x64_vk.py compares them against the boundary file. The one file of
  -- the renderer that does speak to the client (IW4x32Vk.cpp, the r_backend dvar and the import
  -- handover) is compiled by the iw4x project below, so that it can use the component and dvar
  -- machinery like any other module.
  --
  project "iw4x32-vkrender"
    kind "StaticLib"
    language "C"

    -- IW4x-32 step 2: src/backend/ asserts its table invariants with _Static_assert (backend.c),
    -- which this MSVC's DEFAULT C mode does not know - it parses the keyword as an identifier and
    -- stops at the '<' of the expression (C2143). C17 is what the 32-bit native line already
    -- compiles these files with, and the vendored Vulkan/D3D9 headers are clean in it.
    --
    cdialect "C17"

    -- IW4x-32: every draw and state call of the game runs through this library, so it is built for
    -- speed; the workspace's Release is built for size.
    --
    filter "configurations:Release"
      optimize "Speed"
    filter {}

    -- Step 2 is live for the drawing code: src/backend/*.c is the ported renderer (vk_sys.h and
    -- vk_port.c gave it the Windows answers - SRWLOCK for pthread, vulkan-1.dll for dlopen, the
    -- game console for printf) and vkrender_device.c's Direct3DCreate9 hands out the backend's
    -- object, so the glob compiles it. The three places where D3D9 lays a struct out differently
    -- once a pointer is 8 bytes are answered per ABI inside it, with a sizeof(void*) guard that
    -- stops the build if the branch and the pointer ever disagree. The one file the glob does NOT
    -- take is vk_backend.c: that is the 32-bit native loader's test-pattern probe, written against
    -- SDL and dlfcn, and it renders nothing the DLL presents - this DLL makes its frame on the
    -- game's HWND instead, in src/vkwin_frame.c. src/post stays "source of record": the post chain
    -- is ported with the passes that need it (r5423 lighting is one of them), not before.

    --
    -- IW4x-32: a NEW source here is picked up by the glob, and by nothing else: the build script's
    -- "did the file list change" stamp covers src/ and this file (build_iw4x_fork.sh: git ls-files src
    -- premake5.lua), so a file added under iw4x32/ leaves the old project files in place and the new
    -- source uncompiled - an unresolved external at link if the DLL refers to it, and silence if it
    -- does not. This comment is the line that moves the stamp.
    --
    -- IW4x-32: moved on 2026-12-16 for src/vk_present_framegen.c, the frame generator's own unit. It
    -- arrived from the overlay after the last regeneration, so the glob had never seen it, and the
    -- nine vk_framegen_* entry points that vk_d3d9.c, vk_target.c and vkwin_frame.c call had no
    -- definition in iw4x32-vkrender.lib - nine unresolved externals at link (measured: every one of
    -- the nine is defined in that .c, comm of the referenced against the defined set, empty). It is
    -- the overlay's file, so it joins through the glob and NOT through a files{} entry - the src/post
    -- rule above: an entry the tree does not have is a C1083 on the tree that lands this branch.
    -- These words are what move the stamp and make the regeneration take it.
    --
    -- IW4x-32 (r_rtEffects, 2026-12-22): moved again for the ray-tracing module's two units, which
    -- arrive the same way - src/vk_rt.c (the geometry mirror and its two queries) and src/vk_rt_vk.c
    -- (the caps probe, the marker IW4x32-vkrt-x64) are overlay files the glob picks up and nothing
    -- else lists, and vkrender_vk.c's create path plus IW4x32Vk.cpp's r_rtEffects call them. Left
    -- unseen, the link dies on vk_rt_set_policy / IW4X32VkRtCapable / IW4X32VkRtDeviceHook, or - if
    -- nobody called them yet - says nothing at all and ships the DLL without the RT module, which
    -- is what iw4x32/vkrender/tools/check_rt.py's dll gate refuses.
    --
    files
    {
      "iw4x32/vkrender/src/*.c",
      "iw4x32/vkrender/src/*.h",
      "iw4x32/vkrender/src/*.inc",

      -- IW4x-32: step 2, the drawing half - see the block comment above for what is ported and for
      -- the one file the glob refuses. Its headers ride along so the project tree matches the disk.
      --
      "iw4x32/vkrender/src/backend/*.c",
      "iw4x32/vkrender/src/backend/*.h",
      "iw4x32/vkrender/src/backend/*.inc",

      -- IW4x-32: FSR 1, recorded by backend/vk_target.c on the copy onto the window.
      "iw4x32/vkrender/src/post/fsr1_vk.c",
      "iw4x32/vkrender/src/post/fsr1_vk.h",
      "iw4x32/vkrender/src/post/fsr1_spv.h",

      -- IW4x-32: SMAA (before the HUD) and the HDR output (at present), recorded by backend/vk_target.c.
      "iw4x32/vkrender/src/post/scenefx_vk.c",
      "iw4x32/vkrender/src/post/scenefx_vk.h",
      "iw4x32/vkrender/src/post/scenefx_spv.h",

      -- IW4x-32: bullet wounds on the bodies, painted onto the 3D picture by backend/vk_target.c. The SPIR-V
      -- header is generated (tools/gen_wound_shaders.py) and tracked.
      "iw4x32/vkrender/src/post/wound.h",
      "iw4x32/vkrender/src/post/wounds_vk.c",
      "iw4x32/vkrender/src/post/wounds_vk.h",
      "iw4x32/vkrender/src/post/wounds_spv.h",

      -- IW4x-32 (feat/x64-modern-lighting-p4): the bloom chain and the tonemap, recorded by
      -- backend/vk_target.c at scene_done - the 3D picture finished, the HUD not drawn yet. The
      -- SPIR-V header is generated (tools/gen_bloom_tonemap_spv.py) and tracked like scenefx_spv.h.
      -- These three files are TRACKED on this branch - not the private overlay's - so the note
      -- below (mvfg_vk.c, landing 2026-12-10) does not apply to them: every tree has them.
      "iw4x32/vkrender/src/post/bloom_vk.c",
      "iw4x32/vkrender/src/post/bloom_vk.h",
      "iw4x32/vkrender/src/post/bloom_tonemap_spv.h",

      -- IW4x-32: src/post is the private overlay's - a task worktree gets its files as links, and
      -- a fresh checkout of this branch (the tree the integration merges and builds in) has none
      -- of them. A files{} entry a tree does not have is not skipped, it is C1083 on that tree:
      -- listing post/mvfg_vk.c by name is what refused this branch's landing on 2026-12-10, the
      -- merge build dying with "Cannot open source file ..\iw4x32\vkrender\src\post\mvfg_vk.c"
      -- (measured both ways there, task-runs/fgen_r7_*). The frame generator's present path
      -- (mvfg p2, 2026-12-17) needs the module LINKED, so it is listed - behind the one question
      -- that makes the listing safe on every tree: does this tree have the file? Where it does,
      -- mvfg_vk.c compiles and src/vk_present_framegen.c (tracked: the hooks in vk_target.c,
      -- vk_d3d9.c and vkwin_frame.c reach it through it) compiles with it. Where it does not, the
      -- present-path unit goes out with it - a tracked file referring to names no tree around it
      -- defines is the same landing failure, wearing a link error instead of a compile one.

      -- IW4x-32: the upscaler interface sits one level above src/ on purpose - it is what the client
      -- project includes too (src/Components/Modules/SceneUpscale.cpp asks the probe what a mode can do),
      -- so it is not inside the renderer's own source folder. Listed here so the project carries it.
      --
      "iw4x32/vkrender/*.h"
    }

    -- IW4x-32 (mvfg p2): the generator module, asked of the DISK, not of a branch - see the
    -- comment above the pair. This question is the stamp's moving line when the pair lands.
    --
    if os.isfile("iw4x32/vkrender/src/post/mvfg_vk.c") then
      files
      {
        "iw4x32/vkrender/src/post/mvfg_vk.c",
        "iw4x32/vkrender/src/post/mvfg_vk.h",
        "iw4x32/vkrender/src/post/mvfg_spv.h",
      }
    else
      removefiles
      {
        "iw4x32/vkrender/src/vk_present_framegen.c",
      }
    end

    -- IW4x-32 step 2: the loader's SDL half, and nothing of this DLL's. It is the 32-bit line's
    -- bring-up of a device, a surface and a swap chain on a window the loader made; here vk_res.c is
    -- the device and vkwin_frame.c is the window. Compiling it would ask this project for SDL.
    --
    -- vkwin_seam.c is the superseded first cut of the same answer (2026-12-11): a second swap chain
    -- on vkrender_vk.c's device - a different device from the one every image, pipeline and render
    -- pass lives on, so its images could never take the frame's blit - and it defines the same two
    -- seam hooks (vkrun_on_present, d3d9_display_state) that src/vkwin_frame.c answers for the whole
    -- DLL. Out of the build with it: nothing calls vkwin_seam_init or vkwin_seam_present, and two
    -- definitions of one hook is an LNK2005 the 6-minute build only finds at the very end.
    --
    removefiles
    {
      "iw4x32/vkrender/src/backend/vk_backend.c",
      "iw4x32/vkrender/src/vkwin_seam.c"
    }

    -- The engine the renderer answers is the game's own, so it takes the same DirectX SDK headers
    -- the client does (see upstream/premake/dxsdk.lua); the Vulkan ones are ours.
    --
    includedirs
    {
      "iw4x32/vkrender/src",
      "iw4x32/vkrender/include"
    }

    -- IW4x-32: vk_backend.c is the native loader's probe, not a part of the DLL: SDL and dlfcn are
    -- that loader's window and loader, and this project has neither (or both answered differently,
    -- by vk_port.c). It is taken out of the glob, and nothing else in backend/ refers to it.
    --
    removefiles
    {
      "iw4x32/vkrender/src/backend/vk_backend.c",
      "iw4x32/vkrender/src/backend/vk_backend.h"
    }

    -- strncpy and snprintf, which a C source has no bounds-checked spelling of that the C++ side
    -- would also accept.
    --
    defines {"_CRT_SECURE_NO_WARNINGS"}

    -- IW4x-32: vk_backend.c is the native loader's probe, not a part of the DLL: SDL and dlfcn are
    -- that loader's window and loader, and this project has neither (or both answered differently,
    -- by vk_port.c). It is taken out of the glob, and nothing else in backend/ refers to it.
    --
    removefiles
    {
      "iw4x32/vkrender/src/backend/vk_backend.c",
      "iw4x32/vkrender/src/backend/vk_backend.h"
    }

    -- IW4x-32: step 2's backend.c pins its generated tables with _Static_assert - C11, which
    -- MSVC's default C mode is not (backend.c(22,42): C2143 at the assert's '<', r5423 lighting
    -- review build, gtao_rev_build2.log). /std:c17 for this project only; every C source of it
    -- compiled under the old default before, and c17 is a superset of what they used.
    --
    buildoptions {"/std:c17"}

    -- C has no "if constexpr": a sizeof() or compile-time switch in a plain if is
    -- C4127 to the MSVC of the GitHub runner (VS2022), and not to newer ones.
    --
    disablewarnings {"4127"}

project "iw4x"
  kind "SharedLib"

  if mingw then
    targetprefix ""
  end

  -- Link the Windows libraries that the client uses. Note that d3dx9 comes
  -- from the DirectX SDK with Visual Studio (see upstream/premake/dxsdk.lua)
  -- and from MinGW-w64 itself otherwise.
  --
  links
  {
    "advapi32",
    "avrt",
    "cfgmgr32",
    "comctl32",
    "crypt32",
    "d3d9",
    "d3dx9",
    "dbghelp",
    "dwmapi",
    "gdi32",
    "hid",
    "iphlpapi",
    "iw4x32-vkrender",
    "ksuser",
    "ntdll",
    "ole32",
    "rpcrt4",
    "setupapi",
    "shlwapi",
    "urlmon",
    "uuid",
    "wininet",
    "winmm",
    "ws2_32"
  }

  files
  {
    "src/**.rc",
    "src/**.hpp",
    "src/**.cpp",
    "src/**.asm",

    -- IW4x-32: the renderer's one client-facing file. It lives with the renderer, not with the
    -- modules, so that the private tree stays in one piece (see the iw4x32-vkrender project).
    --
    "iw4x32/vkrender/src/IW4x32Vk.cpp",
    "iw4x32/vkrender/src/IW4x32Vk.hpp",
    "iw4x32/vkrender/src/IW4x32Rays.cpp",
    "iw4x32/vkrender/src/IW4x32Rays.hpp"
  }

  -- OpenAssetTools shim.
  --
  -- The shim between OpenAssetTools and the client is C++23 like the rest
  -- of OAT, and so the oat library builds it (see upstream/premake/oat.lua).
  --
  removefiles
  {
    "src/Components/Modules/OAT/Shim.cpp"
  }

  -- Assemble the assembly sources with ml directly instead of through the
  -- MASM build customization, for two reasons. Firstly, the customization
  -- names the object after the file name without the extension, so Foo.asm
  -- would overwrite the object of Foo.cpp. Secondly, it relies on
  -- XamlTaskFactory, which MSBuild under Wine doesn't have.
  --
  -- We also prefix the object name with the name of the source directory
  -- since the objects all go into the same directory and two assembly
  -- sources with the same name would otherwise produce the same object.
  --
  -- Note that the custom build step passes its outputs to the linker.
  --
  local asm_object = "%{cfg.objdir}/%{file.directory:match ('[^/]+$')}." ..
                     "%{file.basename}.asm." .. (mingw and "o" or "obj")

  filter "files:**.asm"
    buildmessage "%{file.name}"

    if mingw then
      buildcommands
      {
        '"$(UASM)" -q -win64 -Fo"' .. asm_object .. '" "%{file.relpath}"'
      }
    else
      buildcommands
      {
        "ml64.exe /nologo /c /Zi /W3 /WX " ..
        "/Fo\"" .. asm_object .. "\" \"%{file.relpath}\""
      }
    end

    buildoutputs {asm_object}

  filter {}

  -- We put the generated directory first so that its version.hpp takes
  -- precedence over the one generate-linux.sh writes into the source tree.
  --
  includedirs
  {
    generated_directory,
    "src",

    -- IW4x-32: vkrender.h, for the r_backend file above.
    --
    "iw4x32/vkrender/src"
  }

  -- Spell the generated directory with $(ProjectDir) as well, which the
  -- Visual Studio resource editor needs to open Resource.rc.
  --
  if mingw then
    makesettings {"UASM ?= " .. bundled_tool ("uasm")}

    -- Note that windres doesn't recognize -isystem, so we only pass it the
    -- -I directories, which are the ones the resource script includes from.
    --
    filter "files:**/Resource.rc"
      local resource_object = "%{cfg.objdir}/%{file.basename}.rc.o"
      buildmessage "%{file.name}"
      buildcommands
      {
        '$(RESCOMP) "$<" -O coff -o "$@" $(RESFLAGS) $(DEFINES) ' ..
        '$(filter -I%,$(INCLUDES))'
      }
      buildinputs
      {
        path.join (generated_directory, "version.hpp"),
        "src/iw4x.manifest"
      }
      buildoutputs {resource_object}

    filter {}
  else
    resincludedirs {"$(ProjectDir)src"}

    -- Don't generate a manifest since Resource.rc embeds iw4x.manifest,
    -- which would collide with the one the linker generates.
    --
    manifest "Off"
  end

  -- Note that the precompiled header is named the way the sources include
  -- it. The forced include makes it the first include of every source.
  --
  pchheader "STDInclude.hpp"
  pchsource "src/STDInclude.cpp"
  forceincludes {"STDInclude.hpp"}

  defines {"RAPIDJSON_HAS_STDSTRING"}

  if _OPTIONS["disable-binary-check"] then
    defines {"DISABLE_BINARY_CHECK"}
  end

  -- Treat an empty DSN as none, which is what CI passes when the secret
  -- isn't set.
  --
  if _OPTIONS["sentry-dsn"] and _OPTIONS["sentry-dsn"] ~= "" then
    defines {"IW4X_SENTRY_DSN=" .. c_literal (_OPTIONS["sentry-dsn"])}
  end

  -- Keep identical functions apart (/OPT:NOICF). With folding, a frame of
  -- a crash report can name another function that has the same code.
  --
  if not mingw then
    filter "configurations:Release"
      linkoptions {"/OPT:NOICF"}

    filter {}
  end

  -- Import the third-party libraries that the client uses directly. We get
  -- the libraries they depend on through their exports (see
  -- premake/target.lua).
  --
  local libraries =
  {
    "companion",
    "discord-rpc",
    "fonts",
    "gsl",
    "json",
    "libtomcrypt",
    "libtommath",
    "mongoose",
    "oat",
    "pdcurses",
    "protobuf",
    "rapidjson",
    "sentry",
    "sqlite",
    "tracy",
    "zlib"
  }

  if not mingw then
    table.insert (libraries, "dxsdk")
  end

  targets:import (libraries, "iw4x")

  -- Regenerate the build information before each build to reflect the
  -- current commit. Use the same Premake script so that the generated
  -- files are written to the correct directory.
  --
  -- Note that this requires a Windows Git on PATH, which is normally
  -- unavailable when building under Wine (see --no-buildinfo). Note also
  -- that we pass on --profile since it decides the build directory.
  --
  if not _OPTIONS["no-buildinfo"] then
    local command = string.format ("\"%s\" --file=\"%s\" %s%sgenerate-buildinfo",
                                   path.translate (_PREMAKE_COMMAND),
                                   path.translate (_MAIN_SCRIPT),
                                   mingw and "--mingw " or "",
                                   _OPTIONS["profile"] and "--profile " or "")

    if mingw then
      makesettings
      {
        ".DEFAULT_GOAL := all",
        "prebuild: src/version.hpp",
        ".PHONY: force-buildinfo",
        "src/version.hpp: force-buildinfo",
        "\t$(SILENT) " .. command
      }
    else
      prebuildcommands {command}
    end
  end

  -- Copy the binaries of the build, which include those of the Sentry
  -- helpers, into the directory specified with --copy-to.
  --
  -- Note that cmd.exe carries on after a failed command and the build only
  -- sees the status of the last one. So we make each command exit on
  -- failure.
  --
  if _OPTIONS["copy-to"] then
    local d = path.translate (path.getabsolute (_OPTIONS["copy-to"]))

    local copy = function (pattern)
      return string.format ("copy /y \"$(TargetDir)%s\" \"%s\" || exit /b 1",
                            pattern, d)
    end

    postbuildcommands
    {
      string.format ("if not exist \"%s\" mkdir \"%s\" || exit /b 1", d, d)
    }

    if _OPTIONS["copy-pdb"] then
      postbuildcommands {copy ("*.pdb")}
    end

    postbuildcommands
    {
      copy ("*.exe"),
      copy ("*.dll")
    }
  end

group "External Dependencies"
  targets:define ()

group ""

-- Compile the client messages (src/Proto/*.proto) into the generated
-- directory, where the client includes them from as <proto/...>.
--
-- Note that the rule runs in the protobuf project (see upstream/premake/
-- protobuf.lua), which lives in the build directory like every project.
--
if mingw then
  project "protobuf"

    -- Note that the protoc version has to match the Protobuf runtime.
    --
    makesettings
    {
      "PROTOC ?= " .. bundled_tool ("protoc"),
      ".DEFAULT_GOAL := all"
    }

    local proto_directory = path.join (_MAIN_SCRIPT_DIR, "src/Proto")
    local output_directory = path.join (generated_directory, "proto")
    local input = path.getrelative (build_directory, proto_directory)
    local output = path.getrelative (build_directory, output_directory)

    for _, proto in ipairs (os.matchfiles (path.join (proto_directory, "*.proto"))) do
      local name = path.getname (proto)
      local base = path.join (output, path.getbasename (proto))
      files {path.join (build_directory, base .. ".pb.cc")}

      makesettings
      {
        "prebuild: " .. base .. ".pb.h",
        base .. ".pb.cc " .. base .. ".pb.h &: " .. input .. "/" .. name,
        "\t@echo protoc " .. name .. "\n" ..
        "\t$(SILENT) mkdir -p \"$(@D)\"\n" ..
        "\t$(SILENT) \"$(PROTOC)\" -I=\"" .. input ..
        "\" --cpp_out=\"" .. output .. "\" \"$<\""
      }
    end
else
  rule "ProtobufCompiler"
    display "Protobuf compiler"
    location (build_directory)
    fileExtension ".proto"
    buildmessage "protoc %(Identity)"

    buildcommands
    {
      "if not exist \"$(ProjectDir)src\\proto\" " ..
      "mkdir \"$(ProjectDir)src\\proto\"",

      string.format ("\"$(ProjectDir)%s\" --error_format=msvs " ..
                     "-I=%%(RelativeDir) --cpp_out=src\\proto %%(Identity)",
                     path.translate (
                       path.getrelative (build_directory,
                                         path.join (_MAIN_SCRIPT_DIR,
                                                    "tools/protoc.exe"))))
    }

    buildoutputs
    {
      "$(ProjectDir)src\\proto\\%(Filename).pb.cc",
      "$(ProjectDir)src\\proto\\%(Filename).pb.h"
    }
end
