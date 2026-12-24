# IW4x-32: our own Vulkan renderer, inside the x64 `iw4x.dll`

Licensed under GPL-3.0 like the rest of this repository; third-party notices are in `reference/licences/`
and `include/VULKAN-LICENSE.md`.

The engine's D3D9 COM calls are answered by an object of ours, and that object holds a Vulkan device.
No `d3d9.dll` underneath it, no DXVK, no wined3d: the game imports exactly one D3D9 function
(`d3d9.dll!Direct3DCreate9`), and everything else it does goes through COM calls on the objects that
answer returns. So "our renderer" is an object question, not a loader trick.

**Step 1 is the device, not the frame.** `+set r_backend vulkan` gets the game our `IDirect3D9`, and
our `IDirect3D9` gets it a device object with every slot the boundary file names answered - but nothing
is drawn: no materials, no depth, no world. That is step 2, on top of a live menu frame.

## Layout

| path | what it is |
| --- | --- |
| `src/vkrender_vk.c` | the Vulkan half: `vulkan-1.dll` loaded at run time through the system loader, instance, physical device, logical device and one graphics queue. The DLL links no Vulkan library and imports no `vk*` function. |
| `src/vkrender_device.c` | the `IDirect3D9` and `IDirect3DDevice9` the game gets: the objects, the vtables, the answers step 1 really gives (adapter probe, caps, `CreateDevice`) and the dispatcher every other row comes through. |
| `src/vkrender_hook.c` | the handover of the exe's `Direct3DCreate9` IAT slot, and the call-time `r_backend` question. |
| `src/IW4x32Vk.cpp` | the one file of the renderer that speaks to the client: the `r_backend` dvar, the log sink, the import slot found by name. Compiled by the `iw4x` project (it needs the dvar machinery) and registered from `src/Components/Loader.cpp` - the only two lines the client tree carries of this. |
| `src/vk_win32.h`, `src/vkrender.h`, `src/vkrender_device.h` | the types the generated sources spell, the renderer's own interface, and the three helpers a generated answer calls. |
| `src/backend/`, `src/post/` | the 32-bit native loader's drawing code, kept here as the renderer's source of record and **not compiled**: it is written against that loader's own Win32 shim, its SDL and its Linux headers. Step 2 ports it. |
| `include/vulkan/` | the Khronos headers (release 290) vendored so this tree needs no Vulkan SDK, `vk_video/` included because `vulkan_core.h` includes it. `VK_NO_PROTOTYPES` means they declare types and function-pointer types only. |
| `reference/vulkan_boundary.json` | which COM slot the engine calls, on which interface, with what signature. The single source of the generated files below. |
| `x64_boundary.json` | which import of which x64 exe the hook takes over, with the original bytes of every place it records. |
| `tools/` | the generator, the checker, the recorder - see below. |

## Generated - never hand-edited

`src/vk_d3d9_slots.h`, `src/vk_d3d9_stubs.inc`, `src/vk_d3d9_vtables.inc` and
`src/vkrender_answers.inc` come out of the boundary file:

```
python3 iw4x32/vkrender/tools/gen_vk_d3d9_slots.py iw4x32/vkrender/src/vk_d3d9_slots.h \
    --inc iw4x32/vkrender/src/vk_d3d9_stubs.inc \
    --vt  iw4x32/vkrender/src/vk_d3d9_vtables.inc \
    --answers iw4x32/vkrender/src/vkrender_answers.inc --abi x64
```

`--abi x86` is what the 32-bit native loader was built with (every answer carries `WINAPI`, because a
stdcall callee pops its own arguments). `--abi x64` writes the Microsoft x64 ABI: one calling
convention, no decoration anywhere - and the arity still matches the boundary file's signature, because
every stub hands its arguments to one dispatcher. A problem in the generated output is fixed in the
generator and regenerated, never in the output.

`--answers` exists because step 1 does not carry `src/backend/vk_d3d9.c`: the rows marked HAND get a
definition that packs the caller's arguments into argv and hands them to `vk_d3d9_hand_row()`, so a
call reaches code of ours that NAMES the row instead of running an answer this tree has not ported.

## Checked

```
python3 iw4x32/vkrender/tools/check_x64_vk.py            # three gates, one line each
python3 iw4x32/vkrender/tools/check_x64_vk.py --self-test  # plus the bad cases it must refuse
```

`dll` - the built DLL is PE32+ x86-64, imports no dxvk module and no d3d9 function the pristine r5423
x64 DLL does not import, and carries `IW4x32-vkrender-x64`, so "the DLL built" cannot quietly mean
"the renderer was left out of the build". `vtables` - the generated files name every interface and
every slot of the boundary file, in order, with the file's arity, and are written for one calling
convention. `x64` - `x64_boundary.json` names its exe by sha256 and the import, and every byte string
it recorded is found at the VA it names, in that exe, read through the exe's own sections.

`--self-test` runs the gates against bad trees on purpose - a dropped slot, a swapped slot, a wrong
arity, another slot's method name, a `__stdcall` stub, no `E_NOTIMPL` padding, a pad entry answered for
real, recorded bytes the exe does not hold, a wrong exe hash, a wrong IAT slot, the import of another
name, a 32-bit DLL, a dxvk import, a d3d9 import the baseline lacks, a DLL without the renderer - and
exits 1 unless every one is refused, with the tree as it stands as the control in the same run. A gate
that cannot see a bad case says nothing about a good one.

## Re-recording the x64 boundary for a new game build

```
python3 iw4x32/vkrender/tools/make_x64_boundary.py --exe /path/to/iw4mp.exe
```

It reads, never writes to the exe: the IAT slot comes out of the exe's own import directory, and the
recorded entries are the slot, the 6-byte `jmp [rip+..]` thunk the x64 linker puts in front of the
import, and the code that calls that thunk. `check_x64_vk.py` then re-reads those bytes by hash. The
runtime never patches code - it replaces the value of the IAT slot, so the slot is the only address it
needs and the rest is evidence. At run time the slot is found by NAME (see `IW4x32Vk::ImportSlot`),
because the loader may move the image and a player's exe is not the build this file was read from; when
the name lands somewhere else than the record says, the console says so and asks for a re-record.
