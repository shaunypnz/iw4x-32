#!/usr/bin/env python3
"""IW4x-32: check_x64_vk.py - step 1 of the x64 Vulkan renderer, checked.

    python3 iw4x32/vkrender/tools/check_x64_vk.py [--dll PATH] [--exe PATH] [--self-test]

Step 1 is one claim: the x64 iw4x.dll holds OUR Vulkan renderer - our own IDirect3D9, answering the
exe's Direct3DCreate9 - and nothing of it leans on a D3D9 implementation. Three gates say that, one
line each (`x64vk <gate> ok|FAIL ...`); the exit code is 1 if any of them says FAIL:

  dll        build/bin/x64/Release/iw4x.dll is PE32+ x86-64, imports no module named like a dxvk and
             no d3d9 function the pristine r5423 x64 DLL does not import, and the renderer is really
             in it - its own marker string, so "the DLL built" cannot silently mean "the renderer was
             left out of the build".
  vtables    the GENERATED sources (src/vk_d3d9_slots.h, src/vk_d3d9_stubs.inc,
             src/vk_d3d9_vtables.inc) describe every interface of reference/vulkan_boundary.json and
             every one of its slots, in vtable order, with the arity the file's signature carries -
             and they are x64 code: one calling convention, no stdcall anywhere in them.
  x64        x64_boundary.json names the Steam x64 exe by sha256 and its Direct3DCreate9 import, and
             every original byte string it recorded is found at the VA it names in THAT exe - read
             through the exe's own sections, not through the file the gate is checking. The IAT slot
             is re-found in the exe by name, and the chain is decoded, not just compared: a recorded
             `jmp`/`call` has to land on that slot and a recorded `call_thunk` has to reach an address
             the file names as one of the import's thunks.

--self-test runs the gates against bad trees on purpose (a dropped slot, a swapped slot, a wrong
arity, a wrong method for a slot, a stdcall stub, a wrong exe hash, recorded bytes the exe does not
hold, a wrong IAT slot, recorded calls that reach no thunk of the import, a 32-bit DLL, a dxvk import,
a d3d9 import the baseline does not have, a DLL without the renderer) and exits 1 unless every one is
refused - with the tree as it stands as the control in the same run. A gate that cannot see a bad case
says nothing about a good one.

The exe and the pristine DLL are found by hash, never by a path written into the tree: --exe /
$IW4X32_X64_EXE / a search of the project folders for an iw4mp.exe with the recorded hash.

"""

import argparse
import glob
import hashlib
import io
import json
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
VK = os.path.abspath(os.path.join(HERE, ".."))
ROOT = os.path.abspath(os.path.join(VK, "..", ".."))

GEN_H = os.path.join(VK, "src", "vk_d3d9_slots.h")
GEN_STUBS = os.path.join(VK, "src", "vk_d3d9_stubs.inc")
GEN_VT = os.path.join(VK, "src", "vk_d3d9_vtables.inc")
BOUNDARY = os.path.join(VK, "reference", "vulkan_boundary.json")
X64_BOUNDARY = os.path.join(VK, "x64_boundary.json")
DLL_DEFAULT = os.path.join(ROOT, "build", "bin", "x64", "Release", "iw4x.dll")

# The x64 baseline: the fork's r5423 x64 DLL, built from this branch's base with no renderer in it.
# The CHECK names its sha256, so reading some other DLL is not this check.
PRISTINE_NAME = "iw4x-r5423-x64.dll"
PRISTINE_SHA256 = "5d93ecb18ae0c7c4b56c8edb684796ebd12c1d219c070be16b4378842cefa579"

# What says "the renderer is in this binary": one string only its sources carry (vkrender_hook.c).
MARKER = b"IW4x32-vkrender-x64"

# The generated files are x64: one calling convention, so no per-slot decoration. Any of these in
# them means the generator ran in its x86 mode, or someone hand-edited the generated output.
X86_ABI_TOKENS = ("__stdcall", "WINAPI", "_stdcall", "__cdecl")

IMAGE_DIRECTORY_ENTRY_IMPORT = 1


# --------------------------------------------------------------------- the PE reading every gate needs
# Written here rather than imported: the gate runs with nothing installed, and it has to read both an
# import table and raw bytes at a virtual address - of a DLL and of an exe.

class PE:
    def __init__(self, path):
        self.path = path
        self.data = open(path, "rb").read()
        self.machine = None
        self.opt_magic = None
        self.image_base = None
        self.sections = []          # (virtual_address, virtual_size, raw_pointer, raw_size)
        self.sec_info = []          # (name, virtual_address, virtual_size, raw_pointer, raw_size, flags)
        self.imports = {}           # module -> [(function, iat_rva)]
        self.imp_detail = []        # [(module, name_rva, [(function, iat_rva, thunk_value, name_rva)])]
        self.error = None
        try:
            self._parse()
        except Exception as e:      # a truncated or bogus PE is a refusal, not a traceback
            self.error = "%s: %s" % (type(e).__name__, e)

    def _off(self, rva):
        for va, vs, rp, rs in self.sections:
            if va <= rva < va + max(vs, rs):
                return rp + (rva - va)
        return None

    def read_rva(self, rva, n):
        off = self._off(rva)
        return None if off is None else self.data[off:off + n]

    def read_va(self, va, n):
        if self.image_base is None or va < self.image_base:
            return None
        return self.read_rva(va - self.image_base, n)

    def _cstr(self, rva, limit=256):
        raw = self.read_rva(rva, limit)
        if not raw:
            return None
        return raw.split(b"\0", 1)[0].decode("latin-1")

    def _parse(self):
        d = self.data
        if len(d) < 0x40 or d[:2] != b"MZ":
            self.error = "not an MZ file"
            return
        (pe_off,) = struct.unpack_from("<I", d, 0x3C)
        if pe_off + 24 > len(d) or d[pe_off:pe_off + 4] != b"PE\0\0":
            self.error = "no PE signature"
            return
        (self.machine, nsec, _, _, _, opt_size, _) = struct.unpack_from("<HHIIIHH", d, pe_off + 4)
        opt = pe_off + 24
        (self.opt_magic,) = struct.unpack_from("<H", d, opt)
        pe32plus = self.opt_magic == 0x20B
        # ImageBase: the 8 bytes at optional-header offset 24 on PE32+, the 4 at 28 on PE32 (offset 48
        # is SizeOfHeaders - reading it made every VA this file worked with wrong, 2026-11-29).
        self.image_base = struct.unpack_from("<Q", d, opt + 24)[0] if pe32plus \
            else struct.unpack_from("<I", d, opt + 28)[0]
        sec_off = opt + opt_size
        for i in range(nsec):
            name = d[sec_off + i * 40:sec_off + i * 40 + 8].split(b"\0", 1)[0].decode("latin-1")
            (vs, va, rs, rp) = struct.unpack_from("<IIII", d, sec_off + i * 40 + 8)
            (flags,) = struct.unpack_from("<I", d, sec_off + i * 40 + 36)
            self.sections.append((va, vs, rp, rs))
            self.sec_info.append((name, va, vs, rp, rs, flags))
        dd = opt + (112 if pe32plus else 96)
        (imp_rva, _) = struct.unpack_from("<II", d, dd + IMAGE_DIRECTORY_ENTRY_IMPORT * 8)
        if not imp_rva:
            return
        ordinal_flag = 1 << 63 if pe32plus else 1 << 31
        thunk = 8 if pe32plus else 4
        fmt = "<Q" if pe32plus else "<I"
        for i in range(256):                        # the import directory ends on a zero entry
            ent = self.read_rva(imp_rva + i * 20, 20)
            if not ent or ent == b"\0" * 20:
                break
            (ilt, _, _, name_rva, first_thunk) = struct.unpack("<IIIII", ent)
            mod = self._cstr(name_rva & 0x7FFFFFFF)
            if not mod:
                continue
            table = ilt or (first_thunk & 0x7FFFFFFF)   # bound imports carry no ILT
            listed, detail = [], []
            for j in range(8192):
                raw = self.read_rva(table + j * thunk, thunk)
                if not raw:
                    break
                val = struct.unpack(fmt, raw)[0]
                if val == 0:
                    break
                iat_rva = (first_thunk & 0x7FFFFFFF) + j * thunk
                if val & ordinal_flag:
                    listed.append(("ordinal%d" % (val & 0xFFFF), iat_rva))
                    detail.append(("ordinal%d" % (val & 0xFFFF), iat_rva, val, 0))
                    continue
                nm = self._cstr((val & 0x7FFFFFFF) + 2)   # the hint is the u16 in front of the name
                if nm:
                    listed.append((nm, iat_rva))
                    detail.append((nm, iat_rva, val, (val & 0x7FFFFFFF) + 2))
            self.imports[mod] = listed
            self.imp_detail.append((mod, name_rva, detail))

    def section_list(self):
        """[(name, virtual_address, virtual_size, raw_pointer, raw_size)] - what a reader that walks the
        file by section needs (make_x64_boundary.py scans the executable ones for call sites)."""
        return [(n, va, vs, rp, rs) for (n, va, vs, rp, rs, _) in self.sec_info]

    def section_flags(self, name):
        for (n, _, _, _, _, flags) in self.sec_info:
            if n == name:
                return flags
        return 0

    def import_descriptors(self):
        """[(module, name_rva, [(function, iat_rva, thunk_value, name_rva)])] - the import directory as
        read, for a tool that needs the hint or the thunk of one named function."""
        return self.imp_detail

    def module_names(self):
        return sorted(self.imports)

    def d3d9_imports(self):
        """the functions imported from a d3d9 module (d3d9.dll and the d3d9_xx redistributables)."""
        out = set()
        for mod, listed in self.imports.items():
            if mod.lower().startswith("d3d9"):
                out.update(nm for nm, _ in listed)
        return out

    def iat_slot(self, module, function):
        """the VA of this exe's IAT slot for module!function, or None."""
        for mod, listed in self.imports.items():
            if mod.lower() == module.lower():
                for nm, rva in listed:
                    if nm == function:
                        return self.image_base + rva
        return None


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def find_pristine():
    """the baseline DLL: an explicit setting, then the project's task-runs, matched by hash."""
    cands = []
    if os.environ.get("IW4X32_PRISTINE_DLL"):
        cands.append(os.environ["IW4X32_PRISTINE_DLL"])
    home = os.environ.get("HOME", "")
    cands += glob.glob(os.path.join(home, "Projects", "*", "task-runs", "x64-baseline", "pristine", PRISTINE_NAME))
    cands += glob.glob(os.path.join(home, "Projects", "*", "task-runs", "*", PRISTINE_NAME))
    for c in cands:
        if os.path.isfile(c) and sha256_file(c) == PRISTINE_SHA256:
            return c
    return None


def find_exe(want_sha, cache={}):
    """the exe x64_boundary.json pins: $IW4X32_X64_EXE, else a search by hash (never a stored path)."""
    if want_sha in cache:
        return cache[want_sha]
    cands = []
    if os.environ.get("IW4X32_X64_EXE"):
        cands.append(os.environ["IW4X32_X64_EXE"])
    cands.append(os.path.join(VK, "reference", "iw4mp.exe"))
    home = os.environ.get("HOME", "")
    cands += sorted(glob.glob(os.path.join(home, "Projects", "*", "iw4mp.exe")))
    cands += sorted(glob.glob(os.path.join(home, "Projects", "*", "*", "iw4mp.exe")))
    found = None
    for c in cands:
        if os.path.isfile(c) and sha256_file(c) == want_sha:
            found = c
            break
    cache[want_sha] = found
    return found


def say(ok, gate, detail):
    print("x64vk %s %s %s" % (gate, "ok" if ok else "FAIL", detail))
    return ok


# ------------------------------------------------------------------------------- gate: the built DLL

def gate_dll(path, pristine_path):
    if not os.path.isfile(path):
        return say(False, "dll", "no DLL at %s - build it first" % os.path.relpath(path, ROOT))
    pe = PE(path)
    if pe.error:
        return say(False, "dll", "%s: %s" % (os.path.basename(path), pe.error))
    bad, note = [], ""
    if pe.opt_magic != 0x20B or pe.machine != 0x8664:
        bad.append("not PE32+ x86-64 (machine 0x%x, optional-header magic 0x%x)" % (pe.machine, pe.opt_magic))
    dxvk = [m for m in pe.module_names() if "dxvk" in m.lower()]
    if dxvk:
        bad.append("imports a dxvk module: %s" % ", ".join(dxvk))
    if MARKER not in pe.data:
        bad.append("the renderer is not in it: no %s in the binary" % MARKER.decode())
    if not pristine_path:
        bad.append("no %s with sha256 %s..%s to compare imports against" %
                   (PRISTINE_NAME, PRISTINE_SHA256[:8], PRISTINE_SHA256[-5:]))
    else:
        ref = PE(pristine_path)
        ours, theirs = pe.d3d9_imports(), ref.d3d9_imports()
        added = sorted(ours - theirs)
        if added:
            bad.append("imports d3d9 functions the pristine r5423 DLL does not: %s" % ", ".join(added))
        note = "d3d9 imports: ours %s, baseline %s" % (",".join(sorted(ours)) or "none",
                                                       ",".join(sorted(theirs)) or "none")
    detail = "%s bytes, %d module(s)" % (len(pe.data), len(pe.module_names()))
    if bad:
        return say(False, "dll", detail + " - " + "; ".join(bad))
    return say(True, "dll", detail + " - no dxvk, no new d3d9 import, renderer present | " + note)


# ------------------------------------------------------------------------------ gate: the vtables
# The generated files are what the DLL is compiled from, so they are what is compared - not a report
# the generator wrote about itself. Entry order, the macro each slot takes, the row it points at and
# the arity in that macro's comment all have to agree with the boundary file.

# re.M, like every other ^ pattern here: without it `^` only ever matched the very start of the file
# and the row table read as empty - every named slot then reported "no row in the generated row table"
# (2026-11-29).
ROW_RE = re.compile(r"^\s*\{\s*(\d+),\s*(\d+),\s*\d+,\s*\d+,\s*\d+,\s*\d+,\s*\d+,\s*\"([A-Za-z0-9_]+)\"\s*\},", re.M)
FN_RE = re.compile(r"^#define\s+VK_D3D9_FN_(\d+)_(\d+)\s+(\S+)\s*//\s*(.*?),\s*arity\s+(\d+)", re.M)
FN_ANY_RE = re.compile(r"^#define\s+VK_D3D9_FN_(\d+)_(\d+)\s+(\S+)", re.M)
VT_RE = re.compile(r"^static void\* vk_d3d9_vtable_(\d+)\[\] = \{(.*?)^\}; // (\S+)", re.S | re.M)
# How far past the last slot the file names our vtable still answers (vk_d3d9_miss_*: E_NOTIMPL, so a
# COM call on an index the census never saw cannot read past the array). The gate reads the pad from the
# generated header and checks it is used that way rather than trusting a length it guessed.
PAD_RE = re.compile(r"^#define\s+VK_D3D9_VT_PAD\s+(\d+)", re.M)
PAD_NOTE = "past the last slot the file names"
IFACE_COUNT_RE = re.compile(r"^#define\s+VK_D3D9_IFACE_COUNT\s+(\d+)", re.M)
VT_SLOTS_RE = re.compile(r"^#define\s+VK_D3D9_VT_(\d+)_SLOTS\s+(\d+)\s+//\s+(\S+)", re.M)


def boundary_interfaces(path):
    """interface -> {slot: (method, arity)}; arity counts the signature's parameters."""
    ifs = json.load(open(path))["interfaces"]
    out = {}
    for name, body in ifs.items():
        slots = {}
        for k, v in body["slots"].items():
            sig = v["signature"]
            inner = sig[sig.index("(") + 1:sig.rindex(")")]
            arity = 0 if not inner.strip() or inner.strip() == "void" \
                else len([p for p in inner.split(",") if p.strip()])
            slots[int(k)] = (v["method"], arity)
        out[name] = slots
    return out


def generated(path_h, path_stubs, path_vt):
    h = open(path_h).read()
    stubs = open(path_stubs).read()
    vt = open(path_vt).read()
    rows = {(int(m.group(1)), int(m.group(2))): m.group(3) for m in ROW_RE.finditer(h)}
    macros = {}
    for m in FN_ANY_RE.finditer(h):
        macros[(int(m.group(1)), int(m.group(2)))] = (m.group(3), None)
    for m in FN_RE.finditer(h):
        # group 4 is the return type the generator read off the signature, group 5 the arity
        macros[(int(m.group(1)), int(m.group(2)))] = (m.group(3), int(m.group(5)))
    vtables = {}
    for m in VT_RE.finditer(vt):
        entries = []
        for line in m.group(2).splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            # the entry is what sits before the comment; the comma belongs to the array, not to it
            # (rstripping it first, as this did, made every entry carry a comma and no entry match its
            # own name - 2026-11-29)
            macro, _, note = line.partition("//")
            entries.append((macro.strip().rstrip(",").strip(), note.strip()))
        vtables[int(m.group(1))] = (entries, m.group(3))
    abi = [t for t in X86_ABI_TOKENS if re.search(r"\b%s\b" % re.escape(t), stubs + "\n" + vt)]
    ic = IFACE_COUNT_RE.search(h)
    declared = {int(m.group(1)): int(m.group(2)) for m in VT_SLOTS_RE.finditer(h)}
    pad = PAD_RE.search(h)
    return rows, macros, vtables, abi, (int(ic.group(1)) if ic else None), declared, \
        (int(pad.group(1)) if pad else 0)


def gate_vtables(gen_h, gen_stubs, gen_vt, boundary):
    for p in (gen_h, gen_stubs, gen_vt, boundary):
        if not os.path.isfile(p):
            return say(False, "vtables", "missing %s - regenerate with tools/gen_vk_d3d9_slots.py" %
                       os.path.relpath(p, ROOT))
    want = boundary_interfaces(boundary)
    rows, macros, vtables, abi, iface_count, declared, pad = generated(gen_h, gen_stubs, gen_vt)
    bad = []
    if abi:
        bad.append("written for the x86 ABI: %s appears in the generated sources" % ", ".join(abi))
    if iface_count != len(want):
        bad.append("the generated table names %s interface(s), the boundary file has %d" % (iface_count, len(want)))

    names = sorted(want)
    total = 0
    for ii, name in enumerate(names):
        named = max(want[name]) + 1
        total += named
        if ii not in vtables:
            bad.append("no vtable generated for %s (index %d)" % (name, ii))
            continue
        entries, vt_name = vtables[ii]
        if vt_name != name:
            bad.append("vtable_%d is labelled %s; the file's interface %d is %s" % (ii, vt_name, ii, name))
        if declared.get(ii) not in (None, named):
            bad.append("%s: VK_D3D9_VT_%d_SLOTS says %d, the file names %d slots" % (name, ii, declared[ii], named))
        # every slot the file names, and nothing past them but the pad of E_NOTIMPL answers
        if len(entries) != named + pad:
            bad.append("%s: its vtable holds %d entr%s, the boundary file names %d slot%s%s" %
                       (name, len(entries), "y" if len(entries) == 1 else "ies", named,
                        "" if named == 1 else "s",
                        "" if pad == 0 else " (+%d E_NOTIMPL entr%s VK_D3D9_VT_PAD names past them)" % (pad, "y" if pad == 1 else "ies")))
        for slot in range(min(len(entries), named + pad)):
            want_macro = "VK_D3D9_FN_%d_%d" % (ii, slot)
            entry, note = entries[slot]
            if entry != want_macro:
                bad.append("%s slot %d: the vtable takes %s, must take %s (%s)" %
                           (name, slot, entry, want_macro,
                            want[name].get(slot, ("the file names no method here", 0))[0]))
                continue
            if slot >= named or slot not in want[name]:
                # no method here: the answer has to be the E_NOTIMPL one of THIS slot, and the entry
                # has to say so - a pad entry that quietly points at a real answer is not padding
                miss_fn, _ = macros.get((ii, slot), (None, None))
                if miss_fn is not None and not miss_fn.startswith("vk_d3d9_miss_"):
                    bad.append("%s slot %d: the file names no method here but the entry is %s, not an "
                               "E_NOTIMPL answer" % (name, slot, miss_fn))
                if slot >= named and PAD_NOTE not in note:
                    bad.append("%s slot %d: past the slots the file names but its entry does not say so (%s)" %
                               (name, slot, note or "no comment"))
                continue
            method, arity = want[name][slot]
            if (ii, slot) not in rows:
                bad.append("%s::%s: no row in the generated row table" % (name, method))
            elif rows[(ii, slot)] != method:
                bad.append("%s slot %d: the row names %s, the boundary file names %s" %
                           (name, slot, rows[(ii, slot)], method))
            got_fn, got_arity = macros.get((ii, slot), (None, None))
            if got_arity is None:
                bad.append("%s::%s: its generated entry carries no arity" % (name, method))
            elif got_arity != arity:
                bad.append("%s::%s: its generated entry carries arity %d, the file's signature has %d" %
                           (name, method, got_arity, arity))
            elif got_fn and not (got_fn.startswith("vk_d3d9_stub_") or got_fn.startswith("vk_d3d9_")):
                bad.append("%s::%s: the vtable entry %s is not a function of ours" % (name, method, got_fn))
    for ii, (entries, vt_name) in sorted(vtables.items()):
        if ii >= len(names):
            bad.append("the generated table describes %s (index %d), which the boundary file does not" % (vt_name, ii))
    if bad:
        return say(False, "vtables", "%d interface(s), %d slot(s) - %s%s" %
                   (len(want), total, "; ".join(bad[:6]), "" if len(bad) <= 6 else " (+%d more)" % (len(bad) - 6)))
    return say(True, "vtables", "%d interface(s), %d slot(s): every slot in order with the file's arity, "
                                "one calling convention (x64)" % (len(want), total))


# --------------------------------------------------------------------- gate: x64_boundary.json

def decode_rip_indirect(raw, va, reg):
    """the VA a `FF /reg [rip+disp32]` sitting at va reaches (reg 2 = call, reg 4 = jmp), or None.

    Insisting that the displacement lands where the record says is what stops a recorded table of
    nops, or an address the file made up, from passing: the bytes have to decode as that indirect
    transfer, and decode onto the slot the exe really holds for the named function."""
    i = prefix_len(raw)
    if len(raw) < i + 6 or raw[i] != 0xFF:
        return None
    modrm = raw[i + 1]
    if (modrm & 0xC7) != 0x05 or ((modrm >> 3) & 7) != reg:    # not `ff /reg [rip+disp32]`
        return None
    (disp,) = struct.unpack("<i", raw[i + 2:i + 6])
    return va + i + 6 + disp


def decode_near_call(raw, va):
    """the VA a `E8 disp32` at va reaches, or None.

    The x64 link of the game never calls the import itself: the linker puts a 6-byte
    `jmp [rip+IAT]` thunk in front of it and every caller uses a near call of THAT. So the two
    decoders together are the whole chain - caller, thunk, slot - and a record that names one of them
    wrongly says nothing about the game's path to Direct3DCreate9."""
    if len(raw) < 5 or raw[0] != 0xE8:
        return None
    (disp,) = struct.unpack("<i", raw[1:5])
    return va + 5 + disp


def prefix_len(raw):
    """how many REX bytes sit in front of the FF of a rip-relative call, 0..2."""
    rex = (0x40, 0x41, 0x44, 0x45, 0x48, 0x49, 0x4C, 0x4D)
    if len(raw) >= 3 and raw[0] in rex and raw[1] in rex and raw[2] == 0xFF:
        return 2
    if len(raw) >= 2 and raw[0] in rex and raw[1] == 0xFF:
        return 1
    return 0


def gate_x64_boundary(path, exe_path=None):
    if not os.path.isfile(path):
        return say(False, "x64", "no %s - record it from the Steam x64 exe (see README)" %
                   os.path.relpath(path, ROOT))
    doc = json.load(open(path))
    bad, checked = [], 0
    want = (doc.get("exe") or {}).get("sha256", "")
    if not re.fullmatch(r"[0-9a-f]{64}", want or ""):
        bad.append("exe.sha256 is not a sha256: %r" % (want,))
        exe = None
    else:
        exe = exe_path or find_exe(want)
        if not exe:
            bad.append("no iw4mp.exe with sha256 %s found (--exe, $IW4X32_X64_EXE, or the project folders)" % want)

    imp = doc.get("import") or {}
    if imp.get("function") != "Direct3DCreate9":
        bad.append("the import it names is %r, not Direct3DCreate9" % (imp.get("function"),))
    if not imp.get("module"):
        bad.append("the import names no module")

    slot = None
    if exe:
        if sha256_file(exe) != want:            # --exe can name anything: the hash is the gate
            bad.append("%s has sha256 %s, the file pins %s" %
                       (os.path.basename(exe), sha256_file(exe), want))
        else:
            pe = PE(exe)
            slot = pe.iat_slot(imp.get("module", ""), imp.get("function", "")) if imp.get("module") else None
            if slot is None:
                bad.append("%s does not import %s from %s" %
                           (os.path.basename(exe), imp.get("function"), imp.get("module")))
            elif not imp.get("iat_va"):
                bad.append("the import records no iat_va")
            elif slot != int(imp["iat_va"], 16):
                bad.append("the exe's IAT slot for %s is 0x%x, the file records %s" %
                           (imp.get("function"), slot, imp["iat_va"]))
            else:
                checked += 1

            # The chain, not only the bytes. A record can hold every byte of the right length at the
            # addresses it names and still describe no path to the function: what has to decode is
            # slot <- the jmp thunk the linker wrote for it <- the code that calls that thunk.
            thunks = set()
            for t in doc.get("jmp_thunks", []):
                try:
                    thunks.add(int(t, 16))
                except (TypeError, ValueError):
                    bad.append("jmp_thunks holds %r, which is not an address" % (t,))

            for entry in doc.get("recorded", []):
                label = entry.get("what", "recorded bytes")
                try:
                    va = int(entry["va"], 16)
                    want_bytes = bytes.fromhex(entry["bytes"].replace(" ", ""))
                except (KeyError, ValueError) as e:
                    bad.append("%s: unreadable entry (%s)" % (label, e))
                    continue
                got = pe.read_va(va, len(want_bytes))
                if got is None:
                    bad.append("%s: VA %s is not inside any section of the exe" % (label, entry["va"]))
                    continue
                if got != want_bytes:
                    bad.append("%s: bytes at %s are %s, the file records %s" %
                               (label, entry["va"], got.hex(), want_bytes.hex()))
                    continue
                checked += 1
                kind = entry.get("kind")
                if kind in ("call", "jmp"):
                    landed = decode_rip_indirect(got, va, 2 if kind == "call" else 4)
                    if landed is None:
                        bad.append("%s: the bytes at %s are not a rip-relative %s" %
                                   (label, entry["va"], "call" if kind == "call" else "jmp"))
                    elif slot is not None and landed != slot:
                        bad.append("%s: the %s at %s reaches 0x%x, not the IAT slot %s" %
                                   (label, kind, entry["va"], landed, imp.get("iat_va")))
                elif kind == "call_thunk":
                    target = decode_near_call(got, va)
                    if target is None:
                        bad.append("%s: the bytes at %s are not a near call (E8 disp32)" %
                                   (label, entry["va"]))
                    elif target not in thunks:
                        bad.append("%s: the call at %s reaches 0x%x, which the record names as no thunk "
                                   "of %s" % (label, entry["va"], target, imp.get("function")))
    if not bad and not checked:
        bad.append("nothing was verified against an exe")
    if bad:
        return say(False, "x64", "; ".join(bad[:5]))
    kinds = [e.get("kind") for e in doc.get("recorded", [])]
    return say(True, "x64", "exe %s..%s, %s!%s at %s, %d recorded byte string(s) found at their VAs "
                            "(%d jmp thunk(s) reaching that slot, %d code call(s) of those thunks)" %
               (want[:8], want[-5:], imp.get("module"), imp.get("function"), imp.get("iat_va"),
                len(kinds), kinds.count("jmp"), kinds.count("call_thunk") + kinds.count("call")))


# ---------------------------------------------------------------------------------- the self-test
# Each bad case is the real artifact with one thing changed, or a PE written with exactly the property
# the gate refuses, under this worktree's own scratch folder. A case the gate accepts is printed as
# blind and the run exits 1.

def write_pe(path, magic=0x10B, modules=(), marker=True):
    """a PE file with a real import directory: enough for the DLL gate to read it as a binary.

    One section (.rdata at RVA 0x1000) holds the import directory, the ILTs, the IATs and the strings.
    `modules` is [(module, [function, ...]), ...]. The magic picks the format - 0x20B writes PE32+
    (x86-64), 0x10B a 32-bit PE32 - and the machine field follows it.

    Every field here is written from the offset table in the comment below it: a bad case the gate
    cannot even parse is not a bad case, so a broken writer reads as "0 module(s)" and passes (the
    dxvk and d3d9-import cases did exactly that on 2026-11-29)."""
    def align(v, a):
        return (v + a - 1) // a * a

    pe32plus = magic == 0x20B
    thunk = 8 if pe32plus else 4
    fmt = "<Q" if pe32plus else "<I"

    # the string table first, so the descriptors and ILTs can point at measured offsets
    strings = bytearray()
    str_of = {}
    for mod, funcs in modules:
        str_of[("m", mod)] = len(strings)
        strings += mod.encode("latin-1") + b"\0"
        for fn in funcs:
            if len(strings) % 2:
                strings += b"\0"
            str_of[("f", mod, fn)] = len(strings)
            strings += b"\0\0" + fn.encode("latin-1") + b"\0"    # the hint, then the name
    if marker:
        strings += MARKER + b"\0"

    sec_rva, sec_raw = 0x1000, 0x400
    dir_rva = sec_rva
    cursor = dir_rva + 20 * (len(modules) + 1)
    plan = []
    for mod, funcs in modules:
        ilt, cursor = cursor, cursor + thunk * (len(funcs) + 1)
        iat, cursor = cursor, cursor + thunk * (len(funcs) + 1)
        plan.append((mod, funcs, ilt, iat))
    str_rva = align(cursor, 8)

    blob = bytearray()
    for mod, funcs, ilt, iat in plan:
        blob += struct.pack("<IIIII", ilt, 0, 0, str_rva + str_of[("m", mod)], iat)
    blob += b"\0" * 20                                        # the terminating descriptor
    for mod, funcs, ilt, iat in plan:
        entries = b"".join(struct.pack(fmt, str_rva + str_of[("f", mod, fn)]) for fn in funcs)
        blob += entries + struct.pack(fmt, 0)                 # ILT
        blob += entries + struct.pack(fmt, 0)                 # IAT (unbound: same values)
    while len(blob) < str_rva - sec_rva:
        blob += b"\0"
    blob += bytes(strings)

    hdr_len, file_size = 0x200, align(sec_raw + len(blob), 0x200)
    size_of_image = align(sec_rva + len(blob), 0x1000)
    opt_size = 0xF0 if pe32plus else 0xE0

    f = bytearray(file_size)
    f[0:2] = b"MZ"
    struct.pack_into("<I", f, 0x3C, 0x80)
    f[0x80:0x84] = b"PE\0\0"
    # Machine follows the optional-header magic: a file that calls itself PE32+ while carrying an i386
    # machine (or the other way round) is no evidence about either, and the DLL gate has to be able to
    # tell the two formats apart (2026-11-29).
    struct.pack_into("<HHIIIHH", f, 0x84, 0x8664 if pe32plus else 0x14C, 1, 0, 0, 0, opt_size,
                     0x2000 | 0x0002)
    o = 0x84 + 20
    struct.pack_into("<HBB", f, o, magic, 14, 30)                          # magic, linker version
    struct.pack_into("<IIII", f, o + 4, align(len(blob), 0x200), align(len(blob), 0x200), 0, 0)
    # ...code size, initialised data size, uninitialised, entry point (the gate reads SizeOfImage for
    # the initialised data, so only the code size is theirs to get wrong)
    struct.pack_into("<I", f, o + 20, sec_rva)                             # BaseOfCode
    if pe32plus:
        struct.pack_into("<Q", f, o + 24, 0x140000000)                     # ImageBase: the 8 bytes at +24
    else:
        struct.pack_into("<I", f, o + 24, sec_rva)                         # BaseOfData, PE32 only
        struct.pack_into("<I", f, o + 28, 0x00400000)                      # ImageBase: the 4 at +28
    # From SectionAlignment to DllCharacteristics both formats sit at the SAME offset (the two extra
    # 32-bit fields before them weigh as much as the one 64-bit ImageBase), and this file used to give
    # the alignments a +36 for PE32 - four bytes into the version fields.
    struct.pack_into("<II", f, o + 32, 0x10000, 0x200)                     # section / file alignment
    struct.pack_into("<HHHHHH", f, o + 40, 6, 0, 0, 0, 6, 0)               # OS, image, subsystem versions
    struct.pack_into("<I", f, o + 52, 0)                                   # Win32VersionValue
    struct.pack_into("<I", f, o + 56, size_of_image)
    struct.pack_into("<II", f, o + 60, hdr_len, 0)                         # SizeOfHeaders, CheckSum
    struct.pack_into("<HH", f, o + 68, 3, 0x8160 if pe32plus else 0)       # Subsystem, DllCharacteristics
    # ...and the stack/heap sizes: four 64-bit fields on PE32+, four 32-bit ones on PE32, which is what
    # moves LoaderFlags and the data directory 16 bytes later on PE32+.
    if pe32plus:
        struct.pack_into("<QQQQ", f, o + 72, 0x100000, 0x1000, 0x100000, 0x1000)
        struct.pack_into("<II", f, o + 104, 0, 16)                         # LoaderFlags, NumberOfRvaAndSizes
    else:
        struct.pack_into("<IIII", f, o + 72, 0x100000, 0x1000, 0x100000, 0x1000)
        struct.pack_into("<II", f, o + 88, 0, 16)
    # the data directory, at the IMPORT entry - the first one is the export directory, and writing the
    # import table there is what made every import-table bad case read "0 module(s)" and pass
    # (2026-11-29).
    dd = o + (112 if pe32plus else 96) + IMAGE_DIRECTORY_ENTRY_IMPORT * 8
    struct.pack_into("<II", f, dd, dir_rva, 20 * (len(modules) + 1))
    sec = o + opt_size
    f[sec:sec + 8] = b".rdata\0\0"
    # an image section header is VirtualSize, VirtualAddress, SizeOfRawData, PointerToRawData, the two
    # relocation/line-number pointers, their two counts (u16) and the characteristics - nine fields, so
    # the "<IIIIIIHH" format with nine values never described one (the traceback of 2026-11-29).
    struct.pack_into("<IIIIIIHHI", f, sec + 8, len(blob), sec_rva, align(len(blob), 0x200), sec_raw,
                     0, 0, 0, 0, 0x40000040)                    # IMAGE_SCN_CNT_INITIALIZED_DATA | EXECUTE_READDATA
    f[sec_raw:sec_raw + len(blob)] = blob
    with open(path, "wb") as g:
        g.write(bytes(f))
    # the writer checked against the reader it feeds: a bad case the gate cannot parse is not a bad
    # case, it is a hole (2026-11-29: three DLL cases passed on a header with no import directory in
    # it, reported as "0 module(s)").
    wrote = PE(path)
    if wrote.error:
        raise AssertionError("self-test wrote a PE the gate cannot read: %s" % wrote.error)
    if sorted(wrote.module_names()) != sorted(m for m, _ in modules):
        raise AssertionError("self-test wrote modules %s, the gate reads %s" %
                             ([m for m, _ in modules], wrote.module_names()))
    if marker and MARKER not in wrote.data:
        raise AssertionError("self-test wrote no renderer marker into %s" % path)
    return path


def edit_drop_slot(text, n=1, which=1):
    """one vtable entry, gone: the shape of the bug where a slot the file names never reaches the table."""
    lines = text.splitlines(True)
    hits = [i for i, l in enumerate(lines) if l.startswith("static void* vk_d3d9_vtable_")]
    assert hits, "self-test found no vtable to break"
    start = hits[min(which, len(hits) - 1)]
    end = next(i for i in range(start, len(lines)) if lines[i].startswith("};"))
    entries = [i for i in range(start + 1, end) if re.match(r"^\s+VK_D3D9_FN_\d+_\d+,", lines[i])]
    assert len(entries) > 3, "self-test found no entry to drop"
    del lines[entries[3]]
    return "".join(lines)


def edit_swap_slots(text, which=2):
    lines = text.splitlines(True)
    hits = [i for i, l in enumerate(lines) if l.startswith("static void* vk_d3d9_vtable_")]
    start = hits[min(which, len(hits) - 1)]
    end = next(i for i in range(start, len(lines)) if lines[i].startswith("};"))
    entries = [i for i in range(start + 1, end) if re.match(r"^\s+VK_D3D9_FN_\d+_\d+,", lines[i])]
    assert len(entries) > 4, "self-test found no entry to swap"
    a, b = entries[2], entries[3]
    lines[a], lines[b] = lines[b], lines[a]
    return "".join(lines)


def edit_wrong_arity(text):
    m = re.search(r"^(#define\s+VK_D3D9_FN_\d+_\d+\s+\S+\s*//\s*.*?,\s*arity\s+)(\d+)", text, re.M)
    assert m, "self-test found no arity to break"
    return text[:m.start(2)] + str(int(m.group(2)) + 1) + text[m.end(2):]


def edit_wrong_method(text):
    m = re.search(r'^(\s*\{\s*\d+,\s*\d+,\s*\d+,\s*\d+,\s*\d+,\s*\d+,\s*\d+,\s*")([A-Za-z0-9_]+)(")', text, re.M)
    assert m, "self-test found no row to break"
    return text[:m.start(2)] + "Release" + text[m.end(2):]


def edit_stdcall(text):
    """the x86 calling convention on one generated stub: on x64 this is either ignored or an error,
    and either way the generated sources are no longer the x64 generator's output."""
    m = re.search(r"^static void\* (vk_d3d9_stub_\d+_\d+)", text, re.M)
    assert m, "self-test found no generated stub to mark stdcall"
    return text[:m.start(1)] + "__stdcall " + text[m.start(1):]


def edit_no_pad(text):
    """one interface's padding, gone: the vtable then ends with the last slot the census saw, so a COM
    call on an index past it reads whatever sits next to the array in the loaded image."""
    lines = text.splitlines(True)
    hits = [i for i, l in enumerate(lines) if l.startswith("static void* vk_d3d9_vtable_")]
    assert hits, "self-test found no vtable to break"
    start = hits[0]
    pad = next(i for i in range(start, len(lines)) if lines[i].startswith("#if VK_D3D9_VT_PAD > 0"))
    end = next(i for i in range(pad, len(lines)) if lines[i].startswith("#endif"))
    assert end > pad + 1, "self-test found no padding to drop"
    del lines[pad:end + 1]
    return "".join(lines)


def edit_pad_answer(text):
    """a slot the file names no method for answered by a real method instead of E_NOTIMPL: the entry
    keeps its name, so only the row behind it says what the caller really gets. The file's interfaces
    name their slots without gaps, so these entries live in the padding."""
    m = re.search(r"^(#define\s+VK_D3D9_FN_\d+_\d+\s+)(vk_d3d9_miss_\d+_\d+)(\s*//\s*(?:the file names no method here|past the last slot the file names))",
                  text, re.M)
    assert m, "self-test found no E_NOTIMPL entry to answer for real"
    return text[:m.start(2)] + "vk_d3d9_Release" + text[m.end(2):]


class Fixture:
    def __init__(self, root):
        self.root = root
        os.makedirs(root, exist_ok=True)

    def gen(self, name, edit_h=None, edit_stubs=None, edit_vt=None):
        d = os.path.join(self.root, name)
        os.makedirs(d, exist_ok=True)
        out = {}
        for key, src, edit in (("gen_h", GEN_H, edit_h), ("gen_stubs", GEN_STUBS, edit_stubs),
                               ("gen_vt", GEN_VT, edit_vt)):
            p = os.path.join(d, os.path.basename(src))
            open(p, "w").write(edit(open(src).read()) if edit else open(src).read())
            out[key] = p
        out["boundary"] = BOUNDARY
        return out

    def boundary(self, name, edit):
        doc = json.load(open(X64_BOUNDARY))
        edit(doc)
        p = os.path.join(self.root, name)
        with open(p, "w") as f:
            json.dump(doc, f, indent=2)
        return p


def bad_cases(fix, exe_path, pristine_path):
    """(name, gate, kwargs) - one per fault this gate must refuse."""
    cases = []
    if not (os.path.isfile(GEN_H) and os.path.isfile(GEN_STUBS) and os.path.isfile(GEN_VT)):
        print("x64vk self-test no generated sources to break (regenerate them first)")
        return cases
    cases.append(("dropped slot", gate_vtables, fix.gen("gen_dropped", edit_vt=edit_drop_slot)))
    cases.append(("swapped slot", gate_vtables, fix.gen("gen_swapped", edit_vt=edit_swap_slots)))
    cases.append(("arity that is not the signature's", gate_vtables, fix.gen("gen_arity", edit_h=edit_wrong_arity)))
    cases.append(("method name of another slot", gate_vtables, fix.gen("gen_method", edit_h=edit_wrong_method)))
    cases.append(("a stdcall stub (x86 ABI)", gate_vtables, fix.gen("gen_stdcall", edit_stubs=edit_stdcall)))
    cases.append(("no E_NOTIMPL padding past the file's slots", gate_vtables,
                  fix.gen("gen_nopad", edit_vt=edit_no_pad)))
    cases.append(("a slot of no method answered for real", gate_vtables,
                  fix.gen("gen_padanswer", edit_h=edit_pad_answer)))

    if os.path.isfile(X64_BOUNDARY):
        doc = json.load(open(X64_BOUNDARY))
        if doc.get("recorded"):
            first = doc["recorded"][0]
            raw = list(bytes.fromhex(first["bytes"].replace(" ", "")))
            raw[0] = 0x90 if raw[0] != 0x90 else 0x00
            cases.append(("recorded bytes the exe does not hold", gate_x64_boundary,
                          dict(path=fix.boundary("x64_badbytes.json", lambda d: d["recorded"][0].__setitem__(
                              "bytes", " ".join("%02x" % b for b in raw))), exe_path=exe_path)))
        cases.append(("wrong exe hash", gate_x64_boundary,
                      dict(path=fix.boundary("x64_badhash.json", lambda d: d["exe"].__setitem__("sha256", "0" * 64)),
                           exe_path=exe_path)))
        cases.append(("an IAT slot that is not the import's", gate_x64_boundary,
                      dict(path=fix.boundary("x64_badiat.json", lambda d: d["import"].__setitem__(
                          "iat_va", "0x1400000f0")), exe_path=exe_path)))
        cases.append(("the import of another name", gate_x64_boundary,
                      dict(path=fix.boundary("x64_badname.json", lambda d: d["import"].__setitem__(
                          "function", "Direct3DCreate9Ex")), exe_path=exe_path)))
        # every recorded byte still matches the exe: what is gone is the thunk the record vouches for,
        # so the code it calls "a call of the import" reaches an address nothing names. Only the chain
        # decoder can see that, and a gate that reads the chain is the one that notices a record whose
        # three links stopped agreeing (2026-11-30).
        cases.append(("calls that reach no thunk of the import", gate_x64_boundary,
                      dict(path=fix.boundary("x64_nothunk.json", lambda d: d.__setitem__("jmp_thunks", [])),
                           exe_path=exe_path)))

    cases.append(("a 32-bit DLL", gate_dll,
                  dict(path=write_pe(os.path.join(fix.root, "dll_32bit.dll"), magic=0x10B),
                       pristine_path=pristine_path)))
    cases.append(("imports dxvk.dll", gate_dll,
                  dict(path=write_pe(os.path.join(fix.root, "dll_dxvk.dll"), magic=0x20B,
                                      modules=[("d3d9.dll", ["Direct3DCreate9"]),
                                               ("d3d9_dxvk.dll", ["dxvk_reset"])]),
                       pristine_path=pristine_path)))
    cases.append(("a d3d9 import the baseline lacks", gate_dll,
                  dict(path=write_pe(os.path.join(fix.root, "dll_d3d9extra.dll"), magic=0x20B,
                                      modules=[("d3d9.dll", ["Direct3DCreate9", "D3DPERF_BeginEvent"])]),
                       pristine_path=pristine_path)))
    cases.append(("a DLL without the renderer", gate_dll,
                  dict(path=write_pe(os.path.join(fix.root, "dll_norenderer.dll"), magic=0x20B,
                                      modules=[("d3d9.dll", ["Direct3DCreate9"])], marker=False),
                       pristine_path=pristine_path)))
    return cases


def run_self_test(exe_path, dll_path, pristine_path):
    root = os.path.join(VK, ".selftest")
    for dirpath, _, files in os.walk(root):
        for f in files:
            os.remove(os.path.join(dirpath, f))
    fix = Fixture(root)
    print("x64vk self-test scratch %s" % os.path.relpath(root, ROOT))

    ok = True
    print("x64vk self-test control - the tree as it stands:")
    ok = gate_dll(dll_path, pristine_path) and ok
    ok = gate_vtables(GEN_H, GEN_STUBS, GEN_VT, BOUNDARY) and ok
    ok = gate_x64_boundary(X64_BOUNDARY, exe_path) and ok

    print("x64vk self-test bad cases - each one must be refused:")
    blind = []
    for name, gate, kwargs in bad_cases(fix, exe_path, pristine_path):
        buf = io.StringIO()
        real = sys.stdout
        sys.stdout = buf
        try:
            accepted = gate(**kwargs)
        finally:
            sys.stdout = real
        line = buf.getvalue().strip().splitlines()
        detail = line[0][len("x64vk "):] if line and line[0].startswith("x64vk ") else (line[0] if line else "")
        print("x64vk bad-case %-40s %s  %s" % (name, "refused" if not accepted else "ACCEPTED - the gate is blind", detail))
        if accepted:
            blind.append(name)
            ok = False
    if blind:
        print("x64vk self-test blind gates: %s" % ", ".join(blind))
    print("x64vk self-test %s" % ("ok" if ok else "FAIL"))
    return ok


def main():
    ap = argparse.ArgumentParser(description="check step 1 of the x64 Vulkan renderer")
    ap.add_argument("--dll", default=DLL_DEFAULT)
    ap.add_argument("--exe", default=None, help="the Steam x64 iw4mp.exe, else found by the pinned sha256")
    ap.add_argument("--pristine", default=None, help="the baseline DLL, else found by its sha256")
    ap.add_argument("--self-test", action="store_true")
    a = ap.parse_args()

    pristine = a.pristine or find_pristine()
    want = ""
    if os.path.isfile(X64_BOUNDARY):
        want = (json.load(open(X64_BOUNDARY)).get("exe") or {}).get("sha256", "")
    exe = a.exe or (find_exe(want) if re.fullmatch(r"[0-9a-f]{64}", want or "") else None)

    if a.self_test:
        return 0 if run_self_test(exe, a.dll, pristine) else 1

    ok = gate_dll(a.dll, pristine)
    ok = gate_vtables(GEN_H, GEN_STUBS, GEN_VT, BOUNDARY) and ok
    ok = gate_x64_boundary(X64_BOUNDARY, exe) and ok
    print("x64vk %s" % ("ok" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
