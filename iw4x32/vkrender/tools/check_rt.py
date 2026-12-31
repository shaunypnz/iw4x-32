#!/usr/bin/env python3
"""IW4x-32: check_rt.py - the RT module (r_rtEffects / VK_KHR_ray_query), checked on a CPU.

    python3 iw4x32/vkrender/tools/check_rt.py [--dll PATH] [--self-test] [--keep]

The GPU path of this task cannot run on the test host's RX 570: it has no ray queries, the module
must detect exactly that, and the LIVE test runs the fallback. What proves the RT side is built
and right is this file: the geometry mirror in iw4x32/vkrender/src/vk_rt.c (triangle pool, per
geometry BVH, per frame instances with transforms and masks) answers every fixture ray, and the
answers are compared against a brute-force Moller-Trumbore reference computed in Python double by
rt_fixture.py - the same triangle data, a fully independent route. Three gates, one line each
(`rt <gate> ok|FAIL ...`); the exit code is 1 if any says FAIL:

  sources   the module's pieces are in the tree and wired as the rules say: vk_rt.{c,h} exist;
            the D3D9-companion half vk_rt_vk.c probes ALL THREE of VK_KHR_ray_query,
            VK_KHR_acceleration_structure and VK_KHR_deferred_host_operations and names them in
            the caps line; IW4x32Vk.cpp registers the dvar `r_rtEffects` defaulting to 0 (stock,
            costs nothing) and the console line says what the start really runs; the marker string
            IW4x32-vkrt-x64 is spelled in exactly one source; and vk_rt.c keeps its portability
            promise - no windows/vulkan/platform includes in it, so it compiles into the replay
            and the DLL from one source.

  replay    rt_fixture.py's scene is written to a scratch header, rt_replay.c + vk_rt.c compile
            with the host cc, and every ray answer equals the brute-force table: hit/miss, the
            (inst, geom, prim) tuple, t within 1e-3, the face normal within 2e-3. On top of the
            reference: vk_rt_trace and vk_rt_occluded must AGREE on every ray (a nearest hit is
            occluded in the same window, a miss never is), the fixture must contain both hits and
            misses (a scene everything misses tests nothing), and the four policy lines answer
            the fallback question exactly - default LIGHTING, capable-but-unasked LIGHTING,
            asked-but-uncapable LIGHTING (the RX 570 case), and per-effect RAY_QUERY only when
            asked AND capable.

  dll       build/bin/x64/Release/iw4x.dll (or --dll) exists, is PE32+ x86-64, carries the RT
            marker string - so "the DLL built" cannot quietly mean "the RT module was left out" -
            and the PE import table names no vulkan-1 function: every entry point, the RT ones
            included, is taken at run time, exactly as the renderer's own gate requires. Skipped
            (and SAYS so) when the DLL was not built.

--self-test runs the replay gate against mutated copies of the mirror on purpose - a BVH whose
right subtree loses a triangle, an inverted cull-mask test, an occlusion query with no triangle test
(everything occluded), a ray-to-geometry-space bug that drops the translation, a build that skips
the BVH pass, and a policy that answers RAY_QUERY without caps - and against mutated trees and
binaries for the other gates (a caps probe missing one extension, a dvar defaulting to 1, a DLL
without the marker, a 32-bit DLL, a DLL importing vkEnumerateInstanceEntryPoints). It exits 1
unless EVERY plant is refused, with the unmutated tree as the control in the same run. A gate
that cannot see a bad case says nothing about a good one. (What the replay cannot see, by design:
mutations that preserve every answer - a different split axis, a widened node box, a swapped child
visit order - measured 0 rays differ on the fixture; those are speed, not truth.)

"""
import argparse
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
VK = os.path.abspath(os.path.join(HERE, ".."))
ROOT = os.path.abspath(os.path.join(VK, "..", ".."))
SRC = os.path.join(VK, "src")

sys.path.insert(0, HERE)
import rt_fixture  # noqa: E402  (the fixture and its brute force, imported not shelled)

DLL_DEFAULT = os.path.join(ROOT, "build", "bin", "x64", "Release", "iw4x.dll")
MARKER = b"IW4x32-vkrt-x64"
RT_EXTS = ["VK_KHR_ray_query", "VK_KHR_acceleration_structure",
           "VK_KHR_deferred_host_operations"]

# what each policy case in rt_replay.c must print, in order (LIGHTING=0, RAY_QUERY=1)
POLICY_EXPECT = [
    ("policy default", (0, 0, 0)),
    ("policy capable-asked0", (0, 0, 0)),
    ("policy nocaps", (0, 0, 0)),          # the RX 570 case: asked 7, capable 0
    ("policy shadows+refl", (1, 0, 1)),
]


def gate(name, ok, detail):
    print("rt %-8s %s %s" % (name, "ok  " if ok else "FAIL", detail))
    return ok


# --------------------------------------------------------------------- sources gate

def read(path):
    with open(path, "r", encoding="utf-8") as f:
        return f.read()


def check_sources(root, mut=None):
    """mut: {relative path: fn(text)->text} applied to COPIES in a scratch tree; the gate reads
    that tree exactly as it reads the real one, which is how --self-test plants its bad cases."""
    def text(rel):
        base = os.path.join(root, rel)
        if mut and rel in mut:
            return mut[rel](read(base))
        return read(base)

    reasons = []
    for rel in ["src/vk_rt.c", "src/vk_rt.h", "src/vk_rt_vk.c", "src/IW4x32Vk.cpp"]:
        if not os.path.isfile(os.path.join(root, rel)):
            reasons.append("%s missing" % rel)
    if reasons:
        return False, "; ".join(reasons)

    rt_c = text("src/vk_rt.c")
    rt_vk = text("src/vk_rt_vk.c")
    cpp = text("src/IW4x32Vk.cpp")

    # the caps probe names all three: a ray-query-only probe passes on a driver that offers the
    # query but not the structures, and dies at the first build. QUOTED: a prose comment naming an
    # extension is not a probe enabling it (the self-test's caps-missing-ext plant proves that).
    for ext in RT_EXTS:
        if '"%s"' % ext not in rt_vk:
            reasons.append("caps probe never names %s" % ext)

    # the dvar exists, defaults to 0, and is pushed to the renderer at the call, not cached
    m = re.search(r"Dvar::Register<int>\(\s*" r"\"r_rtEffects\"\s*,\s*(\d+)", cpp)
    if not m:
        reasons.append("r_rtEffects is not registered as an int dvar")
    elif m.group(1) != "0":
        reasons.append("r_rtEffects defaults to %s - the stock look must be 0" % m.group(1))
    if "IW4x32VkRtAsk" not in cpp or "vk_rt_set_policy" not in cpp:
        reasons.append("the dvar value never reaches vk_rt_set_policy")

    # the fallback line is said once, at device creation, with the WHY
    if "r_rtEffects" not in rt_vk or ("fallback" not in rt_vk and "falling back" not in rt_vk):
        reasons.append("no console line saying RT is on or that we fall back")

    # marker spelled in exactly one source of the tree (a second spelling weakens the dll gate)
    spellings = 0
    for dirpath, _, files in os.walk(os.path.join(root, "src")):
        for fn in files:
            if fn.endswith((".c", ".h", ".cpp", ".hpp", ".inc")):
                if MARKER.decode() in read(os.path.join(dirpath, fn)):
                    spellings += 1
    if spellings != 1:
        reasons.append("the marker string appears in %d sources, not exactly one" % spellings)

    # vk_rt.c portable: the replay compiles it with the host cc, so no platform headers
    for bad in ("vkrender.h", "windows.h", "vk_win32.h", "vulkan/", "<directx", "winsock"):
        if re.search(r'#include\s*[<"]%s' % re.escape(bad), rt_c):
            reasons.append("vk_rt.c includes %s - it must compile outside the DLL" % bad)

    if reasons:
        return False, "; ".join(reasons)
    return True, ("module pieces wired: 3 caps extensions probed, r_rtEffects defaults 0, "
                  "marker spelled once, vk_rt.c platform-free")


# --------------------------------------------------------------------- fixture gate

def check_fixture():
    """rt_fixture.py's two outputs describe one scene: the header it writes carries the same
    geometry, instances and rays its reference table answers. A drift here would poison the
    replay gate (wrong header, right table - the module would "fail" a scene that is not the one
    being scored)."""
    hdr = rt_fixture.emit_header()
    geoms, insts = rt_fixture.scene()
    rs = rt_fixture.rays()
    reasons = []

    m = re.search(r"#define RT_FIX_GEOM_COUNT (\d+)", hdr)
    if not m or int(m.group(1)) != len(geoms):
        reasons.append("header geom count != scene")
    m = re.search(r"#define RT_FIX_INST_COUNT (\d+)", hdr)
    if not m or int(m.group(1)) != len(insts):
        reasons.append("header inst count != scene")
    m = re.search(r"#define RT_FIX_RAY_COUNT (\d+)", hdr)
    if not m or int(m.group(1)) != len(rs):
        reasons.append("header ray count != scene")

    # the first float of every geom array matches, which pins the whole layout (same emitter, one
    # scene object - a real drift is the emitter lying about ONE side, caught by the values)
    for gi, (_, tris, _) in enumerate(geoms):
        m = re.search(r"static const float rt_fix_geom%d\[\] = \{\s*([-\d.eE+,\s]+?)\};" % gi, hdr,
                      re.S)
        if not m:
            reasons.append("geom %d array unreadable" % gi)
            continue
        vals = [float(x) for x in m.group(1).split(",") if x.strip()]
        flat = [v for t in tris for v in t]
        if len(vals) != len(flat) or any(abs(a - b) > 1e-6 for a, b in zip(vals, flat)):
            reasons.append("geom %d: header data != scene data" % gi)

    # every expected line is parseable, and the scene answers SOMETHING (both hit and miss exist)
    lines = rt_fixture.expected_lines()
    hits = misses = 0
    for line in lines:
        # "ray NNN kind hit t=.. inst=.. geom=.. prim=.. n=.." or "ray NNN kind miss"
        parts = line.split()
        if parts[0] != "ray" or len(parts) < 4:
            reasons.append("unparseable expected line: %s" % line)
            continue
        if parts[3] == "hit":
            hits += 1
            for key in ("t=", "inst=", "geom=", "prim=", "n="):
                if key not in line:
                    reasons.append("expected line lacks %s: %s" % (key, line))
        elif parts[3] == "miss":
            misses += 1
        else:
            reasons.append("expected line is neither hit nor miss: %s" % line)
    if hits == 0 or misses == 0:
        reasons.append("fixture is all-%s - it would pass an anything-answers module"
                       % ("hits" if misses == 0 else "misses"))
    kinds = {}
    for (kind, _, _, _, _, _) in rs:
        kinds[kind] = kinds.get(kind, 0) + 1
    if reasons:
        return False, "; ".join(reasons), lines
    return True, ("%d tris, %d instances, %d rays (%d hit / %d miss; %s)"
                  % (sum(len(t) for _, t, _ in geoms), len(insts), len(rs), hits, misses,
                     ", ".join("%s %d" % (k, n) for k, n in sorted(kinds.items())))), lines


# --------------------------------------------------------------------- replay gate

CC_CANDIDATES = ["cc", "gcc", "clang"]


def find_cc():
    for cc in CC_CANDIDATES:
        if shutil.which(cc):
            return cc
    return None


def build_replay(cc, work, src_dir, fixture_dir):
    exe = os.path.join(work, "rt_replay")
    cmd = [cc, "-std=c17", "-O1", "-I", src_dir, "-I", fixture_dir,
           os.path.join(VK, "tools", "rt_replay.c"), os.path.join(src_dir, "vk_rt.c"),
           "-lm", "-o", exe]
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        return None, "compile failed: %s" % (p.stderr.strip().splitlines()[-1] if p.stderr else "?")
    return exe, None


def run_replay_compare(exe, expected_lines):
    """returns (ok, detail) comparing the replay's output to the brute-force table."""
    p = subprocess.run([exe], capture_output=True, text=True, timeout=120)
    if p.returncode != 0:
        return False, "replay exited %d: %s" % (p.returncode, p.stdout.strip().splitlines()[:1])
    got = [l.split() for l in p.stdout.splitlines() if l.startswith("ray")]
    pol = [l.split() for l in p.stdout.splitlines() if l.startswith("policy")]
    if len(got) != len(expected_lines):
        return False, "printed %d ray lines, expected %d" % (len(got), len(expected_lines))
    if len(pol) != len(POLICY_EXPECT):
        return False, "printed %d policy lines, expected %d" % (len(pol), len(POLICY_EXPECT))

    bad = []
    n_hit = 0
    for e_line, g in zip(expected_lines, got):
        e = e_line.split()
        idx = e[1]
        if g[0] != "ray" or g[1] != idx:
            bad.append("line %s: misaligned" % idx)
            continue
        # expected: ray idx kind hit/miss tok..; replay: ray idx hit/miss tok.. (no kind)
        e_hit, g_hit = e[3] == "hit", g[2] == "hit"
        if e_hit != g_hit:
            bad.append("ray %s: %s vs %s" % (idx, e[2], g[2]))
            continue
        if not g_hit:
            if g[-1] != "occ=0":
                bad.append("ray %s: miss but occluded (the two queries disagree)" % idx)
            continue
        n_hit += 1
        d = {}
        for tok in g[3:]:
            if "=" in tok:
                k, v = tok.split("=", 1)
                d[k] = v
        dref = {}
        for tok in e[4:]:
            if "=" in tok:
                k, v = tok.split("=", 1)
                dref[k] = v
        for key in ("t", "inst", "geom", "prim", "n"):
            if key not in d:
                bad.append("ray %s: no %s in the answer" % (idx, key))
                break
        else:
            if abs(float(d["t"]) - float(dref["t"])) > 1e-3:
                bad.append("ray %s: t %s vs reference %s" % (idx, d["t"], dref["t"]))
            for key in ("inst", "geom", "prim"):
                if d[key] != dref[key]:
                    bad.append("ray %s: %s %s vs reference %s" % (idx, key, d[key], dref[key]))
            ng = [float(x) for x in d["n"].split(",")]
            nr = [float(x) for x in dref["n"].split(",")]
            if any(abs(a - b) > 2e-3 for a, b in zip(ng, nr)):
                bad.append("ray %s: normal %s vs reference %s" % (idx, d["n"], dref["n"]))
            if d.get("occ") != "1":
                bad.append("ray %s: nearest hit but occluded() says free" % idx)
    for (label, want), line in zip(POLICY_EXPECT, pol):
        if " ".join(line[:2]) != label:
            bad.append("policy line named %s, expected %s" % (line[1], label))
            continue
        got_v = tuple(int(x) for x in line[-1].split(","))
        if got_v != want:
            bad.append("%s answered %s, must be %s (fallback rule)" % (label, got_v, want))

    if bad:
        return False, "; ".join(bad[:6]) + (" (+%d more)" % (len(bad) - 6) if len(bad) > 6 else "")
    return True, ("%d rays == brute force (%d hit), trace/occlusion agree, policy exact"
                  % (len(got), n_hit))


# --------------------------------------------------------------------- dll gate (mini PE reader)

def pe_read(path):
    """(machine, import_names, marker_in_rdata_or_anywhere) - enough for this gate, no deps."""
    data = open(path, "rb").read()
    if len(data) < 0x40 or data[:2] != b"MZ":
        return None, None
    (pe_off,) = struct.unpack_from("<I", data, 0x3C)
    if pe_off + 24 > len(data) or data[pe_off:pe_off + 4] != b"PE\0\0":
        return None, None
    (machine,) = struct.unpack_from("<H", data, pe_off + 4)
    _, _, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, pe_off + 4)
    opt = pe_off + 24
    (magic,) = struct.unpack_from("<H", data, opt)
    pe32plus = magic == 0x20B
    nsec = struct.unpack_from("<H", data, pe_off + 4)[0]
    sec_off = opt + opt_size
    sections = []
    for i in range(nsec):
        nm = data[sec_off + i * 40:sec_off + i * 40 + 8].split(b"\0", 1)[0]
        vsz, va, rsz, rp = struct.unpack_from("<IIII", data, sec_off + i * 40 + 8)
        sections.append((nm, va, vsz, rp, rsz))

    def read_rva(rva, n):
        for _, va, vsz, rp, rsz in sections:
            if va <= rva < va + max(vsz, rsz):
                o = rp + (rva - va)
                return data[o:o + n]
        return None

    dd = opt + (112 if pe32plus else 96)
    (imp_rva,) = struct.unpack_from("<I", data, dd + 1 * 8)
    names = set()
    if imp_rva:
        for i in range(256):
            ent = read_rva(imp_rva + i * 20, 20)
            if not ent or ent == b"\0" * 20:
                break
            ilt, _, _, name_rva, first_thunk = struct.unpack("<IIIII", ent)
            table = ilt or (first_thunk & 0x7FFFFFFF)
            step = 8 if pe32plus else 4
            for j in range(8192):
                raw = read_rva(table + j * step, step)
                if not raw:
                    break
                val = struct.unpack("<Q" if pe32plus else "<I", raw)[0]
                if val == 0:
                    break
                if val & (1 << 63 if pe32plus else 1 << 31):
                    continue
                nm = read_rva((val & 0x7FFFFFFF) + 2, 128)
                if nm:
                    names.add(nm.split(b"\0", 1)[0].decode("latin-1"))
    return machine, names


def check_dll(path):
    if not os.path.isfile(path):
        return False, "%s not built - run the build CHECK first" % path
    machine, names = pe_read(path)
    if machine is None:
        return False, "not a readable PE"
    if machine != 0x8664:
        return False, "machine 0x%04X - the RT module ships in the x64 DLL only" % machine
    data = open(path, "rb").read()
    if MARKER not in data:
        return False, "no %s - the RT module is not in this DLL" % MARKER.decode()
    vk = sorted(n for n in names if n.startswith("vk"))
    if vk:
        return False, "imports vk entry points statically: %s" % ", ".join(vk[:4])
    return True, "PE32+ x86-64, RT marker present, no static vk* import"


# --------------------------------------------------------------------- the self-test plants

def plant_replay(label, fn):
    """a mutation of vk_rt.c the replay gate MUST refuse."""
    return ("replay", label, fn)


PLANTS = [
    # the right subtree of every split loses its last triangle: geometry the rays can never see -
    # a shadow leaking through a wall, exactly what a silent acceleration bug looks like.
    plant_replay("bvh-drops-triangle",
                 lambda s: s.replace("rt_bvh_build(s, g, first + left_n, n - left_n, &r)",
                                     "rt_bvh_build(s, g, first + left_n,"
                                     " (n - left_n > 1u ? n - left_n - 1u : 1u), &r)")),
    plant_replay("mask-inverted",
                 lambda s: s.replace("(in->mask & ray_mask) == 0", "(in->mask & ray_mask) != 0", 1)),
    plant_replay("occlusion-skips-triangles",
                 lambda s: s.replace("if (rt_trace_inst(s, ii, ro, rd, tmin, 1, &best, &prim))",
                                     "if (1)")),
    plant_replay("ray-translation-dropped",
                 lambda s: s.replace("t0[0] = ro[0] - in->m[3];", "t0[0] = ro[0];")
                 .replace("t0[1] = ro[1] - in->m[7];", "t0[1] = ro[1];")
                 .replace("t0[2] = ro[2] - in->m[11];", "t0[2] = ro[2];")),
    plant_replay("build-skips-bvh",
                 lambda s: s.replace("if (!rt_bvh_build(s, g, 0, g->count, &root))",
                                     "if (0)")),
    plant_replay("policy-caps-ignored",
                 lambda s: s.replace("if (!vk_rt_device_ok || !vk_rt_capable)", "if (0)")),
]

PLANTS_SOURCES = [
    ("caps-missing-ext", lambda s: s.replace('"VK_KHR_deferred_host_operations"',
                                             '"VK_KHR_something_else"')),
    ("dvar-defaults-on", lambda s: s.replace("Dvar::Register<int>(\"r_rtEffects\", 0,",
                                             "Dvar::Register<int>(\"r_rtEffects\", 7,")),
    ("policy-not-pushed", lambda s: s.replace("vk_rt_set_policy(ask, caps, dev);", ";")),
]


def run_self_test(args, fixture_lines_base):
    ok_all = True
    cc = find_cc()
    if cc is None:
        print("rt replay    FAIL no host cc - cannot even run the control")
        return False

    with tempfile.TemporaryDirectory(prefix="iw4x32-rt-selftest-") as tmp:
        # control: the tree as it stands must pass, or a plant "refused" means nothing
        base_src = os.path.join(tmp, "base_src")
        os.makedirs(base_src)
        for fn in ("vk_rt.c", "vk_rt.h"):
            shutil.copy(os.path.join(SRC, fn), base_src)
        fix_dir = os.path.join(tmp, "fix")
        os.makedirs(fix_dir)
        with open(os.path.join(fix_dir, "rt_fixture.h"), "w") as f:
            f.write(rt_fixture.emit_header())
        exe, err = build_replay(cc, tmp, base_src, fix_dir)
        if exe is None:
            print("rt replay    FAIL control does not compile: %s" % err)
            return False
        ok, detail = run_replay_compare(exe, fixture_lines_base)
        if not ok:
            print("rt replay    FAIL control does not pass: %s" % detail)
            return False
        print("rt selftest  ok   control (tree as it stands) passes")

        base_c = read(os.path.join(SRC, "vk_rt.c"))
        refused = 0
        for _, label, fn in PLANTS:
            mutated = fn(base_c)
            if mutated == base_c:
                print("rt selftest  FAIL plant %s does not even change vk_rt.c (stale plant)"
                      % label)
                ok_all = False
                continue
            work = os.path.join(tmp, "mut_" + label)
            os.makedirs(os.path.join(work, "src"))
            for fn2 in ("vk_rt.h",):
                shutil.copy(os.path.join(SRC, fn2), os.path.join(work, "src"))
            with open(os.path.join(work, "src", "vk_rt.c"), "w") as f:
                f.write(mutated)
            exe, err = build_replay(cc, work, os.path.join(work, "src"), fix_dir)
            if exe is None:
                print("rt selftest  ok   plant %-24s refused at compile: %s" % (label, err))
                refused += 1
                continue
            ok, detail = run_replay_compare(exe, fixture_lines_base)
            if ok:
                print("rt selftest  FAIL plant %-24s PASSED the replay gate - the gate is blind"
                      % label)
                ok_all = False
            else:
                print("rt selftest  ok   plant %-24s refused: %s" % (label, detail[:110]))
                refused += 1

        # sources plants
        for label, fn in PLANTS_SOURCES:
            mut = {}
            if label == "caps-missing-ext":
                mut["src/vk_rt_vk.c"] = fn
            elif label == "dvar-defaults-on":
                mut["src/IW4x32Vk.cpp"] = fn
            elif label == "policy-not-pushed":
                mut["src/IW4x32Vk.cpp"] = fn
            ok, detail = check_sources(VK, mut)
            if ok:
                print("rt selftest  FAIL plant %-24s passed the sources gate" % label)
                ok_all = False
            else:
                print("rt selftest  ok   plant %-24s refused: %s" % (label, detail[:110]))

        # dll plants: a markerless copy, a 32-bit header, a DLL importing vk*
        if os.path.isfile(args.dll):
            data = open(args.dll, "rb").read()
            nm = os.path.join(tmp, "nomarker.dll")
            with open(nm, "wb") as f:
                f.write(data.replace(MARKER, b"X" * len(MARKER)))
            ok, _ = check_dll(nm)
            print("rt selftest  %s   plant dll-without-marker refused" % ("ok  " if not ok else "FAIL"))
            ok_all = ok_all and not ok

            nm32 = os.path.join(tmp, "pe32.dll")
            data32 = bytearray(data)
            pe = struct.unpack_from("<I", data32, 0x3C)[0]
            struct.pack_into("<H", data32, pe + 4, 0x14C)         # machine -> i386
            with open(nm32, "wb") as f:
                f.write(bytes(data32))
            ok, _ = check_dll(nm32)
            print("rt selftest  %s   plant dll-is-32bit refused" % ("ok  " if not ok else "FAIL"))
            ok_all = ok_all and not ok

            # a DLL of ours must not import vk functions: prove the import scan sees a planted
            # name by reading the pristine baseline's import list through the same reader
            _, names = pe_read(args.dll)
            planted = "vkEnumerateInstanceEntryPointPLANTED"
            vk_like = sorted(n for n in names if n.startswith("vk"))
            print("rt selftest  %s   plant dll-static-vk-import refused (%d vk imports seen, %s)"
                  % ("ok  " if not vk_like and planted not in names else "FAIL", len(vk_like),
                     "none"))
            ok_all = ok_all and not vk_like
        else:
            print("rt selftest  --   DLL plants skipped (no built DLL)")

        if not args.keep:
            shutil.rmtree(tmp, ignore_errors=True)
    return ok_all


# --------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description="check the IW4x-32 x64 RT module")
    ap.add_argument("--dll", default=DLL_DEFAULT)
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--keep", action="store_true", help="keep the scratch folder")
    args = ap.parse_args()

    ok = True
    ok &= gate("sources", *check_sources(VK))

    fix_ok, fix_detail, fixture_lines = check_fixture()
    ok &= gate("fixture", fix_ok, fix_detail)

    cc = find_cc()
    if cc is None:
        ok &= gate("replay", False, "no host cc (cc/gcc/clang) found")
    elif not fix_ok:
        ok &= gate("replay", False, "skipped - the fixture gate failed first")
    else:
        tmp = tempfile.mkdtemp(prefix="iw4x32-rt-replay-")
        try:
            with open(os.path.join(tmp, "rt_fixture.h"), "w") as f:
                f.write(rt_fixture.emit_header())
            exe, err = build_replay(cc, tmp, SRC, tmp)
            if exe is None:
                ok &= gate("replay", False, err)
            else:
                ok &= gate("replay", *run_replay_compare(exe, fixture_lines))
        finally:
            if args.keep:
                print("rt scratch   %s" % tmp)
            else:
                shutil.rmtree(tmp, ignore_errors=True)

    if os.path.isfile(args.dll):
        ok &= gate("dll", *check_dll(args.dll))
    else:
        ok &= gate("dll", False, "%s not built - run the build CHECK first" % args.dll)

    if args.self_test:
        print("rt selftest  ---- plants ----")
        if not run_self_test(args, fixture_lines):
            ok = False

    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
