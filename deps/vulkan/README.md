# IW4x-32: the Vulkan headers the client compiles against

The Khronos **Vulkan-Headers** release **v1.3.290** (upstream `KhronosGroup/Vulkan-Headers`, tag `v1.3.290`,
tarball sha256 `f38a653bf93cab7a2a229a53d2d53b1cba9a2819e4c0a7de13c54085bde9bcf5`), C headers only:
`include/vulkan/*.h` and `include/vk_video/*.h` (`vulkan_core.h` includes the video-codec headers itself, so
they are part of the set - dropping them is a `C1083`, not a saving). The C++ bindings (`vulkan.hpp` and
friends) are not vendored - the renderer uses the C API. License: `LICENSE.md` (Apache-2.0, full text in
`LICENSES/Apache-2.0.txt`).

`vulkan.h` includes `vk_platform.h` and `vulkan_core.h`, and the platform headers (`vulkan_win32.h`,
`vulkan_xlib.h`, `vulkan_xcb.h`, `vulkan_wayland.h`, ...) when the matching `VK_USE_PLATFORM_*` define is set.

## Why the headers are here and the library is not

`deps/premake/vulkan.lua` puts `deps/vulkan/include` on the include path of the `iw4x` project, so a clean
checkout - local, CI, or a release runner - compiles the Vulkan sources against one known header version with
no setup step.

`vulkan-1` (the loader) is a machine's driver component, not something we ship:

* **Linux** - the direct Vulkan backend resolves its entry points through `vkGetInstanceProcAddr` after
  `dlopen`ing `libvulkan.so.1` (or `$IW4X_VULKAN_LIB`). Linking a loader here would hide *which* loader
  answered, and a box can have several.
* **Windows / the `iw4x.dll` build** - linking needs `vulkan-1.lib` from an installed SDK, which the build
  machines here do not have. `deps/premake/vulkan.lua` looks for it in `$VULKAN_SDK/Lib32`, `$VULKAN_SDK/Lib`,
  `$VULKAN_LIBS`, `deps/vulkan/Lib/x86`, `deps/vulkan/Lib` (and at the path given by
  `premake5 --vulkan-sdk PATH`). Found: it is linked. Not found: the Vulkan sources still compile and
  `IW4X32_VULKAN_NO_LOADER` is defined, so a direct call is a compile error instead of a link error - the
  entry points then have to come from `vkGetInstanceProcAddr`, which is what the checks want to see anyway.

These are Vulkan 1.3 headers, and nothing may read a version off them and ask a loader for it: the native
backend asks for `VK_API_VERSION_1_0`, which every loader on the test boxes answers. Vendored headers are never
edited - a Vulkan problem is fixed in our code, then the whole set is replaced by a newer release.

## Replacing the set

1. Download the tarball of a `v1.x.y` tag from the upstream repository.
2. Replace every `*.h` under `deps/vulkan/include/vulkan/` and `deps/vulkan/include/vk_video/` with the
   tarball's `include/*/*.h`, and update this file and `LICENSE.md` if the license text changed.
3. Build (`bash tools-re/build_iw4x_fork.sh . Release`) and run the renderer tests - a header that is newer
   than the box's loader shows up there, not in a player's game.
