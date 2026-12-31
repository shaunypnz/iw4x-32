#!/usr/bin/env python3
"""IW4x-32: rebuild the D3D9 vtables in iw4x32/reference/vulkan_boundary.json from the SDK header.

Why this exists (measured, box run n17946463561738274): the boundary file's per-interface slot
numbers were written by hand and drift. Every interface that derives from IDirect3DResource9 listed
its inheritance chain TWICE - IDirect3DSurface9::LockRect at slot 24 where the vtable the engine
compiles against puts it at 13, IDirect3DTexture9::LockRect at 47 instead of 19, and so on for eight
of the seventeen interfaces. A vtable built from those numbers answers the engine's call on slot 19
with the method the file wrote at 19 (GetPriority) and leaves LockRect unreachable.

The authority is deps/dxsdk/Include/d3d9.h - the same header the fork's D3D9 hook table and the DLL
are built against, so its declaration order IS the vtable the game's `call [reg+0xNN]` sites index.
This script rewrites every interface's slots from that header: slot = the index in the header's
declaration order, method = the declared name, signature = "<return> <Name>(<args>)" as declared,
arity = the declared parameter count. A slot the old file had in another place keeps whatever the
scan marked for that method name (`proven`), because the scan marks calls by name.

Usage: python3 iw4x32/native/tools/make_vk_boundary_vtables.py            # check only
       python3 iw4x32/native/tools/make_vk_boundary_vtables.py --write    # rewrite the file
"""

import json
import os
import re
import sys

HERE = os.path.dirname(os.path.realpath(__file__))
IW4X32 = os.path.realpath(os.path.abspath(os.path.join(HERE, "..", "..")))


def find_header(start):
    """The d3d9.h of this checkout: walk up from the private native tree until deps/ shows up.
    The worktree, the client checkout and the private tree all sit at different depths, so the path
    is found, not hard-coded (and never a system d3d9.h - the fork builds against this one)."""
    d = start
    for _ in range(8):
        cand = os.path.join(d, "deps", "dxsdk", "Include", "d3d9.h")
        if os.path.exists(cand):
            return os.path.realpath(cand)
        d = os.path.dirname(d)
    return None


HEADER = find_header(IW4X32) or find_header(os.getcwd())
BOUNDARY = os.path.realpath(os.path.join(IW4X32, "reference", "vulkan_boundary.json"))

# The interfaces the loader's D3D9 objects cover. IDirect3D9Ex/IDirect3DDevice9Ex and the other Ex
# interfaces are NOT here: the engine asks for the plain D3D9 vtables (its CreateDevice is slot 16 of
# IDirect3D9, not the Ex one), and their extra slots would shift every index after them.
INTERFACES = [
    "IDirect3D9", "IDirect3DDevice9", "IDirect3DSwapChain9", "IDirect3DResource9",
    "IDirect3DBaseTexture9", "IDirect3DTexture9", "IDirect3DVolumeTexture9", "IDirect3DCubeTexture9",
    "IDirect3DSurface9", "IDirect3DVolume9", "IDirect3DVertexBuffer9", "IDirect3DIndexBuffer9",
    "IDirect3DVertexDeclaration9", "IDirect3DVertexShader9", "IDirect3DPixelShader9",
    "IDirect3DQuery9", "IDirect3DStateBlock9",
]


def _close(s, i):
    depth = 0
    q = i
    while True:
        if s[q] == "(":
            depth += 1
        elif s[q] == ")":
            depth -= 1
            if depth == 0:
                return q
        q += 1


def _strip_this(parts):
    """d3d9.h declares C++-style: `(THIS)` for no arguments, `(THIS_ a, b)` otherwise. THIS_ is not a
    parameter of the vtable entry - self already is - so it is dropped before the arity is counted."""
    if parts and parts[0].startswith("THIS"):
        first = re.sub(r"^THIS_?\s*", "", parts[0]).strip()
        if first:
            parts[0] = first
        else:
            parts.pop(0)
    return [p for p in parts if p and p != "void"]


def _split(inner):
    depth = 0
    cur = ""
    parts = []
    for ch in inner:
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(cur.strip())
            cur = ""
        else:
            cur += ch
    parts.append(cur.strip())
    return [p for p in parts if p and p != "void"]


def vtable(header_text, iface):
    """[(slot, method, signature, argc)] exactly as d3d9.h declares the interface."""
    start = header_text.index("DECLARE_INTERFACE_(%s," % iface)
    end = header_text.index("\n};\n", start)
    body = header_text[start:end]
    out = []
    for m in re.finditer(r"STDMETHOD(?:_V)?\((\w+)\)|STDMETHOD_\(\s*(\w+)\s*,\s*(\w+)\s*\)", body):
        name = m.group(1) or m.group(3)
        ret = m.group(2)  # set only by the STDMETHOD_(type, Name) form
        if not ret:
            ret = body[max(body.rfind("\n", 0, m.start()), body.rfind(";", 0, m.start())) + 1:m.start()].strip()
        # the argument list is the paren group that follows the macro's own closing paren
        p0 = body.index("(", m.end() - 1)
        q = _close(body, p0)
        args = _strip_this(_split(re.sub(r"\s+", " ", body[p0 + 1:q]).strip()))
        sig = re.sub(r"\s+", " ", "%s %s(%s)" % (ret, name, ", ".join(args))).strip()
        out.append((len(out), name, sig, len(args)))
    return out


def main():
    write = "--write" in sys.argv
    header = open(HEADER, encoding="utf-8", errors="replace").read()
    doc = json.load(open(BOUNDARY, encoding="utf-8"))
    refs = doc.get("interfaces", {})
    moved = 0
    renamed = 0
    for iface in INTERFACES:
        vt = vtable(header, iface)
        old = refs.get(iface, {}).get("slots", {})
        byName = {}
        for k, e in old.items():
            if e.get("method"):
                byName.setdefault(e["method"], e)
        fresh = {}
        for slot, name, sig, argc in vt:
            prev = byName.get(name)
            row = {"method": name, "signature": sig, "argc": argc}
            if prev and prev.get("proven"):
                row["proven"] = prev["proven"]
            if prev:
                for key in ("note", "sites"):
                    if key in prev:
                        row[key] = prev[key]
            if prev and old.get(str(slot)) and old[str(slot)].get("method") not in (None, name):
                moved += 1
                print("  %-22s slot %-3s %s (the file had %s there)" % (iface, slot, name,
                                                                        old[str(slot)]["method"]))
            fresh[str(slot)] = row
        extra = sorted(set(byName) - {x[1] for x in vt})
        if extra:
            renamed += len(extra)
            print("  %-22s the file names methods the header does not declare: %s"
                  % (iface, ", ".join(extra)))
        pack = refs.setdefault(iface, {})
        pack["slots"] = fresh
        pack["vtable_slots"] = len(vt)
        pack["vtable_from"] = "deps/dxsdk/Include/d3d9.h"
    doc["vtables"] = {
        "source": "deps/dxsdk/Include/d3d9.h (the header the fork's D3D9 hook table builds against)",
        "why": "slot = declaration index in that header; the game's call sites index the same order",
        "slots": {i: len(vtable(header, i)) for i in INTERFACES},
    }
    if write:
        tmp = BOUNDARY + ".new"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(doc, f, indent=1, sort_keys=False)
            f.write("\n")
        os.replace(tmp, BOUNDARY)  # a new file, never a write into a hard-linked copy
        print("wrote %s (%d interface(s) renumbered from the header, %d slot(s) moved)"
              % (BOUNDARY, len(INTERFACES), moved))
    else:
        print("checked: %d interface(s), %d slot(s) the file had in another place"
              % (len(INTERFACES), moved))
    return 0


if __name__ == "__main__":
    sys.exit(main())
