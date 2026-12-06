IW4x-32: the pinned Khronos Vulkan C headers, kept inside the source.

The same 1.3.290 bytes as the vendored `deps/vulkan` set - `iw4x32/tools/fetch_vulkan_headers.py` is the pin
(version, URL, SHA-256) for both. `premake5.lua`'s `iw4x32_vulkan()` takes `deps/vulkan` when the tree carries
it and this folder when it does not.

Why a second copy lives here: a task branch of this fork cannot keep a path it adds under `deps/` - the public
project's pass-end privacy step moves anything new there out of the branch, so the landing merge deletes
`deps/vulkan` from the trunk and the merged build stops at `check_dep_paths` naming `deps/vulkan/include`
(measured 2026-12-06: `git merge-tree --write-tree iw4x-32 HEAD` loses 33 `deps/vulkan` paths, three merge
rounds failed on exactly that). A copy under `src/` is on the list of paths a task branch may add, so the header
set survives the branch, the merge and the next clean checkout - and no build ever depends on a folder it can
lose that way.

Do not edit a header here. To bump them: run `python3 iw4x32/tools/fetch_vulkan_headers.py --dest <empty dir>`
and commit its output over BOTH copies; `iw4x32/tools/test_vulkan_headers.py` refuses the two copies drifting
apart. License: `LICENSE.md` and `LICENSES/` (MIT, Apache-2.0).
