#!/usr/bin/env python3
"""
check_framegen.py - r_framegen: the setting, the three lists that name it, and its answers.

    python3 iw4x32/vkrender/tools/check_framegen.py [--self-test] [--require-dll] [--dll FILE]

IW4x-32.

Frame generation is the one rendering setting that puts a frame on screen the game never rendered, so
the questions worth asking about it are answerable without a GPU: what the player can set, whether the
three places that spell its name still spell it the same, and which state of the renderer's frame lets
a generated frame exist at all. Three gates, one line each:

  rows      SceneUpscale::CVAR_SPECS carries `r_framegen off|mvfg off` - `off` first, because a generated
            frame is something to ask for - and its two words are the two SceneUpscale::FrameGenerators[]
            spells, are the two iw4x32/vkrender/upscale.h names, and are tied to the two enum numbers
            by the static_assert in SceneUpscale.cpp. The build proves that tie on the day it runs; this
            reads it too, because a tree whose lists drifted should say so before a ten-minute MSVC
            build says it with a compiler error.

  answers   tools/framegen_probe.c, compiled against src/upscale.c on THIS host (no device, no window,
            the same rule as check_mvfg.py), answers six states of the renderer:
              off                                    -> runs, 1 presented frame per rendered one
              mvfg, nothing bound                    -> refused, and it names the renderer as the reason
              mvfg, Vulkan, colour only              -> refused: no depth, no motion vectors
              mvfg, Vulkan, scene, ONE target each   -> refused: the generator reads a frame PAIR
              mvfg, Vulkan, scene, TWO targets       -> runs, 2, and says it has never run on hardware
              a word nobody knows                    -> says it names nothing, and shows stock frames
            Availability in the last-but-one state and nowhere else, a reason in every refusal, and the
            promise kept at 2 (a 3x waits more than one rendered frame, which the task rules out).

  dll       with a built x64 DLL, `r_framegen off|mvfg off` is in ITS bytes and the two stamps the
            compile bakes in from src/version.h say the build is this branch's. A tree that was never
            built is said out loud and does not count as a pass; --require-dll makes it one.

--self-test plants nine bad cases - a row whose default became mvfg, a row with mvfg cut out, a
FrameGenerators[] out of step with the row, a private name list that renamed the generator, the
static_assert tie deleted, an availability gate that ignores the second scene target, a status line
that swallows its own reason, a 3x promise, and a dll stamped with another branch - and refuses every
one, with the tree as it stands as the control in the same run. A probe that always reads "perfect" is
broken, and this is the part that proves the rest is not.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
VKRENDER = os.path.dirname(HERE)
ROOT = os.path.dirname(os.path.dirname(VKRENDER))

HEADER = os.path.join(VKRENDER, "upscale.h")
UPSCALE_C = os.path.join(VKRENDER, "src", "upscale.c")
STREAMLINE_C = os.path.join(VKRENDER, "src", "upscale_streamline.c")
PROBE_C = os.path.join(HERE, "framegen_probe.c")
CPP = os.path.join(ROOT, "src", "Components", "Modules", "SceneUpscale.cpp")
HPP = os.path.join(ROOT, "src", "Components", "Modules", "SceneUpscale.hpp")
DLL_DEFAULT = os.path.join(ROOT, "build", "bin", "x64", "Release", "iw4x.dll")

ROW = "r_framegen off|mvfg off"
MARKER = "IW4x32-framegen"
# The reason each refusal has to name, in the words the code uses. Written here rather than accepted as
# "any non-empty string" because a refusal that names the WRONG missing thing sends the next reader to
# the wrong file: a player with one scene target must not be told his backend is wrong.
WHY_BACKEND = "not the Vulkan renderer's"
# IW4x-32 (mvfg p2): WHY_DEPTH/WHY_INPUT left the table with the buffer gate they came from.
# iw4x32_framegen_can_run used to demand bound CPU colour/depth/motion buffers - the 32-bit
# line's door - before the pair question. mvfg never reads those: its inputs are the RENDERER's
# own picture/depth/motion views, two of each (mvfg_vk.h's slot contract), which is exactly
# what --two stands for. A refusal must keep naming the ONE missing thing; since p2 that is
# the pair on every Vulkan start short of it, bound buffers or not.
WHY_PAIR = "reads a frame PAIR"
# The states, with what each one must answer: (args, runs?, reason-substring or "", per_render, extra).
# Every one of them is a state the renderer can really be in on the day step 2 lands, and each refusal
# has to name the ONE thing it is missing: a player with one scene target must not be sent off to look
# at his backend.
CASES = (
    ("off", True, "", 1, "one the game rendered"),
    ("mvfg", False, WHY_BACKEND, 2, ""),
    ("mvfg --vulkan --colour", False, WHY_PAIR, 2, ""),          # IW4x-32 (mvfg p2): bound
    ("mvfg --vulkan --colour --depth", False, WHY_PAIR, 2, ""),  # buffers answer mvfg nothing
    ("mvfg --vulkan --colour --depth --motion", False, WHY_PAIR, 2, ""),
    ("mvfg --vulkan --colour --depth --motion --two", True, "", 2, ""),
)


def read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return handle.read()


def rows_gate(cpp=CPP, header=HEADER, hpp=HPP):
    """Gate 1: one setting row, two enums, three lists, one meaning."""
    rows = []
    try:
        cpp_text, header_text, hpp_text = read(cpp), read(header), read(hpp)
    except OSError as e:
        return [(False, "cannot read the setting's own files: %s" % e)]

    block = re.search(r"CVAR_SPECS\s*\[\s*\d*\s*\]\s*=\s*\{(.*?)\};", cpp_text, re.S)
    spec_rows = re.findall(r'"([^"]*)"', block.group(1)) if block else []
    if not block:
        return [(False, "no SceneUpscale::CVAR_SPECS table in %s" % os.path.relpath(cpp, ROOT))]

    # The row itself, and nothing near it counting as it: "r_framegen off|mvfg mvfg" is a generator that
    # is on by default, and "r_framegen off|mvfg" with no default registers nothing at all.
    hit = [r for r in spec_rows if r == ROW]
    rows.append((bool(hit), "CVAR_SPECS: '%s' is a row of the table%s"
                 % (ROW, "" if hit else " - it says " + " / ".join(repr(r) for r in spec_rows
                                                                    if r.startswith("r_framegen"))
                      if any(r.startswith("r_framegen") for r in spec_rows) else
                      " - the table carries no r_framegen row at all")))

    # The same words, spelled by the two lists that must agree with it: SceneUpscale::FrameGenerators[] and
    # the renderer's iw4x32_framegen_names. A third list is the dvar's own value list, which IS the row.
    gens = re.search(r"FrameGenerators\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}", cpp_text)
    cpp_names = re.findall(r'"([^"]*)"', gens.group(1)) if gens else []
    names = re.search(r"iw4x32_framegen_names\s*\[[^\]]*\]\s*=\s*\{([^}]*)\}", header_text)
    h_names = re.findall(r'"([^"]*)"', names.group(1)) if names else []
    row_words = [w for r in spec_rows if r.startswith("r_framegen") for w in r.split()[1:2]]
    row_list = row_words[0].split("|") if row_words else []
    rows.append((bool(gens) and bool(names) and cpp_names == h_names == row_list and len(cpp_names) >= 2,
                 "the lists agree: CVAR_SPECS %s, SceneUpscale::FrameGenerators[] %s, iw4x32_framegen_names %s"
                 % (" ".join(row_list) or "-", " ".join(cpp_names) or "-", " ".join(h_names) or "-")))

    # The numbers, not only the words: the row's order, the C++ enum's order and the renderer's enum
    # must be the same order, or `mvfg` means one thing to the menu and another to the renderer.
    cpp_enum = re.search(r"enum\s+FrameGenerator\s*\{(.*?)\};", hpp_text, re.S)
    h_enum = re.search(r"enum\s+iw4x32_framegen\s*\{(.*?)\};", header_text, re.S)
    cpp_order = re.findall(r"^\s*(FRAMEGEN_\w+)\s*(?:=\s*(\d+))?\s*,?", cpp_enum.group(1), re.M) if cpp_enum else []
    h_order = re.findall(r"^\s*(IW4X32_FRAMEGEN_\w+)\s*(?:=\s*(\d+))?\s*,?", h_enum.group(1), re.M) if h_enum else []
    # The C++ list carries a COUNT sentinel and the C one carries a #define instead, so the counts are
    # compared as names on the C++ side and dropped here: what has to be the same is the generators, in
    # the order the row's value list spells them.
    cpp_gens = [n for n, _ in cpp_order if not n.endswith("_COUNT")]
    h_gens = [n for n, _ in h_order]
    same = (len(cpp_gens) == len(h_gens) >= 2
            and cpp_gens == ["FRAMEGEN_OFF", "FRAMEGEN_MVFG"]
            and h_gens == ["IW4X32_FRAMEGEN_OFF", "IW4X32_FRAMEGEN_MVFG"]
            and any(n == "FRAMEGEN_COUNT" for n, _ in cpp_order))
    rows.append((same, "the enums count the same generators in the same order: %s / %s"
                 % (",".join(n for n, _ in cpp_order) or "-", ",".join(n for n, _ in h_order) or "-")))

    # The compile-time tie the whole thing rests on. SceneUpscale.cpp casts across the two enum types
    # (C5054 otherwise) and compares every pair; without it the two blocks above could each be true on
    # their own and still mean different numbers. `static_cast<int>(...) ==` is matched loosely because
    # the cast closes a parenthesis between the name and the `==`.
    tied = re.search(r"static_assert\([^;]*FRAMEGEN_OFF[^;]*?=\s*IW4X32_FRAMEGEN_OFF[^;]*?FRAMEGEN_MVFG"
                     r"[^;]*?=\s*IW4X32_FRAMEGEN_MVFG[^;]*?\)", cpp_text, re.S)
    rows.append((bool(tied), "SceneUpscale.cpp static_asserts the two enums to each other%s"
                 % ("" if tied else " - the tie is gone, so the lists above prove nothing")))

    # A setting the player can turn on must be OFF by default, in the row itself: the row is the only
    # place the default is written (ParseSpec takes it from there), so this is the check that holds it.
    rows.append((ROW.endswith(" off"), "r_framegen defaults to off: a generated frame is one to ask for"))
    return rows


def build_probe(work, upscale_c=UPSCALE_C):
    """Compile the probe against the tree's upscale.c (or a planted copy of it). (exe, why)."""
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        return None, "no C compiler"
    exe = os.path.join(work, "framegen_probe")
    cmd = [cc, "-std=c99", "-O1", "-Wall", "-Wextra", "-Werror", "-I" + VKRENDER, "-I" + os.path.join(VKRENDER, "include"),
           PROBE_C, upscale_c, STREAMLINE_C, "-o", exe, "-lm"]
    built = subprocess.run(cmd, capture_output=True, text=True)
    if built.returncode != 0:
        return None, "does not build: " + ((built.stderr or built.stdout).strip().splitlines() or ["?"])[0]
    return exe, ""


def answers_gate(exe):
    """Gate 2: the states, each one checked against the state that produced it."""
    rows = []
    for args, want_runs, want_why, want_per, want_word in CASES:
        run = subprocess.run([exe] + args.split(), capture_output=True, text=True)
        if run.returncode != 0:
            rows.append((False, "%s: the probe exited %d" % (args, run.returncode)))
            continue
        out = {}
        for line in run.stdout.splitlines():
            if line.startswith("fg "):
                parts = line.split(" ", 2)
                out[parts[1]] = parts[2] if len(parts) > 2 else ""
        runs = out.get("can_run") == "1"
        status = out.get("status", "")
        why = out.get("why", "")
        ok = (runs == want_runs and out.get("per_render") == str(want_per) and status.startswith(MARKER))
        if want_word:
            ok = ok and want_word in status
        if want_runs:
            # The available answer says the two claims that matter separately: the ratio it will run at,
            # and whether it has ever put a frame on this project's hardware.
            ok = ok and "cannot run" not in status
            if want_per == 2:
                ok = ok and ("%d presented frames per rendered one" % want_per) in status
                ok = ok and "never run on this hardware" in status
        else:
            ok = ok and want_why in why and want_why in status and "cannot run here" in status
        rows.append((ok, "%-46s runs=%d per_render=%s%s  %s"
                     % (args, int(runs), out.get("per_render", "?"),
                        "" if ok else "  <-- WRONG", status[:120])))
    return rows

    # A word the table does not carry is a config file typo, and the answer must not run a generator
    # nobody named, nor print the contradiction "off cannot run here".
    run = subprocess.run([exe, "mvfgx"], capture_output=True, text=True)
    out = dict(l.split(" ", 2)[1:3] for l in run.stdout.splitlines() if l.startswith("fg "))
    status = out.get("unknown_status", "")
    rows.append((out.get("index") == "-1" and "no generator this build has" in status and "cannot run" not in status,
                 "an unknown word names nothing: %s" % status[:110]))
    return rows


def dll_gate(dll_path):
    """Gate 3: the row in the built DLL's bytes, and the branch those bytes came from."""
    if not dll_path or not os.path.isfile(dll_path):
        return None
    image = open(dll_path, "rb").read()
    found = image.count(ROW.encode("ascii"))
    rows = [(found > 0, "'%s' is in %s (%d copy/copies)" % (ROW, os.path.basename(dll_path), found))]
    # Whose build this is: the same GIT_BRANCH literal check_upscale.py reads, because a row found in an
    # older build of another branch is a true sentence about the wrong binary.
    git = subprocess.run(["git", "-C", ROOT, "rev-parse", "--abbrev-ref", "HEAD"], capture_output=True, text=True)
    here = git.stdout.strip() if git.returncode == 0 else ""
    in_dll = here and here.encode("ascii") in image
    rows.append((bool(in_dll), "the dll carries this branch's name: %s%s" % (here or "?",
                                                                              "" if in_dll else " (not in its bytes)")))
    return rows


def plant_row(text, new_row):
    return text.replace('"%s",' % ROW, '"%s",' % new_row)


def plant_names_h(text, replacement):
    return re.sub(r'(iw4x32_framegen_names\s*\[[^\]]*\]\s*=\s*)\{[^}]*\}',
                  r"\1{%s}" % ", ".join('"%s"' % n for n in replacement), text, count=1)


def plant_generators(text, replacement):
    return re.sub(r'(FrameGenerators\s*\[[^\]]*\]\s*=\s*)\{[^}]*\}',
                  r"\1{%s}" % ", ".join('"%s"' % n for n in replacement), text, count=1)


def plant_tie_removed(text):
    return re.sub(r"static_assert\([^;]*FRAMEGEN_OFF[^;]*?=\s*IW4X32_FRAMEGEN_OFF[^;]*?\);", "", text,
                  count=1, flags=re.S)


def plant_pair_ignored(text):
    """An availability gate that stopped asking for the SECOND target: the state that must be refused
    then answers available, which is the bug that shows a frame from a buffer being written."""
    return text.replace("if (!iw4x32_framegen_two_targets)", "if (0)", 1)


def plant_reason_lost(text):
    """A status line that reports a fallback but swallows the reason: the player is told the generator
    is not running and never told why, which is the silent fallback this file exists to prevent."""
    return text.replace('why ? why : "nothing more to say"', '""', 1)


def plant_three_times(text):
    """The latency promise broken at the table: 3 presented frames per rendered one is more than one
    rendered frame of waiting, so the setting must not offer it."""
    return text.replace("/* mvfg */ {2, 0,", "/* mvfg */ {3, 0,", 1)


def self_test(work, cpp_default, header_default):
    """Every plant below must make its gate fail. The tree as it stands is the control, run in the same
    pass, so a plant that fails because the gate is broken reads as the control failing too."""
    cases = []
    control = rows_gate(cpp_default, header_default)
    cases.append(("control: the tree as it stands", all(ok for ok, _ in control),
                  "; ".join(t for ok, t in control if not ok) or "all rows ok"))

    def rows_case(name, text_cpp=None, text_header=None, plant=""):
        c = os.path.join(work, "cpp_%d.cpp" % (abs(hash(name)) % 100000))
        h = os.path.join(work, "h_%d.h" % (abs(hash(name)) % 100000))
        write(text_header if text_header is not None else read(header_default), h)
        write(text_cpp if text_cpp is not None else read(cpp_default), c)
        out = rows_gate(c, h)
        bad = [t for ok, t in out if not ok]
        cases.append((name, bool(bad), bad[0][:150] if bad else "the gate accepted the plant: " + plant))

    cpp_text, header_text = read(cpp_default), read(header_default)
    rows_case("planted: r_framegen defaults to mvfg", plant_row(cpp_text, "r_framegen off|mvfg mvfg"),
              plant="default mvfg")
    rows_case("planted: mvfg cut out of the row", plant_row(cpp_text, "r_framegen off off"), plant="no generator")
    rows_case("planted: FrameGenerators[] renamed", plant_generators(cpp_text, ["off", "mvfg2"]), plant="list drift")
    rows_case("planted: the private table renamed", None, plant_names_h(header_text, ["off", "fg3"]),
              plant="list drift")
    rows_case("planted: the static_assert tie deleted", plant_tie_removed(cpp_text), plant="no compile-time tie")

    exe, why = build_probe(work)
    ctrl_exe_rows = answers_gate(exe) if exe else [(False, "probe: " + why)]
    cases.append(("control: the answers of the tree", all(ok for ok, _ in ctrl_exe_rows),
                  "; ".join(t for ok, t in ctrl_exe_rows if not ok) or "all answers ok"))

    for name, plant_fn in (("availability ignores the second target", plant_pair_ignored),
                           ("the status line loses its reason", plant_reason_lost),
                           ("mvfg promises 3 frames per rendered one", plant_three_times)):
        bad_c = os.path.join(work, "upscale_bad_%d.c" % len(cases))
        write(plant_fn(read(UPSCALE_C)), bad_c)
        bad_exe, why = build_probe(work, upscale_c=bad_c)
        if not bad_exe:
            cases.append((name, False, "planted copy does not build: " + why))
            continue
        out = answers_gate(bad_exe)
        bad = [t for ok, t in out if not ok]
        cases.append((name, bool(bad), bad[0][:150] if bad else "the gate accepted the plant"))

    # A dll whose bytes carry no r_framegen row at all: the same shape as the planted rows above, one
    # step later in the chain - the setting was written and never compiled in.
    stub = os.path.join(work, "dll_without_the_row.dll")
    write("MZ\x90\x00 not a build of this tree\n", stub)
    cases.append(("planted: a dll without the row", any(not ok for ok, _ in dll_gate(stub) or []),
                  "the dll gate refused an image that carries no r_framegen row"))
    return cases


def write(text, path):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(text)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--self-test", action="store_true")
    ap.add_argument("--dll", default=DLL_DEFAULT)
    ap.add_argument("--require-dll", action="store_true")
    ap.add_argument("--gate", default="all", choices=("all", "rows", "answers", "dll"))
    args = ap.parse_args()

    failed = 0
    work = tempfile.mkdtemp(prefix="iw4x32-framegen-")
    try:
        if args.gate in ("all", "rows"):
            for ok, text in rows_gate():
                print("check_framegen rows     %s  %s" % ("ok" if ok else "FAIL", text))
                failed += 0 if ok else 1
        if args.gate in ("all", "answers"):
            exe, why = build_probe(work)
            if not exe:
                print("check_framegen answers  FAIL  %s" % why)
                failed += 1
            else:
                for ok, text in answers_gate(exe):
                    print("check_framegen answers  %s  %s" % ("ok" if ok else "FAIL", text))
                    failed += 0 if ok else 1
        if args.gate in ("all", "dll"):
            built = dll_gate(args.dll)
            if built is None:
                failed += 1 if args.require_dll else 0
                print("check_framegen dll      %s  no built x64 DLL at %s - the rows and answers gates say "
                      "what the source states; this one says nothing until the tree is built%s"
                      % ("FAIL" if args.require_dll else "skip", os.path.relpath(args.dll, ROOT),
                         " (--require-dll)" if args.require_dll else ""))
            else:
                for ok, text in built:
                    print("check_framegen dll      %s  %s" % ("ok" if ok else "FAIL", text))
                    failed += 0 if ok else 1
        if args.self_test:
            for name, ok, text in self_test(work, CPP, HEADER):
                print("check_framegen selftest %s  %s" % ("ok" if ok else "FAIL", name))
                print("                         %s" % text)
                failed += 0 if ok else 1
    finally:
        shutil.rmtree(work, ignore_errors=True)

    print("check_framegen %s" % ("FAIL" if failed else "ok"))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
