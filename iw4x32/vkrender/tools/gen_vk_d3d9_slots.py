#!/usr/bin/env python3
"""IW4x-32: gen_vk_d3d9_slots.py - the vtable of our own IDirect3D9 / IDirect3DDevice9, generated
from the Vulkan boundary file (phase 5.1a, and step 1 of the x64 renderer).

    python3 iw4x32/vkrender/tools/gen_vk_d3d9_slots.py OUT_H [--inc OUT_INC] [--vt OUT_VT]
                                            [--abi x86|x64] [--answers OUT_INC] [--json PATH]

The boundary file is the single source for which COM slot the engine calls, on which interface, with
what signature - so the object the loader answers Direct3DCreate9 with is built from it rather than
from a hand-written list that can drift. Every slot the file lists on an interface gets one entry in
the vtable, in vtable order (IUnknown first). A slot the file does not list is not in the table and
is answered E_NOTIMPL by the loader's own "not in the boundary file" stub.

What goes out:
  OUT_H      the row table (interface, slot, method name, proven flag) the census prints, the
             interface names, the vtable lengths, and a `VK_D3D9_FN_<iface>_<slot>` name per row:
             rows marked HAND point at a hand-written answer in src/backend/vk_d3d9.c, the rest at a
             generated counted stub.
  OUT_INC    the generated stubs themselves: one per row that is not HAND, with the ARITY the file's
             signature carries and the row index it counts against.
  OUT_VT     the vtable of every interface, with the declarations of the hand-written answers.
  --answers  the definitions of the HAND rows for a build that does not carry vk_d3d9.c yet: each one
             packs its arguments into argv and hands them to vk_d3d9_hand_row(row, self, argv) - the
             row table says which argument is an object out pointer and what the row is called, so the
             dispatcher can answer it without knowing the signature (see iw4x32/vkrender/README.md).

--abi writes the output for one target. x86 is what the 32-bit loader was built with: every answer
carries WINAPI, because a stdcall callee pops its own arguments and a stub with the wrong count
corrupts the game's stack. x64 is the Microsoft x64 ABI: ONE calling convention, so no answer carries
any decoration - and the arity still has to match the file's signature, because the stub hands its
arguments to one dispatcher and naming fewer than the caller passed reads past them.

`proven` is the file's own verdict: an entry (the slots the scan found a call site for in the
reference exe) is proven; a slot listed on the interface but not proven is still answered, and the
census marks it `stub` either way - the census names what a live run called, so the difference shows
up as a line that exists or does not.
"""

import json
import os
import re
import sys

# Every interface's three COM base methods are answered by the SAME hand-written code in
# src/backend/vk_d3d9.c: the sub-objects the device hands out (a texture, a surface, a shader) are
# real COM objects the engine AddRefs and Releases, and the census has to know which interface it was
# called on. So IUnknown is never a counted stub.
IUNKNOWN = ("QueryInterface", "AddRef", "Release")

# The slots src/backend/vk_d3d9.c answers itself: the ones a live client needs a real value from, so
# a stub returning 0 would stop the renderer before it started. Everything else is a counted stub.
HAND = {
    ("IDirect3D9", "GetAdapterCount"),
    ("IDirect3D9", "GetAdapterModeCount"),
    ("IDirect3D9", "EnumAdapterModes"),
    ("IDirect3D9", "GetAdapterDisplayMode"),
    ("IDirect3D9", "CheckDeviceFormat"),
    ("IDirect3D9", "CheckDeviceFormatConversion"),
    ("IDirect3D9", "CheckDeviceMultiSampleType"),
    ("IDirect3D9", "CheckDepthStencilMatch"),
    ("IDirect3D9", "GetDeviceCaps"),
    ("IDirect3D9", "GetAdapterMonitor"),
    ("IDirect3D9", "GetAdapterIdentifier"),
    ("IDirect3D9", "CheckDeviceType"),
    ("IDirect3D9", "CreateDevice"),
    ("IDirect3DDevice9", "TestCooperativeLevel"),
    # the resource calls the engine fills: hand-written so the object it gets carries the size the
    # create call named, and so the run logs which object each call handed out
    ("IDirect3DDevice9", "CreateTexture"),
    ("IDirect3DDevice9", "CreateCubeTexture"),
    ("IDirect3DDevice9", "CreateVertexBuffer"),
    ("IDirect3DDevice9", "CreateIndexBuffer"),
    ("IDirect3DDevice9", "CreateVertexDeclaration"),
    ("IDirect3DDevice9", "CreateVertexShader"),
    ("IDirect3DDevice9", "CreatePixelShader"),
    ("IDirect3DDevice9", "GetAvailableTextureMem"),
    ("IDirect3DDevice9", "GetCreationParameters"),
    ("IDirect3DDevice9", "Reset"),
    ("IDirect3DDevice9", "SetGammaRamp"),
    ("IDirect3DDevice9", "GetGammaRamp"),
    ("IDirect3DDevice9", "Present"),
    # the engine's other way to present a frame, through the swap chain it reads off the device
    ("IDirect3DSwapChain9", "Present"),
    # 5.1c: the draw state, recorded (src/backend/vk_draw.c), and the draws that resolve it into a
    # VkPipeline
    ("IDirect3DDevice9", "SetRenderState"),
    ("IDirect3DDevice9", "SetTexture"),
    ("IDirect3DDevice9", "SetSamplerState"),
    ("IDirect3DDevice9", "SetVertexDeclaration"),
    ("IDirect3DDevice9", "SetVertexShader"),
    ("IDirect3DDevice9", "SetPixelShader"),
    ("IDirect3DDevice9", "SetVertexShaderConstantF"),
    ("IDirect3DDevice9", "SetPixelShaderConstantF"),
    ("IDirect3DDevice9", "SetStreamSource"),
    ("IDirect3DDevice9", "SetIndices"),
    ("IDirect3DDevice9", "DrawPrimitive"),
    ("IDirect3DDevice9", "DrawIndexedPrimitive"),
    ("IDirect3DDevice9", "DrawPrimitiveUP"),
    ("IDirect3DDevice9", "DrawIndexedPrimitiveUP"),
    # 5.1d: the frame. Each of these becomes a command in a render pass on the resource layer's
    # device (src/backend/vk_target.c): the pass opens at the extent CreateDevice / Reset / SetRenderTarget
    # named, the draw slots record into it, Present submits it, and the three copy-out slots answer
    # the DLL's shot channel with the bytes of the image we rendered.
    ("IDirect3DDevice9", "BeginScene"),
    ("IDirect3DDevice9", "EndScene"),
    ("IDirect3DDevice9", "Clear"),
    ("IDirect3DDevice9", "SetViewport"),
    ("IDirect3DDevice9", "SetScissorRect"),
    ("IDirect3DDevice9", "SetRenderTarget"),
    ("IDirect3DDevice9", "SetDepthStencilSurface"),
    ("IDirect3DDevice9", "GetBackBuffer"),
    ("IDirect3DDevice9", "GetRenderTargetData"),
    ("IDirect3DDevice9", "GetFrontBufferData"),
    ("IDirect3DDevice9", "StretchRect"),
    ("IDirect3DDevice9", "UpdateTexture"),
}

# Two interfaces can spell the same method with a DIFFERENT arity (IDirect3DDevice9::Present takes 4
# arguments, IDirect3DSwapChain9::Present 5), and a stdcall callee pops its own arguments: one C
# function cannot answer both. Where that happens the hand-written answer is named per row.
HAND_NAME = {
    ("IDirect3DSwapChain9", "Present"): "vk_d3d9_SwapChain_Present",
}


def hand_fn(row):
    return HAND_NAME.get((row["iface_name"], row["method"]), "vk_d3d9_" + row["method"])


# The resource calls are NOT hand-written: the generated stub hands out an object of the interface
# the signature names (the `obj` column below), which is what the engine's own Create*/Get* calls
# read back. Nothing sits behind those objects yet - no VkImage, no buffer - so the census still
# calls every one of them `stub`.

# The answers 5.1a means - the census prints `real` for these, `stub` for every other slot. This is
# the work list for 5.1b-5.1d, so `real` is a claim about THIS step, not about what the slot needs
# eventually: the adapter probe (values from the loader's Vulkan device and its display state), the
# device creation and the device-loss polls. An object with nothing behind it is a stub even when the
# engine accepts it.
REAL = {
    ("IDirect3D9", "GetAdapterCount"),
    ("IDirect3D9", "GetAdapterModeCount"),
    ("IDirect3D9", "EnumAdapterModes"),
    ("IDirect3D9", "GetAdapterDisplayMode"),
    ("IDirect3D9", "CheckDeviceType"),
    ("IDirect3D9", "CheckDeviceFormat"),
    ("IDirect3D9", "CheckDeviceFormatConversion"),
    ("IDirect3D9", "CheckDeviceMultiSampleType"),
    ("IDirect3D9", "CheckDepthStencilMatch"),
    ("IDirect3D9", "GetDeviceCaps"),
    ("IDirect3D9", "GetAdapterMonitor"),
    ("IDirect3D9", "GetAdapterIdentifier"),
    ("IDirect3D9", "CreateDevice"),
    ("IDirect3DDevice9", "TestCooperativeLevel"),
    # the resource calls the engine fills: hand-written so the object it gets carries the size the
    # create call named, and so the run logs which object each call handed out
    ("IDirect3DDevice9", "CreateTexture"),
    ("IDirect3DDevice9", "CreateVolumeTexture"),
    ("IDirect3DDevice9", "CreateCubeTexture"),
    ("IDirect3DDevice9", "CreateVertexBuffer"),
    ("IDirect3DDevice9", "CreateIndexBuffer"),
    ("IDirect3DDevice9", "CreateVertexDeclaration"),
    ("IDirect3DDevice9", "CreateVertexShader"),
    ("IDirect3DDevice9", "CreatePixelShader"),
    ("IDirect3DDevice9", "GetAvailableTextureMem"),
    ("IDirect3DDevice9", "Reset"),
    ("IDirect3DDevice9", "SetGammaRamp"),
    ("IDirect3DDevice9", "GetGammaRamp"),
    ("IDirect3DDevice9", "Present"),
    # the engine presents through its swap chain as well, and that answer is a real present
    ("IDirect3DSwapChain9", "Present"),
    # 5.1b: the locks of the objects above. Each one hands back memory sized from the object's own
    # extent or length, and the matching Unlock pushes those bytes into the VkImage / VkBuffer
    # (src/backend/vk_res.c) and prints them. A surface's lock is the one of these that is still a
    # mirror: a surface is a LEVEL of an image that already exists (a back buffer is the swap chain's,
    # which is 5.1c), so its bytes are real and the upload of them belongs to its parent. The census
    # calls it `real` for what it answers - a sized lock and a real close - and the resource report
    # counts the uploads that did not happen, so this is never read as an image of its own.
    ("IDirect3DTexture9", "LockRect"),
    ("IDirect3DTexture9", "UnlockRect"),
    ("IDirect3DCubeTexture9", "LockRect"),
    ("IDirect3DCubeTexture9", "UnlockRect"),
    ("IDirect3DVolumeTexture9", "LockBox"),
    ("IDirect3DVolumeTexture9", "UnlockBox"),
    ("IDirect3DSurface9", "LockRect"),
    ("IDirect3DSurface9", "UnlockRect"),
    ("IDirect3DVertexBuffer9", "Lock"),
    ("IDirect3DVertexBuffer9", "Unlock"),
    ("IDirect3DIndexBuffer9", "Lock"),
    ("IDirect3DIndexBuffer9", "Unlock"),
    # 5.1c: the state a draw resolves into a pipeline is KEPT now (src/backend/vk_draw.c) - each of
    # these writes the device's state record the pipeline key is built from. The draws themselves
    # stay `stub`: they resolve a pipeline and record nothing yet (5.1d draws).
    ("IDirect3DDevice9", "SetRenderState"),
    ("IDirect3DDevice9", "SetTexture"),
    ("IDirect3DDevice9", "SetSamplerState"),
    ("IDirect3DDevice9", "SetVertexDeclaration"),
    ("IDirect3DDevice9", "SetVertexShader"),
    ("IDirect3DDevice9", "SetPixelShader"),
    ("IDirect3DDevice9", "SetVertexShaderConstantF"),
    ("IDirect3DDevice9", "SetPixelShaderConstantF"),
    ("IDirect3DDevice9", "SetStreamSource"),
    ("IDirect3DDevice9", "SetIndices"),
    # 5.1d: the draws are recorded into a render pass, submitted on Present and copied back out, so
    # these answers ARE the frame; the census calls them real and says where they refused
    # (src/backend/vk_target.c prints its own counters).
    ("IDirect3DDevice9", "BeginScene"),
    ("IDirect3DDevice9", "EndScene"),
    ("IDirect3DDevice9", "Clear"),
    ("IDirect3DDevice9", "SetViewport"),
    ("IDirect3DDevice9", "SetScissorRect"),
    ("IDirect3DDevice9", "SetRenderTarget"),
    ("IDirect3DDevice9", "SetDepthStencilSurface"),
    ("IDirect3DDevice9", "GetBackBuffer"),
    ("IDirect3DDevice9", "GetRenderTargetData"),
    ("IDirect3DDevice9", "GetFrontBufferData"),
    ("IDirect3DDevice9", "StretchRect"),
    ("IDirect3DDevice9", "UpdateTexture"),
    ("IDirect3DDevice9", "DrawPrimitive"),
    ("IDirect3DDevice9", "DrawIndexedPrimitive"),
    ("IDirect3DDevice9", "DrawPrimitiveUP"),
    ("IDirect3DDevice9", "DrawIndexedPrimitiveUP"),
}

# How far past the last slot the file names our vtable still answers. A COM call says nothing about
# the index it used, so a call on an index the file does not describe - one the scan never saw on this
# interface, or a vtable we laid out too short - must not read past the array into whatever sits next
# to it. Those entries are vk_d3d9_miss_<iface>_<slot>: E_NOTIMPL plus one
# "vkdev unimplemented <Interface>.slot<N>" line. tests/test_vk_d3d9_pool.c `refuse` calls one, and
# its bad case builds the loader with -DVK_D3D9_VT_PAD=0 to show the test can see the gap.
VT_PAD = 12

# Return type -> (C type, the value a counted stub answers). All of these are 32-bit in the PE, and a
# generated stub returns them as a void* so one dispatcher can answer them all.
RET = {
    "HRESULT": "HRESULT",
    "UINT": "u32",
    "ULONG": "u32",
    "BOOL": "BOOL",
    "void": "void",
    # IW4x-32 2026-12-11: a handle is pointer-sized - 32 bits in the PE above, 64 on x64, where an
    # HRESULT-typed answer would hand the engine half of it.
    "HMONITOR": "void*",
}


def cvt(arg):
    """One parameter of the file's signature, as vk_d3d9.c spells it: pointers are void*, the
    enums/DWORDs are u32, BOOL is int, REFIID is a const pointer."""
    a = arg.strip()
    if a.startswith("CONST ") or a.startswith("const "):
        a = a[5:].strip().lstrip("t ").strip() if a.startswith("const ") else a[6:].strip()
    if a.startswith("REFIID"):
        return "const void*"
    if "*" in a:
        return "void*"
    if a.split()[0] in ("FLOAT", "float"):
        return "float"
    if a.split()[0] in ("BOOL",):
        return "int"
    if a.split()[0] in ("HWND", "HMONITOR", "HANDLE"):
        return "void*"
    return "u32"


def ret_of(sig):
    m = re.match(r"^\s*([A-Za-z_][A-Za-z0-9_]*\s*\**)\s*\w+\s*\(", sig)
    t = (m.group(1).strip().rstrip("*").strip() if m else "HRESULT")
    return t


def params(sig):
    inner = sig[sig.index("(") + 1:sig.rindex(")")]
    if not inner.strip() or inner.strip() == "void":
        return []
    return [p.strip() for p in inner.split(",") if p.strip()]


def obj_out(sig, names):
    """(iface index + 1, parameter index) for the parameter this call hands an OBJECT out through, or
    (0, -1). The boundary file's own signature is the source: a `IDirect3DTexture9** ppTexture` is a
    call that must leave an object of that interface behind. The LAST such parameter wins (a
    Create* takes the object out and then a shared HANDLE)."""
    best = (0, -1)
    for i, p in enumerate(params(sig)):
        m = re.match(r"^(?:CONST\s+|const\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\*\*", p)
        if m and m.group(1) in names:
            best = (names.index(m.group(1)) + 1, i)
    return best


def arg_count(sig):
    return len(params(sig))


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    # The boundary file of the tree this generator lives in; the 32-bit loader keeps its copy one
    # level up, so a tree without iw4x32/vkrender/reference still finds it.
    ref = os.path.join(here, "..", "reference", "vulkan_boundary.json")
    if not os.path.isfile(ref):
        ref = os.path.join(here, "..", "..", "reference", "vulkan_boundary.json")
    if len(sys.argv) < 2:
        print("usage: gen_vk_d3d9_slots.py OUT_H [--inc OUT_INC] [--vt OUT_VT] [--abi x86|x64] "
              "[--answers OUT_INC] [--json PATH]")
        return 2
    out_h = sys.argv[1]
    out_inc = None
    out_vt = None
    out_answers = None
    if "--inc" in sys.argv:
        out_inc = sys.argv[sys.argv.index("--inc") + 1]
    if "--vt" in sys.argv:
        out_vt = sys.argv[sys.argv.index("--vt") + 1]
    if "--answers" in sys.argv:
        out_answers = sys.argv[sys.argv.index("--answers") + 1]
    if "--json" in sys.argv:
        ref = sys.argv[sys.argv.index("--json") + 1]

    abi = sys.argv[sys.argv.index("--abi") + 1] if "--abi" in sys.argv else "x86"
    if abi not in ("x86", "x64"):
        print("gen_vk_d3d9_slots: --abi is %r, only x86 and x64 are known" % abi)
        return 2
    x64 = abi == "x64"
    # the decoration every answer carries on x86 and none of them carries on x64, plus the paths the
    # generated files name themselves and their input with
    dec = "" if x64 else " WINAPI"
    tool = "iw4x32/vkrender/tools/gen_vk_d3d9_slots.py --abi x64" if x64 \
        else "iw4x32/native/tools/gen_vk_d3d9_slots.py"
    ref_name = "iw4x32/vkrender/reference/vulkan_boundary.json" if x64 \
        else "iw4x32/reference/vulkan_boundary.json"
    win_hdr = '"vk_win32.h"' if x64 else '"../win32.h"'
    arity_note = ("on x64 there is one calling convention and the\n"
                  "// caller cleans up, but the count still has to match the signature: a stub passes\n"
                  "// its arguments to one dispatcher, and naming fewer than the caller passed reads\n"
                  "// past them."
                  if x64 else
                  "an x86 stdcall callee pops its own arguments, so a stub\n"
                  "// with the wrong count would corrupt the game's stack.")

    data = json.load(open(ref))
    ifs = data["interfaces"]
    proven = {(e["d3d9_interface"], e["d3d9_method"]) for e in data["entries"] if e["d3d9_interface"] != "import"}
    names = sorted(ifs)
    rows = []
    for ii, iface in enumerate(names):
        slots = ifs[iface]["slots"]
        for slot in sorted(int(s) for s in slots):
            method = slots[str(slot)]["method"]
            sig = slots[str(slot)]["signature"]
            rows.append(
                {
                    "iface": ii,
                    "iface_name": iface,
                    "slot": slot,
                    "method": method,
                    "sig": sig,
                    "arity": arg_count(sig),
                    "ret": ret_of(sig),
                    "proven": (iface, method) in proven,
                    "hand": (iface, method) in HAND or method in IUNKNOWN,
                    "real": (iface, method) in REAL,
                    "obj": obj_out(sig, names)[0],
                    "objIdx": obj_out(sig, names)[1],
                }
            )

    with open(out_h, "w") as f:
        f.write("// IW4x-32: GENERATED by %s from\n// %s - do not edit, regenerate.\n" % (tool, ref_name))
        f.write("//\n")
        f.write("// The vtable of our own IDirect3D9 / IDirect3DDevice9 (src/backend/vk_d3d9.c): every COM slot\n")
        f.write("// the boundary file lists on those interfaces, in vtable order, with the method name the\n")
        f.write("// census prints and the file's own `proven` verdict for it. A slot the file does not list has\n")
        f.write("// no row here and is answered E_NOTIMPL by the loader.\n")
        guard = "IW4X32_VK_D3D9_SLOTS_H"
        f.write("#ifndef %s\n#define %s\n\n" % (guard, guard))
        f.write("#include %s\n\n" % win_hdr)
        f.write("struct vk_d3d9_slot_row\n{\n  u32 iface; // index into vk_d3d9_iface_names\n  u32 slot; // vtable index, IUnknown included\n  u32 proven; // 1 = the boundary file lists this slot as called by the engine\n  u32 hand; // 1 = src/backend/vk_d3d9.c answers this one itself, 0 = the counted stub\n  u32 real; // 1 = the census calls this answer `real` (a value from the loader), 0 = `stub`\n  u32 obj; // interface index + 1 this call hands out through outIdx, 0 = it hands out no object\n  u32 outIdx; // which parameter (self excluded) receives it\n  const char* method;\n};\n\n")
        f.write("static const char* const vk_d3d9_iface_names[] = {%s};\n" %
                ", ".join('"%s"' % n for n in names))
        f.write("#define VK_D3D9_IFACE_COUNT %d\n" % len(names))
        f.write("#ifndef VK_D3D9_VT_PAD\n#define VK_D3D9_VT_PAD %d // vtable entries past the last slot the "
                "file names (see vk_d3d9_missing)\n#endif\n\n" % VT_PAD)
        for ii, iface in enumerate(names):
            top = max(int(s) for s in ifs[iface]["slots"]) + 1
            f.write("#define VK_D3D9_VT_%d_SLOTS %d // %s: slots the file names (the vtable holds %d more)\n"
                    % (ii, top, iface, VT_PAD))
        f.write("\nstatic const struct vk_d3d9_slot_row vk_d3d9_slot_rows[] = {\n")
        for r in rows:
            f.write("  { %d, %d, %d, %d, %d, %d, %d, \"%s\" }, // %s::%s%s\n" %
                    (r["iface"], r["slot"], 1 if r["proven"] else 0, 1 if r["hand"] else 0,
                     1 if r["real"] else 0, r["obj"], max(r["objIdx"], 0), r["method"], r["iface_name"],
                     r["method"], "" if r["proven"] else " (not proven)"))
        f.write("};\n")
        f.write("#define VK_D3D9_ROW_COUNT %d\n\n" % len(rows))
        f.write("// The entry a vtable slot takes: a hand-written answer in vk_d3d9.c, the generated\n"
                "// counted stub for that row (vk_d3d9_stubs.inc, included once by vk_d3d9.c), or - for a\n"
                "// slot the boundary file names no method for - the E_NOTIMPL answer.\n")
        for r in rows:
            if r["hand"]:
                f.write("#define VK_D3D9_FN_%d_%d %s // %s, arity %d\n" %
                        (r["iface"], r["slot"], hand_fn(r), r["ret"], r["arity"]))
            else:
                f.write("#define VK_D3D9_FN_%d_%d vk_d3d9_stub_%d_%d // %s, arity %d\n" %
                        (r["iface"], r["slot"], r["iface"], r["slot"], r["ret"], r["arity"]))
        listed = {}
        for r in rows:
            listed.setdefault(r["iface"], set()).add(r["slot"])
        for ii, iface in enumerate(names):
            named = max(int(x) for x in ifs[iface]["slots"]) + 1
            for slot in range(named + VT_PAD):
                if slot not in listed.get(ii, set()):
                    f.write("#define VK_D3D9_FN_%d_%d vk_d3d9_miss_%d_%d // %s\n" %
                            (ii, slot, ii, slot,
                             "the file names no method here" if slot < named else
                             "past the last slot the file names"))
        f.write("\n// The vtables of the interfaces the file describes (vk_d3d9_vtables.inc): every slot in\n"
                "// vtable order (IUnknown first), one entry per slot, so the object the engine gets is the\n"
                "// shape the file says it is.\n")
        f.write("\n#endif // %s\n" % guard)

    if out_inc:
        with open(out_inc, "w") as f:
            f.write("// IW4x-32: GENERATED by %s - do not edit.\n"
                    "// One counted stub per vtable slot that vk_d3d9.c does not answer itself. The arity is\n"
                    "// the boundary file's signature: %s #included once, inside the device object.\n"
                    % (tool, arity_note))
            for index, r in enumerate(rows):
                if r["hand"]:
                    continue
                args = ", ".join("void* a%d" % i for i in range(r["arity"]))
                list_ = ", ".join("a%d" % i for i in range(r["arity"])) or "0"
                f.write("static void*%s vk_d3d9_stub_%d_%d(void* self%s)\n{\n"
                        "  void* argv[%d] = {%s};\n\n  return vk_d3d9_stub_call(%d, self, argv);\n}\n\n" %
                        (dec, r["iface"], r["slot"], (", " + args) if r["arity"] else "",
                         max(r["arity"], 1), " " + list_ + " ", index))
            # a slot the file names no method for - a gap inside the range it describes, or past its
            # end (VT_PAD): the E_NOTIMPL answer, taking only self like every COM method, and naming
            # the interface and the slot number because the file gives it no method name. Guarded by
            # the same define the vtables use, so the -DVK_D3D9_VT_PAD=0 build (the refusal test's bad
            # case) does not carry 200 unused functions.
            f.write("#if VK_D3D9_VT_PAD > 0\n")
            for ii, iface in enumerate(names):
                named = max(int(x) for x in ifs[iface]["slots"]) + 1
                for slot in range(named + VT_PAD):
                    if slot not in listed.get(ii, set()):
                        f.write("static void*%s vk_d3d9_miss_%d_%d(void* self)\n"
                                "{\n  return vk_d3d9_missing(%d, %d, self);\n}\n\n" %
                                (dec, ii, slot, ii, slot))
            f.write("#endif\n")
    if out_vt:
        with open(out_vt, "w") as f:
            f.write("// IW4x-32: GENERATED by %s - do not edit.\n"
                    "// The vtable of every interface %s describes, in\n"
                    "// vtable order (IUnknown first). Each entry is the hand-written answer named in\n"
                    "// vk_d3d9_slots.h, the generated counted stub, or the E_NOTIMPL answer for a slot the\n"
                    "// file names no method for. #included once, inside the device object.\n"
                    % (tool, ref_name))
            # the answers this file writes by hand: declared here (the signature types are the ones
            # vk_d3d9.c spells them with) so the vtable arrays below can name them.
            f.write("// ---- the hand-written answers, declared from the file's own signatures ----\n")
            seen = set()
            for r in rows:
                if not r["hand"] or hand_fn(r) in seen:
                    continue
                seen.add(hand_fn(r))
                sig = r["sig"]
                inner = sig[sig.index("(") + 1:sig.rindex(")")]
                args = [cvt(a.strip()) for a in inner.split(",")] if inner.strip() and inner.strip() != "void" else []
                f.write("static %s%s %s(void* self%s);\n" %
                        (RET.get(r["ret"], "HRESULT"), dec, hand_fn(r),
                         (", " + ", ".join(args)) if args else ""))
            f.write("\n")
            # the vtable IS an array of void* - that is where COM puts it, and struct vk_object keeps
            # it as one - while every entry of it is a function. Microsoft's compiler calls that
            # conversion C4152 at warning level 4 and this build takes warnings as errors, and there is
            # no spelling of a vtable that does not convert: push it for these arrays only.
            if x64:
                f.write("#ifdef _MSC_VER\n#pragma warning(push)\n"
                        "#pragma warning(disable : 4152) // a COM vtable is void*, its entries are functions\n"
                        "#endif\n\n")
            for ii, iface in enumerate(names):
                named = max(int(x) for x in ifs[iface]["slots"]) + 1
                f.write("static void* vk_d3d9_vtable_%d[] = {\n" % ii)
                for s0 in range(named):
                    f.write("  %s, // %d %s\n" % ("VK_D3D9_FN_%d_%d" % (ii, s0), s0,
                                                  ifs[iface]["slots"][str(s0)]["method"] if str(s0) in ifs[iface]["slots"] else ""))
                f.write("#if VK_D3D9_VT_PAD > 0\n")
                for s0 in range(named, named + VT_PAD):
                    f.write("  VK_D3D9_FN_%d_%d, // %d past the last slot the file names: E_NOTIMPL\n"
                            % (ii, s0, s0))
                f.write("#endif\n")
                f.write("}; // %s\n\n" % iface)
            f.write("static void** vk_d3d9_vtables[] = {\n")
            for ii, iface in enumerate(names):
                f.write("  vk_d3d9_vtable_%d, // %s\n" % (ii, iface))
            f.write("};\n")
            f.write("#define VK_D3D9_VTABLE_COUNT %d\n" % len(names))
            if x64:
                f.write("\n#ifdef _MSC_VER\n#pragma warning(pop)\n#endif\n")

    if out_answers:
        with open(out_answers, "w") as f:
            f.write("// IW4x-32: GENERATED by %s --answers - do not edit.\n"
                    "// The rows HAND marks, defined for the x64 build, which does not carry\n"
                    "// src/backend/vk_d3d9.c yet (step 1 draws nothing: see iw4x32/vkrender/README.md).\n"
                    "// Each answer hands its row and every argument, packed into argv, to one\n"
                    "// dispatcher: vk_d3d9_hand_row lives in iw4x32/vkrender/src/vkrender_device.c and\n"
                    "// it is where step 1 answers - so a call reaches code of ours that NAMES the row\n"
                    "// instead of running an answer this tree has not ported, and a call step 2 has to\n"
                    "// answer for real shows up in the log before it shows up as a broken frame.\n"
                    "// argv carries the pointers as they are, a u32/BOOL as its value in a pointer slot\n"
                    "// (vk_d3d9_arg_u32 reads it back) and a float as its bits (vk_d3d9_arg_float),\n"
                    "// because the parameter types here are the CALLER's: a float arrives in an xmm\n"
                    "// register, so the answer has to name it as a float and only the packing is ours.\n"
                    "// The three COM base methods are never written here: the device object answers\n"
                    "// those itself, because a refcount is not a per-row answer.\n"
                    "// vk_d3d9_hand_row, vk_d3d9_bits and the argv readers are in\n"
                    "// iw4x32/vkrender/src/vkrender_device.h.\n" % tool)
            seen = set()
            for index, r in enumerate(rows):
                fn = hand_fn(r)
                if not r["hand"] or fn in seen or r["method"] in IUNKNOWN:
                    continue
                seen.add(fn)
                inner = r["sig"][r["sig"].index("(") + 1:r["sig"].rindex(")")]
                args = [cvt(a) for a in inner.split(",")] if inner.strip() and inner.strip() != "void" else []
                decl = ", ".join(["void* self"] + ["%s a%d" % (t, i) for i, t in enumerate(args)])
                ret = RET.get(r["ret"], "HRESULT")
                # how one parameter travels into argv: the type cvt() gave it decides the cast, so the
                # answer keeps the caller's signature and the packing stays in one place
                pack = {"void*": "a%d", "const void*": "a%d", "u32": "(void*)(uintptr_t)a%d",
                        "int": "(void*)(uintptr_t)a%d", "float": "vk_d3d9_bits(a%d)"}
                argv = ", ".join(pack.get(t, "a%d") % i for i, t in enumerate(args)) or "0"
                f.write("static %s%s %s(%s)\n{\n" % (ret, dec, fn, decl))
                f.write("  void* argv[%d] = {%s};\n\n" % (max(len(args), 1), argv))
                if ret == "void":
                    f.write("  (void)vk_d3d9_hand_row(%d, self, argv);\n}\n\n" % index)
                else:
                    # the dispatcher answers in a pointer, so an integer answer leaves one on x64:
                    # straight through that is C4311 (pointer truncation), and this build takes
                    # warnings as errors. uintptr_t is the wide enough pair of shoes.
                    f.write("  return (%s)%svk_d3d9_hand_row(%d, self, argv);\n}\n\n" %
                            (ret, "(uintptr_t)" if x64 else "", index))
    print("gen_vk_d3d9_slots: %s, %d interface(s), %d row(s) - %d proven, %d hand-answered%s" %
          (abi, len(names), len(rows), sum(1 for r in rows if r["proven"]),
           sum(1 for r in rows if r["hand"]),
           "" if not out_answers else ", %d answer(s) written" % len(seen)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
