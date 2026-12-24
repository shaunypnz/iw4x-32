#!/usr/bin/env python3
# IW4x-32: check the D3D9 vtable slots the native loader calls against the SDK header's own method
# order - iw4x32/native/src/*.c reaches the device through `VT(obj, SLOT, name)(...)`, so a slot that is
# one off is not a compile error: it is a call into the NEIGHBOURING method.
#
#   python3 iw4x32/native/tools/check_d3d9_slots.py [--header deps/dxsdk/Include/d3d9.h]
#
# What happened on 2026-11-14 that this exists for: the resolve pass's `StretchRect` was slot 33, which
# is GetFrontBufferData; CreatePixelShader was 103, which is GetStreamSourceFreq; SetPixelShaderConstantF
# was 105 (GetIndices); CreateVertexShader was 31 (UpdateTexture). Every one of those answered
# D3DERR_INVALIDCALL, and a box run spent three rounds looking for a bug in the pass's rectangles,
# its textures and its shader byte code before anyone counted the slots. The loader's numbers are not
# derivable from anything in this repo, so the header's order is brought in and compared.
#
# Interface order is DECLARATION order in the SDK header, and the `#define IDirect3DDevice9_X(p,...)`
# wrappers follow it one per line: that list is the vtable. The Ex interface repeats the base methods and
# then adds its own, which is where DXVK's device (the Ex class even for a plain CreateDevice) gets its
# tail. A slot the loader calls that is not in the header at all is reported as unknown, not guessed.
import re
import sys
import os

HERE = os.path.dirname(os.path.abspath(__file__))
NATIVE = os.path.dirname(HERE)

# constant prefix -> the interface whose vtable it indexes
IFACES = {
    "DEV": "IDirect3DDevice9",
    "SURF": "IDirect3DSurface9",
    "TEX": "IDirect3DTexture9",
    "RES9": "IDirect3DResource9",
    "VB": "IDirect3DVertexBuffer9",
    "RES": "IUnknown",
}

# Names the constant does not spell out, with the reason. Each one is a place where the loader's own
# wording (kept because the code around it reads that way) differs from the method's real name.
ALIAS = {
    "DEV_SET_CONSTANT_F": "SetPixelShaderConstantF",  # the pass's only SetConstantF, on a pixel shader
    "DEV_GET_CREATION_PARAMETERS": "GetCreationParameters",
    "DEV_CREATE_ADDITIONAL_SWAP_CHAIN": "CreateAdditionalSwapChain",
    "DEV_SET_TRANSFORM": "SetTransform",
    "VB_GET_DESC": "GetDesc",  # the base vertex-buffer interface's GetDesc, not a texture's
}

UNKNOWN_OK = set()  # every constant must resolve; anything that does not is a bug to name


def method_order(header, iface):
    """The vtable order of one interface, from the header's wrapper #defines."""
    pat = re.compile(r"#define %s_(\w+)\(p[,)]" % iface)
    text = open(header, errors="replace").read()
    hits = [(m.start(), m.group(1)) for m in pat.finditer(text)]
    if not hits:
        return None
    blocks, cur, prev = [], [], None
    for off, n in hits:  # the header defines the C and the C++ wrappers: the longest run is the vtable
        if prev is not None and off - prev > 3000:
            blocks.append(cur)
            cur = []
        cur.append(n)
        prev = off
    blocks.append(cur)
    order = max(blocks, key=len)
    if iface == "IDirect3DDevice9":  # the Ex tail: the Ex interface repeats the base and adds its own
        ex = method_order(header, "IDirect3DDevice9Ex") or []
        seen = set(order[:119])
        order = order[:119] + [n for n in ex if n not in seen and not seen.add(n)]
    return order


def const_name_to_method(name, prefix):
    if name in ALIAS:
        return ALIAS[name]
    rest = name[len(prefix) + 1:] if name.startswith(prefix + "_") else name
    return "".join(w[:1].upper() + w[1:].lower() for w in rest.split("_"))


def main():
    header = None
    for cand in (sys.argv[1] if len(sys.argv) > 1 else "",
                 os.path.join(NATIVE, "..", "deps", "dxsdk", "Include", "d3d9.h"),
                 os.path.join(NATIVE, "..", "..", "deps", "dxsdk", "Include", "d3d9.h")):
        if cand and os.path.exists(cand):
            header = cand
            break
    if not header:
        print("d3d9 slots: SKIP - no deps/dxsdk/Include/d3d9.h in this checkout "
              "(the submodule carries it; nothing here is checked without it)")
        return 0
    orders, missing = {}, []
    for iface in set(list(IFACES.values()) + ["IDirect3DDevice9Ex", "IUnknown"]):
        if iface == "IUnknown":
            orders[iface] = ["QueryInterface", "AddRef", "Release"]
            continue
        o = method_order(header, iface)
        if o is None:
            missing.append(iface)
        else:
            orders[iface] = o
    if missing:
        print("d3d9 slots: SKIP - %s not in %s" % (", ".join(missing), header))
        return 0

    bad = checked = 0
    for src in sorted(os.listdir(os.path.join(NATIVE, "src"))):
        if not src.endswith((".c", ".h")):
            continue
        path = os.path.join(NATIVE, "src", src)
        for line in open(path, errors="replace"):
            m = re.match(r"\s*([A-Z0-9_]+)\s*=\s*(\d+),", line)
            if not m or "_" not in m.group(1):
                continue
            name, slot = m.group(1), int(m.group(2))
            prefix = name.split("_")[0]
            iface = IFACES.get(prefix)
            if iface is None or name in ("TK_DCL",):
                continue
            method = const_name_to_method(name, prefix)
            order = orders.get(iface)
            if order is None or method not in order:
                print("d3d9 slots: UNKNOWN %s (%s) in %s - %s has no method that name, so the slot "
                      "cannot be checked" % (name, iface, src, method))
                bad += 1
                continue
            checked += 1
            want = order.index(method)
            if want != slot:
                print("d3d9 slots: WRONG %s = %d in %s - %s::%s sits at %d; slot %d is %s"
                      % (name, slot, src, iface, method, want, slot,
                         order[slot] if slot < len(order) else "past the end"))
                bad += 1
    print("d3d9 slots: %d checked, %d wrong against %s" % (checked, bad, os.path.relpath(header, NATIVE)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
