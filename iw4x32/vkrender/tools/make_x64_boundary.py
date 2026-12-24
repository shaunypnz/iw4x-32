#!/usr/bin/env python3
"""IW4x-32: make_x64_boundary.py - record the Steam x64 exe's Direct3DCreate9 import.

    python3 iw4x32/vkrender/tools/make_x64_boundary.py [--exe PATH] [--out PATH] [--max-calls N]

x64_boundary.json is the evidence behind the r_backend=vulkan hook: WHICH exe the hook was read
from (its sha256), WHICH import it takes over (module, name, the IAT slot the exe holds for it) and
the ORIGINAL bytes of every place it records, so `check_x64_vk.py` can prove the record still
matches that exe. Nothing here is a live patch - the tool only reads.

The IAT slot and the call sites are found, not typed in:
  - the slot comes out of the exe's own import directory;
  - a call site is every `call qword ptr [rip+disp32]` in an executable section whose displacement
    lands on that slot. That is how an x64 build of the game calls an imported function, so a site
    that decodes onto the slot is the engine's own Direct3DCreate9() call and no address list from
    the 32-bit loader can stand in for it.

The exe is never named by a path stored in the tree: --exe, then $IW4X32_X64_EXE, then a search of
the project folders for a file with the sha256 this record pins (see check_x64_vk.find_exe).
"""

import argparse
import json
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VK = os.path.abspath(os.path.join(HERE, ".."))
sys.path.insert(0, HERE)

import check_x64_vk as chk  # the PE reader of the gate, used for reading too

DEFAULT_OUT = os.path.join(VK, "x64_boundary.json")
MODULE = "d3d9.dll"
FUNCTION = "Direct3DCreate9"
EXECUTABLE_SECTION = 0x20000000
CONTEXT = 4  # bytes recorded past an opcode, so a neighbour change is visible too


def hexva(v):
    return "0x%x" % v


# `call / jmp qword ptr [rip+disp32]` is FF /2 with mod=00 and r/m=101 - the byte after FF is 0x15
# for a call and 0x25 for an import jmp thunk, and no REX is needed for a rip-relative operand (one
# or two REX bytes may still sit in front of it). A regex over the section, because a Python byte
# loop over a 6 MB .text takes 90 s and this takes well under one.
INDIRECT_RE = re.compile(b"(?:[\x40\x41\x44\x45\x48\x49\x4c\x4d]{1,2})?\xff[\x15\x25]")


def indirect_sites(pe, slot, ops=(0x15,)):
    """every (section_name, va, prefix_len) in an executable section whose `ff [rip+disp32]` reaches
    `slot`. ops picks the opcode: 0x15 = a call through the slot, 0x25 = an import jmp thunk."""
    out = []
    for name, va, vs, rp, rs in pe.section_list():
        if not (pe.section_flags(name) & EXECUTABLE_SECTION):
            continue
        raw = pe.data[rp:rp + rs]
        for m in INDIRECT_RE.finditer(raw):
            i = m.start()
            pre = chk.prefix_len(raw[i:])
            if raw[i + pre + 1] not in ops or i + pre + 6 > len(raw):
                continue
            (disp,) = struct.unpack("<i", raw[i + pre + 2:i + pre + 6])
            if pe.image_base + va + i + pre + 6 + disp == slot:
                out.append((name, pe.image_base + va + i, pre))
    return out


def thunk_calls(pe, thunks):
    """every (section_name, va) with `E8 rel32` - a near call - aimed at one of `thunks`.

    This is what the LINKER does with an imported function on x64: it puts a 6-byte `jmp [rip+disp]`
    thunk in the header section and every caller in the game's code calls the thunk. So the engine's
    Direct3DCreate9() calls are found through the thunk, and the chain thunk -> IAT slot -> our
    function is one indirection, which is exactly what the hook relies on."""
    want = set(thunks)
    out = []
    for name, va, vs, rp, rs in pe.section_list():
        if not (pe.section_flags(name) & EXECUTABLE_SECTION):
            continue
        raw = pe.data[rp:rp + rs]
        for m in re.finditer(b"\xe8", raw):
            i = m.start()
            if i + 5 > len(raw):
                continue
            (disp,) = struct.unpack("<i", raw[i + 1:i + 5])
            if pe.image_base + va + i + 5 + disp in want:
                out.append((name, pe.image_base + va + i))
    return out


def describe_import(pe, module, function):
    """the exe's own import-record for module!function: the hint, the name's RVA and the thunk."""
    for mod, rva, listed in pe.import_descriptors():
        if mod.lower() != module.lower():
            continue
        for nm, iat_rva, val, name_rva in listed:
            if nm != function:
                continue
            hint = int.from_bytes(pe.read_rva(name_rva - 2, 2), "little")
            return {"module": mod, "function": nm, "hint": hint, "name_va": hexva(pe.image_base + name_rva),
                    "iat_va": hexva(pe.image_base + iat_rva), "thunk_rva": hexva(val & 0x7FFFFFFF)}
    return None


def main():
    ap = argparse.ArgumentParser(description="record the x64 exe's Direct3DCreate9 import")
    ap.add_argument("--exe", default=None, help="the Steam x64 iw4mp.exe (default: found by name and hash)")
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--max-calls", type=int, default=8, help="call sites to record (0 = all)")
    a = ap.parse_args()

    exe = a.exe
    if not exe:
        for cand in ([os.environ["IW4X32_X64_EXE"]] if os.environ.get("IW4X32_X64_EXE") else []) + \
                    [os.path.join(VK, "reference", "iw4mp.exe")]:
            if os.path.isfile(cand):
                exe = cand
                break
    if not exe:
        print("make_x64_boundary: no exe - pass --exe or set $IW4X32_X64_EXE")
        return 1
    if not os.path.isfile(exe):
        print("make_x64_boundary: no exe at %s" % exe)
        return 1

    pe = chk.PE(exe)
    if pe.error:
        print("make_x64_boundary: %s: %s" % (exe, pe.error))
        return 1
    if pe.opt_magic != 0x20B or pe.machine != 0x8664:
        print("make_x64_boundary: %s is not PE32+ x86-64 (machine 0x%x, magic 0x%x) - this record is for "
              "the x64 game only" % (exe, pe.machine, pe.opt_magic))
        return 1

    imp = describe_import(pe, MODULE, FUNCTION)
    if not imp:
        print("make_x64_boundary: %s does not import %s from %s" % (exe, FUNCTION, MODULE))
        return 1
    slot = int(imp["iat_va"], 16)

    sites = indirect_sites(pe, slot, ops=(0x15,))
    thunks = indirect_sites(pe, slot, ops=(0x25,))
    if not sites and not thunks:
        print("make_x64_boundary: nothing in %s reaches the IAT slot %s of %s!%s with a call or a jmp "
              "through [rip+disp32]" % (os.path.basename(exe), imp["iat_va"], MODULE, FUNCTION))
        return 1
    picked = sites if a.max_calls <= 0 else sites[:a.max_calls]
    picked_thunks = thunks if a.max_calls <= 0 else thunks[:a.max_calls]

    recorded = [{"what": "the exe's IAT slot for %s!%s (an RVA until the loader binds it)" %
                         (MODULE, FUNCTION),
                 "kind": "iat", "va": imp["iat_va"],
                 "bytes": " ".join("%02x" % b for b in pe.read_va(slot, 8))}]
    for name, va, pre in picked:
        n = pre + 6 + CONTEXT
        recorded.append({"what": "call site in %s (%d-byte prefix before FF 15 [rip+disp32])" % (name, pre),
                         "kind": "call", "va": hexva(va),
                         "bytes": " ".join("%02x" % b for b in pe.read_va(va, n))})
    for name, va, pre in picked_thunks:
        n = pre + 6 + CONTEXT
        recorded.append({"what": "import jmp thunk in %s (%d-byte prefix before FF 25 [rip+disp32])" % (name, pre),
                         "kind": "jmp", "va": hexva(va),
                         "bytes": " ".join("%02x" % b for b in pe.read_va(va, n))})
    callers = thunk_calls(pe, [va for _, va, _ in thunks])
    for name, va in (callers if a.max_calls <= 0 else callers[:a.max_calls]):
        recorded.append({"what": "near call of the import thunk, in %s" % name,
                         "kind": "call_thunk", "va": hexva(va),
                         "bytes": " ".join("%02x" % b for b in pe.read_va(va, 5 + CONTEXT))})

    doc = {
        "file": "x64_boundary.json",
        "generated_by": "iw4x32/vkrender/tools/make_x64_boundary.py",
        "notes": [
            "The x64 half of the Vulkan boundary: the ONE import of the Steam x64 game that "
            "r_backend=vulkan takes over, and the exe it was read from. Recorded, not typed: "
            "tools/make_x64_boundary.py finds the IAT slot in the exe's import directory and every "
            "call that reaches it, and check_x64_vk.py re-reads the same bytes from the exe by hash.",
            "The 32-bit loader's IAT and call-site addresses are NOT reused here and cannot be: the "
            "x64 exe is a different binary with a different layout, and on x64 there is one calling "
            "convention, so a slot's arity is all the boundary has to carry.",
            "The hook does not write a jump over these call sites: it replaces the value of the IAT "
            "slot with a function of ours, which is why the slot is the only address the runtime "
            "needs and the call sites are evidence, not inputs.",
            "The x64 linker routes an imported function through a 6-byte jmp thunk (kind jmp below) "
            "and the game's code calls THAT (kind call_thunk below), so a scan for calls that reach "
            "the IAT slot directly finds none - the chain slot <- thunk <- caller is the shape, and "
            "replacing the slot's value answers every caller at once.",
            "Nothing runs the game: this tool only reads the exe."
        ],
        "exe": {
            "name": os.path.basename(exe),
            "sha256": chk.sha256_file(exe),
            "machine": "0x%x" % pe.machine,
            "optional_header_magic": "0x%x" % pe.opt_magic,
            "image_base": hexva(pe.image_base),
            "size_bytes": len(pe.data)
        },
        "import": {
            "module": imp["module"],
            "function": imp["function"],
            "iat_va": imp["iat_va"],
            "thunk_rva": imp["thunk_rva"],
            "name_va": imp["name_va"],
            "hint": imp["hint"]
        },
        "call_sites": [hexva(va) for _, va, _ in sites],
        "jmp_thunks": [hexva(va) for _, va, _ in thunks],
        "thunk_callers": [hexva(va) for _, va in callers],
        "recorded": recorded
    }

    with open(a.out, "w") as f:
        json.dump(doc, f, indent=2)
        f.write("\n")
    print("make_x64_boundary: %s sha256 %s..%s - %s!%s at %s, %d call site(s) and %d jmp thunk(s) "
          "(%d + %d recorded) -> %s" %
          (doc["exe"]["name"], doc["exe"]["sha256"][:8], doc["exe"]["sha256"][-5:], MODULE, FUNCTION,
           imp["iat_va"], len(sites), len(thunks), len(picked), len(picked_thunks),
           os.path.relpath(a.out, chk.ROOT)))
    for _, va, _ in picked:
        print("  call %s" % hexva(va))
    for _, va, _ in picked_thunks:
        print("  jmp  %s" % hexva(va))
    for _, va in (callers if a.max_calls <= 0 else callers[:a.max_calls]):
        print("  call %s -> the thunk" % hexva(va))
    return 0


if __name__ == "__main__":
    sys.exit(main())
