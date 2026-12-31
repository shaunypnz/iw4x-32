#!/usr/bin/env python3
"""check_gore.py - read the gore settings, the shipped wound art and the pool bounds off
this branch's source, its manifest, and the built x64 DLL.

    python3 iw4x32/tools/check_gore.py [DLL] [--self-test] [--json FILE]

Three gates:

  dvars    cg_goreLevel is in the DLL's own bytes with the spec's shape - row
           "cg_goreLevel 0 2 2 archived" of Gore::GORE_SPECS (src/Components/Modules/
           Gore.cpp), one string, one contiguous run of bytes, the same route
           check_upscale.py reads r_renderScale from. The override row ("cg_blood_override
           0 all_off") must be there too: the stock cg_blood 0 wins over all gore.
           A dll is only evidence about THIS tree, so it must carry this branch's name and
           this tree's r-tag. The stamp is OURS, not upstream's: the fork's Branding module
           renames the banner to "IW4x-32 r<rev>-<build>" (check_branding.py's want), so a
           fork dll holds no plain "IW4x rNNNN" string - the gate reads the branded row.

  assets   every shipped file in iw4x32/gore/assets/ is listed in manifest.json with its
           sha256, its Blender script is kept in the repo, and the script still rebuilds it:
           the check runs the generator into a temp folder and compares hashes. Kept means
           tracked in git, or listed in the queue's privatize manifest (.privatized in the
           private tree, file present at the resolved path) - the queue moves new files out
           of this public repo and symlinks them back, so git add never sticks on them. The
           generator is the same script Blender runs headless (-b --python); its pixel core
           is deterministic pure Python (documented in the script), so a rebuild is a
           claim about the file, not about a machine. IW4X32_BLENDER points at Blender for
           the extra claim that Blender itself runs the script (an import-smoke pass);
           the hash gate does not depend on Blender being installed.

  pool     the wound pool bounds are compiled in: the DLL's pool row and the constexprs
           in Gore.hpp must agree with the spec (body=8 total=256 oldest=drop) and with
           each other - art and settings drift, a pool cap silently halved does not.

  phys     part 2's own bounds, the same way: the gib row ("gib_pool total=48
           life=20000ms oldest=drop") against Gore.hpp's GIBS_TOTAL and GIB_LIFE_MS, and
           the spec tag row ("IW4X32-GORE2") that says which generation of the spec this
           dll carries. A limb pool that grew, or a life bound that ran long, is exactly
           the kind of change that reads fine in a source diff and costs frames in a
           32-player match.

--self-test plants the bad copies - a tampered asset byte, a deleted asset, a manifest
hash of another file's, a generator untracked in git and in no private manifest, a
goreLevel default flipped in the dll bytes, a pool row halved in the dll bytes, a gib row
halved, a gib life bound shortened, the spec tag of another generation, the part 2 art
dropped from the manifest, a dll of another branch - and requires that every one is caught. A gate that cannot see a bad copy
is not a gate. The good copy the queue makes real is planted too: a generator untracked in
git but listed in the private manifest with the file present must pass, or the gate
rejects every merged tree.

Exit 0 prints "ok", exit 1 names every problem.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
DLL_DEFAULT = os.path.join(ROOT, "build", "bin", "x64", "Release", "iw4x.dll")
GORE_DIR = os.path.join(ROOT, "iw4x32", "gore")
ASSETS_DIR = os.path.join(GORE_DIR, "assets")
MANIFEST = os.path.join(ASSETS_DIR, "manifest.json")
GORE_CPP = os.path.join(ROOT, "src", "Components", "Modules", "Gore.cpp")
GORE_HPP = os.path.join(ROOT, "src", "Components", "Modules", "Gore.hpp")

# The task's spec, written down once here as well as in the C++.
SPEC_DVAR = {"name": "cg_goreLevel", "min": 0, "max": 2, "default": 2, "archived": True}
SPEC_POOL = {"body": 8, "total": 256, "oldest": "drop"}
SPEC_ROWS = [
    b"IW4X32-GORE2",
    b"cg_goreLevel 0 2 2 archived",
    b"wound_pool body=8 total=256 oldest=drop",
    b"cg_blood_override 0 all_off",
]
# part 2: the flying limbs, bounded the same way (Gore.hpp GIBS_TOTAL / GIB_LIFE_MS).
SPEC_GIBS = {"total": 48, "life_ms": 20000, "oldest": "drop"}
# Every file the branch ships, so a copy that quietly dropped part 2's art is not "gore".
REQUIRED_ASSETS = [
    "wound_small.png", "wound_large.png", "wound_head.png",
    "blood_spray.png", "blood_mist.png",
    "gib_arm.png", "gib_leg.png", "gib_head.png", "stump.png",
]


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def git_out(*args):
    try:
        run = subprocess.run(["git", "-C", ROOT, *args], capture_output=True, text=True, timeout=30)
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return run.stdout.strip() if run.returncode == 0 else ""


def tree_stamp():
    """(revision, branch) as make_version_h.py stamps them into src/version.h (check_upscale's rule:
    read the same two git facts the build bakes, or a stale dll passes as fresh)."""
    tag = git_out("describe", "--tags", "--abbrev=0", "--match", "r[0-9]*")
    return (tag if re.fullmatch(r"r\d+", tag) else ""), (git_out("branch", "--show-current") or "release")


# ---------------------------------------------------------------------------- DLL gates

def load_dll(path):
    """(image, problem): a PE we accept, or None and why not."""
    try:
        with open(path, "rb") as handle:
            image = handle.read()
    except OSError as exc:
        return None, "cannot read the dll: %s" % exc
    if len(image) < 0x40 or image[:2] != b"MZ":
        return None, "%s is not a PE image (no MZ) - build it first" % os.path.basename(path)
    pe = int.from_bytes(image[0x3C:0x40], "little")
    if image[pe:pe + 4] != b"PE\0\0":
        return None, "%s is not a PE image (no PE header)" % os.path.basename(path)
    machine = int.from_bytes(image[pe + 4:pe + 6], "little")
    if machine != 0x8664:
        return None, "%s is machine 0x%x, not x64 (0x8664) - this check reads the x64 dll" % (
            os.path.basename(path), machine)
    return image, None


def check_dll_identity(image):
    rows = []
    rev, branch = tree_stamp()
    if not rev:
        return [(False, "this tree's r-tag could not be read (git describe --tags --match r[0-9]*) "
                        "- the dll cannot be placed")]
    if ("IW4x-32 " + rev + "-").encode("ascii") in image:
        rows.append((True, "the dll is a build of this tree's base: it says 'IW4x-32 %s-…'" % rev))
    else:
        says = sorted({m.decode("ascii") for m in re.findall(rb"IW4x-32 (r\d{3,6})-\d+", image)})
        rows.append((False, "the dll says %s and this tree is based on %s - rebuild it bounded "
                            "(run-bounded-build.sh ... build_iw4x_fork.sh . Release)"
                     % ("'IW4x-32 " + "' / 'IW4x-32 ".join(says) if says else "no r-tag at all", rev)))
    if image.count(branch.encode("ascii") + b"\x00"):
        rows.append((True, "the dll carries this branch's name: '%s'" % branch))
    else:
        rows.append((False, "the dll does not contain the branch name '%s' - it was built from "
                            "another branch" % branch))
    return rows


def parse_dvar_row(image):
    """(fields, problem). The spec row must be in the bytes, and say what the spec says."""
    want = SPEC_DVAR
    row = b"%s %d %d %d archived" % (want["name"].encode(), want["min"], want["max"], want["default"])
    if row not in image:
        # Was the dvar named at all? A flipped number is a different fault from no dvar.
        named = image.count(want["name"].encode() + b"\x00")
        return None, ("%r not in the dll: %s" % (row.decode(),
                    ("the dvar name is present %d time(s) but the spec row is not - the default or a "
                     "range changed" % named) if named else "the dvar is not registered at all"))
    return want, None


def parse_pool_rows(image, cpp_text):
    problems = []
    row = b"wound_pool body=%d total=%d oldest=%s" % (SPEC_POOL["body"], SPEC_POOL["total"],
                                                      SPEC_POOL["oldest"].encode())
    if row not in image:
        found = re.search(rb"wound_pool body=(\d+) total=(\d+) oldest=(\w+)", image)
        if not found:
            problems.append("no wound_pool row in the dll: the pool bounds were not compiled in")
        else:
            says = tuple(g.decode("ascii") for g in found.groups())
            problems.append("the dll's pool row is body=%s total=%s oldest=%s, the spec is body=%d "
                            "total=%d oldest=%s" % (*says, SPEC_POOL["body"],
                                                    SPEC_POOL["total"], SPEC_POOL["oldest"]))
    caps = dict(re.findall(r"WOUNDS_(PER_BODY|TOTAL)\s*=\s*(\d+)", cpp_text))
    hdr = {"body": int(caps["PER_BODY"]), "total": int(caps["TOTAL"])} if len(caps) == 2 else None
    if hdr is None:
        problems.append("Gore.hpp does not carry both WOUNDS_PER_BODY and WOUNDS_TOTAL constants")
    elif hdr["body"] != SPEC_POOL["body"] or hdr["total"] != SPEC_POOL["total"]:
        problems.append("Gore.hpp caps are body=%d total=%d, the spec is body=%d total=%d"
                        % (hdr["body"], hdr["total"], SPEC_POOL["body"], SPEC_POOL["total"]))
    return problems


def check_override(image):
    if SPEC_ROWS[3] in image:
        return []
    if b"cg_blood_override" in image:
        return ["the cg_blood_override row exists but does not say '0 all_off' - the stock blood "
                "dvar's priority changed"]
    return ["no cg_blood_override row: the dll does not promise cg_blood 0 wins over all gore"]


def check_spec_tag(image):
    """The gore spec generation, so a dll of the previous one cannot pass as this branch's."""
    if SPEC_ROWS[0] in image:
        return []
    says = sorted({m.group(1).decode("ascii") for m in re.finditer(rb"IW4X32-GORE(\d)", image)})
    return ["the dll's gore spec row is %s, this task's is %s - the module is not the one this "
            "check was written against" % (says or ["absent"], SPEC_ROWS[0].decode("ascii"))]


def parse_gib_rows(image, hpp_text):
    """part 2's bounds: the dll's gib row, Gore.hpp's constants, and the spec - three ways."""
    problems = []
    row = b"gib_pool total=%d life=%dms oldest=%s" % (SPEC_GIBS["total"], SPEC_GIBS["life_ms"],
                                                     SPEC_GIBS["oldest"].encode())
    if row not in image:
        found = re.search(rb"gib_pool total=(\d+) life=(\d+)ms oldest=(\w+)", image)
        if not found:
            problems.append("no gib_pool row in the dll: the limb bounds were not compiled in")
        else:
            says = tuple(g.decode("ascii") for g in found.groups())
            problems.append("the dll's gib row is total=%s life=%sms oldest=%s, the spec is "
                            "total=%d life=%dms oldest=%s"
                            % (*says, SPEC_GIBS["total"], SPEC_GIBS["life_ms"],
                               SPEC_GIBS["oldest"]))
    caps = dict(re.findall(r"(GIBS_TOTAL|GIB_LIFE_MS)\s*=\s*(\d+)", hpp_text))
    hdr = {"total": int(caps["GIBS_TOTAL"]), "life": int(caps["GIB_LIFE_MS"])} \
        if len(caps) == 2 else None
    if hdr is None:
        problems.append("Gore.hpp does not carry both GIBS_TOTAL and GIB_LIFE_MS constants")
    elif hdr["total"] != SPEC_GIBS["total"] or hdr["life"] != SPEC_GIBS["life_ms"]:
        problems.append("Gore.hpp limb bounds are total=%d life=%d, the spec is total=%d life=%d"
                        % (hdr["total"], hdr["life"], SPEC_GIBS["total"], SPEC_GIBS["life_ms"]))
    return problems


# ---------------------------------------------------------------------------- assets gate

def private_manifest_for(path):
    """(root, lines): the queue's privatize step moves every file new to a task out of this
    public repo into the project's private tree, symlinks it back, and lists it in the
    .privatized manifest at that root. Walk up from the resolved path to the first such
    manifest; (None, None) when there is none or it cannot be read."""
    parent = os.path.dirname(os.path.realpath(path))
    for _ in range(64):
        manifest = os.path.join(parent, ".privatized")
        if os.path.isfile(manifest):
            try:
                with open(manifest, encoding="utf-8", errors="replace") as handle:
                    lines = {line.strip() for line in handle if line.strip()}
            except OSError:
                return None, None
            return parent, lines
        if parent == os.path.dirname(parent):
            break
        parent = os.path.dirname(parent)
    return None, None


def generator_kept(gen_rel, gen_abs, tree):
    """(kept, how): a generator is kept in the repo when git tracks it (a repo tree only)
    or when the privatize manifest lists it with the file present at the resolved path."""
    if tree == ROOT and git_out("ls-files", "--error-unmatch", gen_rel):
        return True, "tracked in git"
    if os.path.isfile(gen_abs):
        root, lines = private_manifest_for(gen_abs)
        if root is not None and os.path.relpath(os.path.realpath(gen_abs), root) in lines:
            return True, "listed in the private manifest"
    return False, ""


def check_assets(manifest_path=None, assets_dir=None, tree=None, quick=False, blender_smoke=False):
    """(rows, problems). Every shipped file: manifest hash, tracked generator, rebuild hash.

    quick: stop after the cheap comparisons (self-test plants that fail there need no rebuild).
    blender_smoke: also prove headless Blender runs the generator (the real gate does; the
    self-test plants do not, so --self-test stays minutes instead of an hour).
    """
    tree = tree or ROOT
    manifest_path = manifest_path or MANIFEST
    assets_dir = assets_dir or ASSETS_DIR
    rows, problems = [], []
    try:
        with open(manifest_path) as handle:
            manifest = json.load(handle)
    except (OSError, ValueError) as exc:
        return [], ["manifest unreadable: %s" % exc]
    gen_rel = manifest.get("generator", "")
    gen_abs = os.path.join(tree, gen_rel)
    kept, how = generator_kept(gen_rel, gen_abs, tree)
    if not kept:
        problems.append("the Blender script %r is neither tracked in git nor listed in the "
                        "private manifest - the asset could not be rebuilt from the repo" % gen_rel)
    if not os.path.isfile(gen_abs):
        problems.append("the Blender script %r is not in the tree" % gen_rel)
        return rows, problems

    listed = {entry.get("file"): entry.get("sha256") for entry in manifest.get("assets", [])}
    on_disk = {f for f in os.listdir(assets_dir) if f.endswith(".png")}
    for wanted in REQUIRED_ASSETS:
        if wanted not in listed:
            problems.append("the manifest does not list %s - this branch ships it, so a copy "
                            "without it is an older part of the feature" % wanted)
        elif not listed[wanted]:
            problems.append("%s has no hash in the manifest" % wanted)
    for missing in sorted(set(listed) - on_disk):
        problems.append("manifest lists %s but the file is not shipped" % missing)
    for extra in sorted(on_disk - set(listed)):
        problems.append("%s is shipped but no manifest entry - an asset nobody can rebuild" % extra)
    if not listed and not problems:
        problems.append("the manifest lists no assets at all")
    if quick and problems:
        return rows, problems

    out_dir = tempfile.mkdtemp(prefix="gore_check_")
    try:
        run = subprocess.run([sys.executable, gen_abs, "--out", out_dir], capture_output=True,
                             text=True, timeout=600)
        if run.returncode != 0:
            problems.append("the generator exited %d: %s" % (run.returncode, run.stderr.strip()[:300]))
        rebuilt = set()
        for name in listed:
            path = os.path.join(out_dir, name)
            if not os.path.isfile(path):
                problems.append("the generator did not rebuild %s" % name)
                continue
            rebuilt.add(name)
            got = sha256(path)
            if got != listed[name]:
                problems.append("%s does not match the manifest: stored %s, rebuilt %s - the script "
                                "no longer rebuilds the shipped file" % (name, listed[name][:12], got[:12]))
        for name in sorted(rebuilt & set(listed)):
            shipped = os.path.join(assets_dir, name)
            if not os.path.isfile(shipped):
                problems.append("%s is not shipped" % name)
            elif sha256(shipped) != listed[name]:
                problems.append("%s on disk differs from the manifest hash (tampered copy)" % name)
            else:
                rows.append((True, name))
    finally:
        shutil.rmtree(out_dir, ignore_errors=True)

    blender = os.environ.get("IW4X32_BLENDER") or shutil.which("blender") or \
        os.path.expanduser("~/opt/blender/blender")
    if blender_smoke and os.path.isfile(blender):
        with tempfile.TemporaryDirectory() as smoke:
            probe = os.path.join(smoke, "probe.py")
            with open(probe, "w") as handle:
                handle.write("import runpy, sys\n"
                             "sys.argv = ['gen_textures.py', '--out', r'%s']\n"
                             "runpy.run_path(r'%s', run_name='__main__')\n" % (smoke, gen_abs))
            run = subprocess.run([blender, "-b", "--factory-startup", "--python", probe],
                                 capture_output=True, text=True, timeout=900)
        if run.returncode != 0:
            problems.append("blender -b --python on the generator exited %d: %s"
                            % (run.returncode, run.stdout.strip()[-200:]))
        else:
            rows.append((True, "blender headless runs the generator"))
    return rows, problems


# ---------------------------------------------------------------------------- runner

def run_all(dll_path):
    """(gate -> list[(ok, text)]), one entry per check, so --json and --self-test read it the same."""
    out = {}
    image, problem = load_dll(dll_path)
    if image is None:
        out["dvars"] = [(False, problem)]
        out["pool"] = [(False, "skipped: no dll")]
    else:
        out["dvars"] = check_dll_identity(image)
        fields, problem = parse_dvar_row(image)
        out["dvars"].append((fields is not None,
                             "cg_goreLevel default=%d range %d..%d archived: row in the dll's bytes"
                             % (fields["default"], fields["min"], fields["max"]) if fields else problem))
        hpp = open(GORE_HPP, encoding="utf-8").read() if os.path.isfile(GORE_HPP) else ""
        problems = parse_pool_rows(image, hpp)
        problems += check_override(image)
        out["pool"] = ([(True, "pool row, Gore.hpp caps and the cg_blood override agree with the spec")]
                       if not problems else [(False, p) for p in problems])
        problems = parse_gib_rows(image, hpp) + check_spec_tag(image)
        out["phys"] = ([(True, "gib row, Gore.hpp limb bounds and the spec tag agree")]
                       if not problems else [(False, p) for p in problems])
    rows, problems = check_assets(blender_smoke=True)
    out["assets"] = [(True, "%d asset(s) match the manifest and rebuild" % len(rows))] if rows else []
    out["assets"] += [(False, p) for p in problems]
    if not out["assets"]:
        out["assets"] = [(False, "no asset gate output at all")]
    return out


# ---------------------------------------------------------------------------- self test

def _self_test():
    """Plant a bad copy of every gate's subject; every plant must be caught - BY ITS OWN fault.

    A plant counts as caught when some gate fails, so if the REAL tree already fails a gate,
    every plant is "caught" for the same wrong reason and the self-test proves nothing. That
    happened once with a stale dll (the identity gate failed everywhere). Hence the base
    check first: the untouched dll and assets must pass every gate, or the self-test refuses
    to run."""
    image, problem = load_dll(DLL_DEFAULT)
    if image is None:
        print("self-test: %s - build the dll first (CHECK 1)" % problem)
        return 1
    rev, branch = tree_stamp()
    fails = []

    base = run_all_on(image, image_name="base")
    base_bad = [text for rows in base.values() for ok, text in rows if not ok]
    if base_bad:
        print("self-test: the UNMODIFIED dll fails the gates (%s) - every plant would be \"caught\" "
              "for that pre-existing reason instead of its own. Fix the build (CHECK 1) and rerun."
              % base_bad[0][:110])
        return 1
    a_rows, a_problems = check_assets(quick=True)
    if a_problems:
        print("self-test: the real assets fail the cheap gate (%s) - plants would be caught for "
              "that, not for themselves. Fix the asset tree first." % a_problems[0][:110])
        return 1
    print("  base clean: the real dll and assets pass - plants must now fail on their own")

    def expect_caught(name, gates):
        bad = [text for rows in gates.values() for ok, text in rows if not ok]
        if bad:
            print("  caught %-34s (%s)" % (name, bad[0][:80]))
        else:
            fails.append(name)
            print("  MISSED %-33s" % name)

    def expect_clean(name, gates):
        bad = [text for rows in gates.values() for ok, text in rows if not ok]
        if bad:
            fails.append(name)
            print("  MISSED %-33s (a good copy was rejected: %s)" % (name, bad[0][:80]))
        else:
            print("  clean  %-34s" % name)

    def flip(old, new):
        assert len(old) == len(new), "plants must keep the byte length"
        assert image.count(old) >= 1, "plant target missing: %r" % old
        return image.replace(old, new, 1)

    # 1: a default flipped in the dll bytes (range narrowed to 0..1)
    gates = run_all_on(flip(b"cg_goreLevel 0 2 2 archived", b"cg_goreLevel 0 1 2 archived"), image_name="t")
    expect_caught("dvar default flipped", gates)

    # 2: a pool total halved in the dll bytes
    gates = run_all_on(flip(b"wound_pool body=8 total=256 oldest=drop",
                            b"wound_pool body=8 total=128 oldest=drop"), image_name="t")
    expect_caught("pool total halved in dll", gates)

    # 3: the blood override row renamed
    gates = run_all_on(flip(b"cg_blood_override 0 all_off", b"cg_blood_priority 0 all_off"), image_name="t")
    expect_caught("cg_blood override row lost", gates)

    # 3b: part 2's limb pool halved in the dll bytes
    gates = run_all_on(flip(b"gib_pool total=48 life=20000ms oldest=drop",
                            b"gib_pool total=24 life=20000ms oldest=drop"), image_name="t")
    expect_caught("gib total halved in dll", gates)

    # 3c: a limb that lives longer than the bound
    gates = run_all_on(flip(b"gib_pool total=48 life=20000ms oldest=drop",
                            b"gib_pool total=48 life=60000ms oldest=drop"), image_name="t")
    expect_caught("gib life bound changed", gates)

    # 3d: the spec tag of the previous generation
    gates = run_all_on(flip(b"IW4X32-GORE2", b"IW4X32-GORE1"), image_name="t")
    expect_caught("gore spec tag of another generation", gates)

    # 4: the branch stamp wiped from the dll
    zeroed = image.replace(branch.encode("ascii") + b"\x00", bytes(len(branch) + 1))
    gates = run_all_on(zeroed, image_name="t")
    expect_caught("dll of another branch", gates)

    # 4b: the base r-tag moved (a dll built against another upstream revision) - every
    # branded stamp shifts together, like a real stale build would
    stale = image.replace(("IW4x-32 " + rev).encode("ascii"), ("IW4x-32 r%d" % (int(rev[1:]) - 1)).encode("ascii"))
    assert stale != image and len(stale) == len(image), "plant target missing: branded r-tag"
    gates = run_all_on(stale, image_name="t")
    expect_caught("dll built against another base", gates)

    # 5-8: the assets - tampered byte, deleted file, wrong hash, untracked generator
    with tempfile.TemporaryDirectory() as tmp:
        shutil.copytree(ASSETS_DIR, os.path.join(tmp, "assets"))
        a = os.path.join(tmp, "assets")

        data = bytearray(open(os.path.join(a, "wound_small.png"), "rb").read())
        data[2000] ^= 0x01
        open(os.path.join(a, "wound_small.png"), "wb").write(bytes(data))
        expect_caught("asset byte tampered", run_assets(a, MANIFEST))

        os.remove(os.path.join(a, "blood_mist.png"))
        expect_caught("asset deleted", run_assets(a, MANIFEST))

    with tempfile.TemporaryDirectory() as tmp:
        bad_manifest = os.path.join(tmp, "manifest.json")
        shutil.copytree(ASSETS_DIR, os.path.join(tmp, "assets"))
        m = json.load(open(MANIFEST))
        m["assets"][0]["sha256"] = "0" * 64
        json.dump(m, open(bad_manifest, "w"))
        expect_caught("manifest hash forged", run_assets(os.path.join(tmp, "assets"), bad_manifest))

        m = json.load(open(MANIFEST))
        m["generator"] = "iw4x32/gore/blender/not_committed.py"
        json.dump(m, open(bad_manifest, "w"))
        expect_caught("generator untracked", run_assets(os.path.join(tmp, "assets"), bad_manifest))

        # part 2's art quietly dropped from the manifest (and from disk): the older half of
        # the feature cannot pass as the whole of it
        shutil.rmtree(os.path.join(tmp, "assets"))
        shutil.copytree(ASSETS_DIR, os.path.join(tmp, "assets"))
        m = json.load(open(MANIFEST))
        m["assets"] = [e for e in m["assets"] if not e["file"].startswith(("gib_", "stump"))]
        json.dump(m, open(bad_manifest, "w"))
        for gone in ("gib_arm.png", "gib_leg.png", "gib_head.png", "stump.png"):
            os.remove(os.path.join(tmp, "assets", gone))
        expect_caught("part 2 art dropped", run_assets(os.path.join(tmp, "assets"), bad_manifest))

    # 9: the queue's privatize step - untracked in git, listed in the private manifest,
    #    file present: a good copy, must pass
    with tempfile.TemporaryDirectory() as tmp:
        priv = os.path.join(tmp, "priv")
        gen = os.path.join(priv, "iw4x32", "gore", "blender", "gen_textures.py")
        os.makedirs(os.path.dirname(gen))
        shutil.copyfile(os.path.join(ROOT, "iw4x32", "gore", "blender", "gen_textures.py"), gen)
        with open(os.path.join(priv, ".privatized"), "w") as handle:
            handle.write("iw4x32/gore/blender/gen_textures.py\n")
        tdir = os.path.join(tmp, "tree")
        tgen = os.path.join(tdir, "iw4x32", "gore", "blender")
        os.makedirs(tgen)
        os.symlink(gen, os.path.join(tgen, "gen_textures.py"))
        a = os.path.join(tmp, "assets")
        shutil.copytree(ASSETS_DIR, a)
        expect_clean("private-manifest generator: ok", run_assets(a, MANIFEST, tree=tdir))

    # 10: in the tree, untracked in git and in no private manifest: must fail
    with tempfile.TemporaryDirectory() as tmp:
        tdir = os.path.join(tmp, "tree")
        tgen = os.path.join(tdir, "iw4x32", "gore", "blender")
        os.makedirs(tgen)
        shutil.copyfile(os.path.join(ROOT, "iw4x32", "gore", "blender", "gen_textures.py"),
                       os.path.join(tgen, "gen_textures.py"))
        a = os.path.join(tmp, "assets")
        shutil.copytree(ASSETS_DIR, a)
        expect_caught("neither tracked nor private", run_assets(a, MANIFEST, tree=tdir))

    print("self-test: %d plant(s) missed" % len(fails))
    return 1 if fails else 0


def run_assets(assets_dir, manifest_path, tree=None):
    rows, problems = check_assets(manifest_path=manifest_path, assets_dir=assets_dir, tree=tree,
                                  quick=True)
    out = {"assets": [(True, "%d ok" % len(rows))] if rows else []}
    if problems:
        out["assets_problems"] = [(False, p) for p in problems]
    return out


def run_all_on(image, image_name):
    """run_all's dll/pool gates against a planted image in memory (assets gate runs real)."""
    gates = {}
    ident = check_dll_identity(image)
    fields, problem = parse_dvar_row(image)
    gates["dvars"] = ident + [(fields is not None, "row ok" if fields else problem)]
    try:
        cpp = open(GORE_HPP, encoding="utf-8").read()
    except OSError:
        cpp = ""
    problems = parse_pool_rows(image, cpp) + check_override(image)
    gates["pool"] = [(not problems, "pool ok") if not problems else (False, p) for p in problems]
    problems = parse_gib_rows(image, cpp) + check_spec_tag(image)
    gates["phys"] = [(not problems, "phys ok") if not problems else (False, p) for p in problems]
    return gates


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("dll", nargs="?", default=DLL_DEFAULT)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--json")
    args = parser.parse_args()

    if args.self_test:
        sys.exit(_self_test())

    gates = run_all(args.dll)
    failed = False
    report = {}
    for gate, rows in gates.items():
        report[gate] = [{"ok": ok, "text": text} for ok, text in rows]
        for ok, text in rows:
            print("%-7s %s %s" % (gate, "ok  " if ok else "FAIL", text))
            failed |= not ok
    if args.json:
        with open(args.json, "w") as handle:
            json.dump(report, handle, indent=2)
    print("ok" if not failed else "FAILED")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
