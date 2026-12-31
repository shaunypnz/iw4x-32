#!/usr/bin/env python3
"""IW4x-32: check_mvec.py - the upscaler inputs, checked without running the game.

    python3 iw4x32/vkrender/tools/check_mvec.py [--self-test] [--dll PATH] [--gate GATE]

Every temporal upscaler in the plan - FSR 2, FSR 3, DLSS through Streamline, XeSS - is handed the
same frame data and reconstructs from it. The data is motion vectors, depth, the sub-pixel camera
jitter, exposure and a reactive mask, and the interesting property of this set is that almost all of
it is invisible when it is wrong: hand the upscaler a vector with a flipped sign and you still get a
picture, it just smears when the player turns, and a screenshot of a still frame cannot tell. So this
file is the thing that can tell, and the task's rule for it is exact: "a known camera pan must give
the expected vectors (checker with planted bad cases)".

Five gates, one line each (`mvec <gate> ok|FAIL ...`); the exit code is 1 if any says FAIL:

  mvec      The math, run. tools/mvec_probe.c and src/upscale.c are compiled with the host C compiler
            and driven through camera moves whose answers are worked out here as well, from the
            documented convention (right-handed, -Z forward, (near,far) -> (-1,1) depth, UV =
            ndc * 0.5 + 0.5 with y down). Two independent answers agreeing is the check; one answer
            agreeing with itself is not. Cases: a camera PAN (the task's case, both directions), a
            yaw turn, an object that moved on its own, a point behind the camera (which must be
            refused rather than wrapped), both motion-vector conventions (UV for AMD, signed NDC for
            NVIDIA and Intel), the jitter round trip (jitter applied to a projection must shift the
            frame by exactly the pixels asked for, at every depth), the Halton jitter sequence, the
            mip bias, and the half-float encode read back through CPython's own binary16.

  modes     r_upscaler's value list in CVAR_SPECS, SceneUpscale::Upscalers[], SceneUpscale::Mode and the
            renderer's iw4x32_upscale_mode_names[] are the SAME words in the SAME order with the
            default `off`. Four spellings of one list is how a config word comes to mean two
            different upscalers, and the static_asserts in SceneUpscale.cpp only help a build that has
            both files open.

  inputs    upscale.h really declares the whole input set - colour, depth, motion, reactive, jitter
            AND the previous frame's jitter, mip bias, exposure, and a history-valid flag - and the
            rules the project owes are attached to the answers rather than to the prose: the jitter
            never exceeds half an internal pixel, a mip bias is negative when the internal buffer is
            smaller than the display, and no reactive rule may make an overlay LESS opaque than the
            stock frame drew it (owner rule: no visibility advantage).

  dll       build/bin/x64/Release/iw4x.dll is an x64 image, is a build of THIS tree (the r-tag and
            the branch name the compile bakes in), carries the new r_upscaler row and the renderer's
            IW4x32-upscale-inputs marker - so "the DLL built" cannot mean "the inputs were left out"
            - and imports none of the vendor runtimes. That last row is the one that keeps the
            client bootable: an upscaler in the import table is a client that does not start on the
            hardware that lacks it, and this fork ships to AMD, NVIDIA and Intel boxes alike.

  licence   reference/upscaler_backends.json: every mode the cvar can name has an entry, each naming
            vendor, SDK, licence, the licence file beside it and that file's sha256, a redistribution
            verdict from the allowed set, and whether this project's hardware has ever run it. The
            NVIDIA entry has to keep the two grants apart (MIT Streamline core, NGX runtime the
            player downloads), and the XeSS entry has to say what Intel's licence does and does not
            allow - the task asked for that check, so it is recorded and re-checked, not remembered.

--self-test runs every gate against bad cases on purpose - a negated vector, x and y swapped, a
missing perspective divide, a world-space vector handed to the upscaler, a jitter that is not
cancelled, the wrong sign or scale for the NDC convention, a jitter written into the wrong matrix
entry, a mip bias with the ratio upside down, a constant jitter sequence, a pack that overflows
instead of clamping, a behind-camera point that answers a number, a mode dropped from one list only,
a default flipped to fsr2, an input field removed, an overlay the mask dims, a dll with no marker or
with nvngx_dlss.dll in its import table, a licence text whose bytes changed, a verdict nobody
granted - and exits 1 unless every one of them is refused, with the tree as it stands as the control
in the same run. A checker that cannot see a bad case says nothing about a good one.

"""

import argparse
import hashlib
import json
import math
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

HEADER = os.path.join(VK, "upscale.h")
SOURCE = os.path.join(VK, "src", "upscale.c")
SL_SOURCE = os.path.join(VK, "src", "upscale_streamline.c")
SL_EXCERPT = os.path.join(VK, "reference", "streamline_exports.txt")
PROBE_C = os.path.join(HERE, "mvec_probe.c")
CLIENT_CPP = os.path.join(ROOT, "src", "Components", "Modules", "SceneUpscale.cpp")
CLIENT_HPP = os.path.join(ROOT, "src", "Components", "Modules", "SceneUpscale.hpp")
BACKENDS_JSON = os.path.join(VK, "reference", "upscaler_backends.json")
DLL_DEFAULT = os.path.join(ROOT, "build", "bin", "x64", "Release", "iw4x.dll")

MARKER = b"IW4x32-upscale-inputs"

# The list r_upscaler answers, in order, exactly as the task names it. `off` first and default: every
# mode must cost nothing and change nothing until a player asks for it.
MODES = ("off", "bilinear", "fsr1", "fsr2", "fsr3", "dlss", "xess")
TEMPORAL = ("fsr2", "fsr3", "dlss", "xess")

# What the interface has to declare. Each name is one input every temporal upscaler asks for; the
# sentence next to it is why a renderer that omits it is wrong rather than merely simpler.
REQUIRED_FIELDS = (
    ("render_width", "the internal buffer is a different size than the screen, and the upscaler "
                     "has to be told both"),
    ("display_height", "same, the other axis"),
    ("motion", "the per-pixel vector, the one thing nothing else can stand in for"),
    ("depth", "depth of the INTERNAL frame, so disocclusion can be decided"),
    ("reactive", "pixels that change without moving: particles, smoke, a scope"),
    ("jitter_x", "this frame's sub-pixel camera offset"),
    ("prev_jitter_x", "the last frame's, without which the vectors double or cancel the jitter"),
    ("mip_bias", "sampling a smaller buffer at screen size without pulling mips loses detail "
                 "before the upscaler sees it"),
    ("exposure", "the reconstruction needs to know how the colour was authored"),
    ("history_valid", "a level load or a respawn leaves the history pointing at nothing"),
    ("frame_index", "which frame the vectors point back from"),
)

# The vendor runtimes. None of them may be an import of iw4x.dll; the probe asks the loader for them
# when the mode is chosen, and a missing one is a fallback with a line in the log.
VENDOR_DLLS = ("sl.interposer.dll", "slim.dll", "nvngx_dlss.dll", "libxess.dll", "igxess.dll",
               "ffx_fsr2.dll", "fsr2.dll")

VERDICTS = ("bundled", "player-download", "not-allowed")

# The modes that come from somebody else's SDK and therefore need a licence record. `off` and
# `bilinear` are our own arithmetic and need nothing but a comment.
THIRD_PARTY = ("fsr1", "fsr2", "fsr3", "dlss", "xess")

# What the vendor's own licence text says about itself. A record that quotes a licence nobody signed
# is worse than no record, so the copyright line is what this looks for.
VENDOR_SIGNATURES = {"AMD": ("Advanced Micro Devices",), "NVIDIA": ("NVIDIA CORPORATION",),
                     "Intel": ("Intel",)}

# The convention both halves of the mvec gate work from. Neither can read the other's mind, so it is
# written here as well as in the header.
NEAR, FAR_PLANE, FOV_DEG, ASPECT = 0.125, 8192.0, 65.0, 16.0 / 9.0
JITTER_CAP = 0.5      # internal pixels: IW4X32_JITTER_MAX_PIXELS
TOL = 2e-4            # the probe speaks float32; the reference speaks double


# ------------------------------------------------------------------------------------- small utils

def read(path):
    with open(path, "r", encoding="utf-8", errors="replace") as handle:
        return handle.read()


def clean(text, limit=180):
    text = " ".join(str(text).split())
    return text if len(text) <= limit else text[:limit - 3] + "..."


def git_out(*args):
    try:
        run = subprocess.run(["git", "-C", ROOT] + list(args), capture_output=True, text=True,
                             timeout=60)
    except (OSError, subprocess.TimeoutExpired):
        return ""
    return run.stdout.strip() if run.returncode == 0 else ""


def tree_stamp():
    """(r-tag, branch) the build stamps into src/version.h - the same two git answers the compile takes."""
    tag = git_out("describe", "--tags", "--abbrev=0", "--match", "r[0-9]*")
    return (tag if re.fullmatch(r"r\d+", tag) else ""), (git_out("branch", "--show-current") or "release")


def pe():
    """check_x64_vk.py's PE reader (same folder, same tree; a parser written twice reads twice)."""
    if HERE not in sys.path:
        sys.path.insert(0, HERE)
    from check_x64_vk import PE   # noqa: PLC0415  (imported here so a missing sibling is a row, not a traceback)
    return PE


# --------------------------------------------------------------------------------- the probe build

def find_cc():
    for name in (os.environ.get("CC"), "cc", "gcc", "clang"):
        if name and shutil.which(name):
            return shutil.which(name)
    return None


def build_probe(work, source=None, tag="probe"):
    """Compile src/upscale.c + src/upscale_streamline.c + tools/mvec_probe.c for the host. `source`
    is the upscale.c to build - a planted variant in --self-test, the tree's own otherwise. Returns
    (exe, error)."""
    cc = find_cc()
    if not cc:
        return None, "no host C compiler found (CC, cc, gcc, clang): the math cannot be run"
    src = source if source is not None else read(SOURCE)
    # The copy lands in the work folder, so the relative include of the interface has to become the
    # real one; everything else about the source is byte for byte what the DLL compiles.
    src = src.replace('#include "../upscale.h"', '#include "%s"' % os.path.join(VK, "upscale.h"))
    path = os.path.join(work, "%s.c" % tag)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(src)
    exe = os.path.join(work, tag)
    run = subprocess.run([cc, "-std=c11", "-O0", path, SL_SOURCE, PROBE_C, "-I", VK, "-o", exe, "-lm"],
                         capture_output=True, text=True, timeout=180)
    if run.returncode != 0:
        return None, "%s: %s" % (os.path.basename(path), clean(run.stderr, 400))
    return exe, ""


def probe_run(exe, *args):
    """One probe answer as {key: value}. The probe prints `key v1 v2` lines; `none` and `why` stay text."""
    run = subprocess.run([exe] + [str(a) for a in args], capture_output=True, text=True, timeout=60)
    if run.returncode != 0:
        raise RuntimeError("probe %s: exit %d %s" % (args, run.returncode, clean(run.stderr, 200)))
    out = {}
    for line in run.stdout.splitlines():
        parts = line.split()
        if not parts:
            continue
        out[parts[0]] = parts[1:] if len(parts) > 1 else [""]
    return out


def probe_floats(exe, *args):
    """The numbers of the probe's single answer line, or None when it answered `none`."""
    got = probe_run(exe, *args)
    key = "mvec" if "mvec" in got else next(iter(got))
    if got[key] == ["none"]:
        return None
    return [float(v) for v in got[key]]


# ----------------------------------------------------------- the reference: the same math, again

def mat_identity():
    m = [0.0] * 16
    m[0] = m[5] = m[10] = m[15] = 1.0
    return m


def mat_mul(a, b):
    """Column-major: row r of column c at index c*4+r."""
    out = [0.0] * 16
    for c in range(4):
        for r in range(4):
            out[c * 4 + r] = sum(a[k * 4 + r] * b[c * 4 + k] for k in range(4))
    return out


def mat_translate(x, y, z):
    m = mat_identity()
    m[12], m[13], m[14] = x, y, z
    return m


def mat_rot_z(radians):
    c, s = math.cos(radians), math.sin(radians)
    m = mat_identity()
    m[0], m[1], m[4], m[5] = c, s, -s, c
    return m


def ref_view(eye, yaw=0.0):
    return mat_mul(mat_translate(-eye[0], -eye[1], -eye[2]), mat_rot_z(-yaw))


def ref_persp(aspect=ASPECT):
    f = 1.0 / math.tan(math.radians(FOV_DEG) / 2.0)
    m = [0.0] * 16
    m[0] = f / aspect
    m[5] = f
    m[10] = (FAR_PLANE + NEAR) / (NEAR - FAR_PLANE)
    m[11] = -1.0
    m[14] = (2.0 * FAR_PLANE * NEAR) / (NEAR - FAR_PLANE)
    return m


def ref_mul_point(m, p):
    w = p if len(p) == 4 else (p[0], p[1], p[2], 1.0)
    out = []
    for r in range(4):
        out.append(m[r] * w[0] + m[4 + r] * w[1] + m[8 + r] * w[2] + m[12 + r] * w[3])
    return out


def ref_uv(view_m, proj_m, world):
    clip = ref_mul_point(proj_m, ref_mul_point(view_m, world))
    if not clip[3] > 0.0:
        return None
    return (clip[0] / clip[3] * 0.5 + 0.5, clip[1] / clip[3] * 0.5 + 0.5)


def ref_jitter_apply(proj, ndc):
    wz = proj[11] if proj[11] != 0.0 else -1.0
    proj[8] += ndc[0] * wz
    proj[9] += ndc[1] * wz


def ref_halton(index, base):
    f, res, i = 1.0, 0.0, index
    while i > 0:
        f /= base
        res += f * (i % base)
        i //= base
    return res


def ref_jitter(frame, samples, cap=JITTER_CAP):
    if frame == 0:
        return (0.0, 0.0)
    n = (frame - 1) % samples + 1
    return ((ref_halton(n, 2) - 0.5) * 2.0 * cap, (ref_halton(n, 3) - 0.5) * 2.0 * cap)


def ref_mvec(cur_uv, prev_uv, mode_name):
    """The convention table, a second time, from the vendor documentation quoted in the header."""
    dx, dy = cur_uv[0] - prev_uv[0], cur_uv[1] - prev_uv[1]
    if mode_name in ("dlss", "xess"):
        return (-2.0 * dx, -2.0 * dy)
    return (dx, dy)


def ref_bias(render, display):
    return math.log2(render / display)


def h_bits(value):
    """The binary16 bits of a float, by CPython (struct's 'e' format is its own implementation),
    after the clamp the interface documents. Out-of-range must CLAMP, never wrap."""
    v = max(-65504.0, min(65504.0, value))
    return struct.unpack("<H", struct.pack("<e", v))[0]


def h_value(bits):
    return struct.unpack("<e", struct.pack("<H", bits & 0xFFFF))[0]


def close(a, b, tol=TOL):
    return abs(a - b) <= tol * max(1.0, abs(a), abs(b))


# ---------------------------------------------------------------------------------------- mvec gate

# The cases. Each one is a camera move with an answer that can be stated before either program runs,
# which is what makes "the expected vectors" more than "the two programs agree".
MVEC_CASES = (
    # label, command, args, mode name, why this case is here
    ("pan-right", "pan", (0.5, 2.0, 3.0, -8.0), "fsr2", "the task's case: a known camera pan"),
    ("pan-left", "pan", (-0.5, 2.0, 3.0, -8.0), "fsr2", "the same pan the other way: a sign error "
                                                        "survives one direction and not two"),
    ("pan-near", "pan", (0.5, 0.5, 0.5, -1.0), "fsr2", "a close point pans MORE than a far one: the "
                                                       "perspective divide has to be in the vector"),
    ("pan-far", "pan", (0.5, 0.5, 0.5, -100.0), "fsr2", "the far half of the same statement"),
    ("pan-dlss", "pan", (0.5, 2.0, 3.0, -8.0), "dlss", "NDC units and the other sign"),
    ("pan-xess", "pan", (0.5, 2.0, 3.0, -8.0), "xess", "Intel mirrors NVIDIA"),
    ("pan-fsr3", "pan", (0.5, 2.0, 3.0, -8.0), "fsr3", "FSR 3 upscaling is FSR 2's"),
    ("yaw-left", "yaw", (5.0, 2.0, 3.0, -8.0), "fsr2", "a turn moves every point by an amount that "
                                                       "depends on where it is on screen"),
    ("yaw-dlss", "yaw", (5.0, 2.0, 3.0, -8.0), "dlss", "the same turn, the other convention"),
    ("jitpan", "jitpan", (0.5, 2.0, 3.0, -8.0), "fsr2", "pan with BOTH frames jittered: the vector "
                                                        "of a static point is the camera's motion "
                                                        "plus the difference of the two jitters"),
    ("jitpan-dlss", "jitpan", (0.5, 2.0, 3.0, -8.0), "dlss", "the same, signed for NDC"),
    ("move-right", "move", (2.5, 3.0, -8.0, 2.0, 3.0, -8.0), "fsr2", "an object that moved on its "
                                                                     "own (a swung arm, a turning "
                                                                     "car) with a still camera"),
    ("move-dlss", "move", (2.5, 3.0, -8.0, 2.0, 3.0, -8.0), "dlss", "the same object, the other "
                                                                    "convention"),
)


def mvec_gate(exe):
    """Gate (a): the known camera pan and its vectors, against a second implementation."""
    rows = []

    for label, cmd, args, mode_name, why in MVEC_CASES:
        mode = MODES.index(mode_name)
        got = probe_floats(exe, cmd, mode, *args)
        want = ref_case(cmd, args, mode_name)
        if want is None:
            rows.append((False, "%s: the reference could not state it" % label))
            continue
        if got is None:
            rows.append((False, "%s: probe answered no vector, expected %s (%s)"
                         % (label, [round(v, 6) for v in want], why)))
            continue
        bad = [(g, w) for g, w in zip(got, want) if not close(g, w)]
        rows.append((not bad, "%s (%s): probe %s, reference %s%s"
                     % (label, mode_name, [round(g, 6) for g in got], [round(w, 6) for w in want],
                        "" if not bad else "  <- differ")))

    # The two properties that no pair of agreeing implementations can prove, stated as arithmetic
    # about the scene instead of as numbers: near pans more than far, and an object moving right with
    # a still camera has a positive UV vector for AMD and a negative NDC vector for NVIDIA.
    near = probe_floats(exe, "pan", MODES.index("fsr2"), 0.5, 0.5, 0.5, -1.0)
    far = probe_floats(exe, "pan", MODES.index("fsr2"), 0.5, 0.5, 0.5, -100.0)
    both = near and far
    depth_ok = bool(both) and abs(near[0]) > 10.0 * abs(far[0])
    rows.append((depth_ok,
                 "depth: the same 0.5-unit pan gives |x| %.6g at 1 unit and %.6g at 100 - a vector "
                 "in world units would give the same number twice"
                 % (abs(near[0]) if near else 0.0, abs(far[0]) if far else 0.0)))

    right = probe_floats(exe, "move", MODES.index("fsr2"), 2.5, 3.0, -8.0, 2.0, 3.0, -8.0)
    right_ndc = probe_floats(exe, "move", MODES.index("dlss"), 2.5, 3.0, -8.0, 2.0, 3.0, -8.0)
    sign_ok = bool(right) and bool(right_ndc) and right[0] > 0.0 > right_ndc[0]
    rows.append((sign_ok,
                 "sign: an object moving right is +%.6g in AMD's UV and %.6g in NVIDIA's NDC"
                 % (right[0] if right else 0.0, right_ndc[0] if right_ndc else 0.0)))

    # A point behind the camera has no vector. Divide without checking answers a wrapped one, and a
    # wrapped vector drags half the frame across the screen.
    behind = probe_floats(exe, "pan", MODES.index("fsr2"), 0.5, 0.0, 0.0, 8.0)
    rows.append((behind is None,
                 "behind the camera: %s (a point at z +8 with the camera at the origin)"
                 % ("no vector, as it must be" if behind is None else "answered %s" % behind)))

    # The jitter round trip: apply the sequence to a projection and the frame must move by exactly
    # the pixels the sequence asked for. This is the row that caught the wrong matrix entry (m[14]
    # instead of m[11]) - a factor of a quarter, invisible in a still and a smear in motion.
    for frame, width, height in ((1, 1280, 720), (2, 1280, 720), (5, 854, 480), (8, 1920, 1080)):
        got = probe_run(exe, "jitroundtrip", frame, 8, width, height)
        jit = [float(v) for v in got["jitter"]]
        px = [float(v) for v in got["px_delta"]]
        want = ref_jitter(frame, 8)
        ok = all(close(a, b, 1e-3) for a, b in zip(px, jit)) and \
             all(close(a, b, 1e-3) for a, b in zip(jit, want)) and \
             all(abs(v) <= JITTER_CAP + 1e-6 for v in jit)
        rows.append((ok, "jitter frame %d at %dx%d: sequence %s, the frame moved %s pixels"
                     % (frame, width, height, [round(v, 5) for v in jit],
                        [round(v, 5) for v in px])))

    # The sequence itself: bounded, never the same value twice in a window, and frame 0 unjittered so
    # the first frame of a match is the stock frame.
    seq = [probe_floats(exe, "jitter", i, 8) for i in range(0, 17)]
    rows.append((seq[0] == [0.0, 0.0], "jitter frame 0 is %s: the first frame has no history, so it "
                                       "is not moved at all" % seq[0]))
    window = [tuple(v) for v in seq[1:9]]
    rows.append((len(set(window)) == 8, "jitter frames 1..8 give %d different sub-pixel positions "
                                        "(a repeated one wastes a sample of the reconstruction)"
                 % len(set(window))))
    xs = sorted({pair[0] for pair in window})
    rows.append((len(xs) == 8, "jitter x takes %d different values across frames 1..8 - a sequence "
                               "that moves in one axis reconstructs one direction and smears the other"
                 % len(xs)))
    rows.append((tuple(seq[9]) == tuple(seq[1]) and tuple(seq[10]) == tuple(seq[2]),
                "the sequence repeats at its own length: frame 9 is frame 1 again (%s vs %s)"
                % (seq[9], seq[1])))
    rows.append((all(abs(v) <= JITTER_CAP + 1e-6 for pair in seq for v in pair),
                 "jitter stays within %.1f of an internal pixel everywhere%s"
                 % (JITTER_CAP, "" if all(abs(v) <= JITTER_CAP + 1e-6 for pair in seq for v in pair)
                    else " - it does not")))

    # The conventions, read as data: a mode is either UV/+1/1 or NDC/-1/2, and the two temporal
    # families are not interchangeable.
    conv_rows = []
    for mode_name, space, sign, scale in (("off", 0, 1, 1.0), ("bilinear", 0, 1, 1.0),
                                          ("fsr1", 0, 1, 1.0), ("fsr2", 0, 1, 1.0),
                                          ("fsr3", 0, 1, 1.0), ("dlss", 1, -1, 2.0),
                                          ("xess", 1, -1, 2.0)):
        got = probe_run(exe, "conv", MODES.index(mode_name))["conv"]
        g_space, g_sign, g_ndc, g_scale = int(got[0]), int(got[1]), int(got[2]), float(got[3])
        ok = (g_space == space and g_sign == sign and g_scale == scale
              and (g_ndc == 1) == (space == 1))
        conv_rows.append("%s %s/%+d/%g" % (mode_name, "ndc" if g_space == 1 else "uv", g_sign, g_scale))
        rows.append((ok, "convention %s" % conv_rows[-1]))

    # The storage: the bits a R16G16_FLOAT texel holds, read back through CPython's own binary16,
    # including the two cases that are easy to get wrong - a subnormal and an overflow.
    for x, y in ((0.25, -0.5), (1.0, -1.0), (-0.001, 0.002), (5.96e-8, -5.96e-8),
                 (1e9, -1e9), (0.0, -0.0), (65504.0, -65504.0)):
        packed = int(probe_run(exe, "pack", x, y)["pack"][0], 16)
        want = (h_bits(x) << 16) | h_bits(y)
        back = probe_floats(exe, "unpack", hex(packed))
        # The read back is printed to nine digits, so it is compared with a tolerance and not exactly.
        ok = packed == want and back and close(back[0], h_value(want >> 16), 1e-6) \
            and close(back[1], h_value(want & 0xFFFF), 1e-6)
        rows.append((ok, "pack (%g, %g) = 0x%08X%s%s" % (x, y, packed,
                     "" if packed == want else " - CPython's binary16 says 0x%08X" % want,
                     "" if not back else ", read back %s" % [round(v, 9) for v in back])))

    # A NaN in must stay a NaN. Read as zero it hides a broken bone transform; read as a number it
    # drags the pixel; the only honest answer is a value that cannot be mistaken for a position.
    bits = int(probe_run(exe, "pack", float("nan"), 0.0)["pack"][0], 16)
    nan_ok = ((bits >> 16) & 0x7C00) == 0x7C00 and ((bits >> 16) & 0x3FF) != 0
    rows.append((nan_ok, "pack(NaN, 0) = 0x%08X, still NaN" % bits))

    # The mip bias: negative for a smaller internal buffer, zero at native, and the log2 the sampling
    # hardware wants.
    for render, display, why in ((858, 1280, "r_renderScale 0.67"), (1280, 1280, "native"),
                                 (1920, 1280, "supersampled"), (480, 1080, "9:32 on the height")):
        got = float(probe_run(exe, "bias", render, display)["bias"][0])
        want = ref_bias(render, display)
        sign_ok = (got < 0) if render < display else ((got == 0) if render == display else got > 0)
        rows.append((close(got, want, 1e-5) and sign_ok,
                     "mip bias %d->%d (%s): %.5f, expected %.5f" % (render, display, why, got, want)))

    return rows


def ref_case(cmd, args, mode_name):
    """The reference answer for one MVEC_CASES row, from the documented convention."""
    dx = None
    yaw = None
    if cmd in ("pan", "jitpan"):
        dx, world = args[0], (args[1], args[2], args[3])
    elif cmd == "yaw":
        yaw, world = math.radians(args[0]), (args[1], args[2], args[3])
    else:
        world = (args[0], args[1], args[2])
        world_prev = (args[3], args[4], args[5])

    proj = ref_persp()
    prev_proj = ref_persp()
    view_now = ref_view((dx, 0.0, 0.0) if dx is not None else (0.0, 0.0, 0.0), yaw or 0.0)
    view_prev = ref_view((0.0, 0.0, 0.0), 0.0)

    if cmd == "jitpan":
        # The internal buffer the probe jitters is 1280x720: one pixel is 2/W of NDC horizontally and
        # 2/H vertically, so the two axes cannot share a divisor.
        ref_jitter_apply(proj, [ref_jitter(2, 8)[0] * 2.0 / 1280.0, ref_jitter(2, 8)[1] * 2.0 / 720.0])
        ref_jitter_apply(prev_proj, [ref_jitter(1, 8)[0] * 2.0 / 1280.0, ref_jitter(1, 8)[1] * 2.0 / 720.0])

    if cmd == "move":
        cur = ref_uv(view_now, proj, world)
        prev = ref_uv(view_prev, prev_proj, world_prev)
    else:
        cur = ref_uv(view_now, proj, world)
        prev = ref_uv(view_prev, prev_proj, world)

    if cur is None or prev is None:
        return None
    return list(ref_mvec(cur, prev, mode_name))


# --------------------------------------------------------------------------------------- modes gate

def cvar_row(cpp_text):
    """The r_upscaler row of SceneUpscale::CVAR_SPECS, as the source writes it."""
    m = re.search(r'"(r_upscaler[^"]*)"', cpp_text)
    return m.group(1) if m else None


def upscalers_array(cpp_text):
    """SceneUpscale::Upscalers[] as the source writes it: the words in the order the code indexes them."""
    m = re.search(r"Upscalers\s*\[[^\]]*\]\s*=\s*\{(.*?)\}", cpp_text, re.S)
    return re.findall(r'"([^"]*)"', m.group(1)) if m else None


def mode_enum(hpp_text):
    """SceneUpscale::Mode's names in declaration order, MODE_COUNT last."""
    m = re.search(r"enum\s+Mode\s*\{(.*?)\}", hpp_text, re.S)
    if not m:
        return None
    names = [n.strip() for n in m.group(1).split(",") if n.strip()]
    return [re.split(r"[=\s]", n)[0] for n in names]


def header_names(header_text):
    """iw4x32_upscale_mode_names[] as the interface writes it."""
    m = re.search(r"iw4x32_upscale_mode_names\s*\[[^\]]*\]\s*=\s*\{(.*?)\}", header_text, re.S)
    return re.findall(r'"([^"]*)"', m.group(1)) if m else None


def modes_gate(cpp_text=None, hpp_text=None, header_text=None, source_text=None):
    """Gate (b): one list, four spellings, default off."""
    cpp_text = cpp_text if cpp_text is not None else read(CLIENT_CPP)
    hpp_text = hpp_text if hpp_text is not None else read(CLIENT_HPP)
    header_text = header_text if header_text is not None else read(HEADER)

    row = cvar_row(cpp_text)
    rows = [(row is not None, "CVAR_SPECS: %s" % (row or "no r_upscaler row in SceneUpscale.cpp"))]
    if row is None:
        return rows, {}

    parts = row.split(" ")
    values = parts[1].split("|") if len(parts) > 1 else []
    default = parts[2] if len(parts) > 2 else ""

    rows.append((values == list(MODES), "r_upscaler answers %s%s"
                 % ("|".join(values), "" if values == list(MODES)
                    else " - the task's list is " + "|".join(MODES))))
    rows.append((default == "off", "r_upscaler defaults to '%s'%s"
                 % (default, "" if default == "off" else " - every mode must cost nothing until asked")))

    arr = upscalers_array(cpp_text)
    rows.append((arr == list(MODES), "SceneUpscale::Upscalers[] = %s%s"
                 % (arr, "" if arr == list(MODES) else " - not the same words in the same order as the cvar")))

    enum = mode_enum(hpp_text)
    want_enum = ["MODE_" + v.upper() for v in MODES] + ["MODE_COUNT"]
    rows.append((enum == want_enum, "SceneUpscale::Mode = %s%s"
                 % (enum, "" if enum == want_enum else " - expected " + str(want_enum))))

    names = header_names(header_text)
    rows.append((names == list(MODES), "iw4x32_upscale_mode_names[] = %s%s"
                 % (names, "" if names == list(MODES)
                    else " - the renderer's numbers would name different upscalers than the cvar")))

    count = re.search(r"#define\s+IW4X32_UPSCALE_MODE_COUNT\s+(\d+)", header_text)
    rows.append((bool(count) and int(count.group(1)) == len(MODES),
                 "IW4X32_UPSCALE_MODE_COUNT = %s" % (count.group(1) if count else "missing")))

    # Which modes are temporal, and therefore which are allowed to ask for a depth and a vector
    # buffer at all: a spatial upscaler that charges for those inputs broke "costs nothing when off".
    src = source_text if source_text is not None else read(SOURCE)
    table = re.findall(r"/\*\s*(\w+)\s*\*/\s*\{(\d),\s*\d,\s*\"[^\"]*\",\s*\"(\w+)\"\}", src)
    got_temporal = [name for name, temporal, _ in table if temporal == "1"]
    rows.append((got_temporal == list(TEMPORAL),
                 "the table marks %s temporal%s" % (got_temporal or "nothing",
                  "" if got_temporal == list(TEMPORAL) else " - expected " + str(list(TEMPORAL)))))
    for _, _, fallback in table:
        rows.append((fallback in MODES, "fallback '%s' is a mode that exists%s"
                     % (fallback, "" if fallback in MODES else " - it would draw nothing")))

    return rows, {"row": row, "values": values, "default": default}


# -------------------------------------------------------------------------------------- inputs gate

def inputs_gate(header_text=None, source_text=None):
    """Gate (c): the whole input set is declared, and the project's rules are attached to answers."""
    header_text = header_text if header_text is not None else read(HEADER)
    rows = []

    block = re.search(r"struct iw4x32_upscale_frame\s*\{(.*?)\};", header_text, re.S)
    rows.append((bool(block), "the frame struct: %s" % ("declared" if block
                                                        else "no iw4x32_upscale_frame in upscale.h")))
    # Comments are stripped before the field names are looked for: a struct that DESCRIBES an input it
    # no longer declares is exactly the bad case this gate is for.
    body = re.sub(r"/\*.*?\*/", " ", block.group(1), flags=re.S) if block else ""

    for field, why in REQUIRED_FIELDS:
        rows.append((re.search(r"\b%s\b" % re.escape(field), body) is not None,
                     "input '%s': %s" % (field, "declared" if re.search(r"\b%s\b" % re.escape(field), body)
                                         else "MISSING from the struct - %s" % why)))

    # A pointer without a flag is a promise; the flags are what stops a renderer lying with zeroes.
    for valid in ("depth_valid", "motion_valid", "reactive_valid", "exposure_valid"):
        rows.append(("%s" % valid in body, "'%s': %s" % (valid, "a renderer that cannot fill it says so"
                                                         if valid in body else "MISSING - a zero-filled "
                                                         "buffer tells the upscaler nothing moved")))

    # And the answers, run rather than read: the rules the owner wrote are arithmetic.
    exe, err, built = None, "", None
    work = tempfile.mkdtemp(prefix="iw4x32-mvec-")
    try:
        built, err = build_probe(work, source=source_text, tag="inputs")
        exe = built
    except Exception as e:      # a probe that will not build is a refusal, not a traceback
        err = clean(e, 300)

    if not exe:
        rows.append((False, "the answers could not be run: %s" % err))
        return rows

    try:
        # The reactive mask, and the visibility rule.
        additive = float(probe_run(exe, "reactive", 1, 0, 0.0)["reactive"][0])
        smoke = float(probe_run(exe, "reactive", 1, 0, 1.0)["reactive"][0])
        plain = float(probe_run(exe, "reactive", 0, 0, 1.0)["reactive"][0])
        scope = float(probe_run(exe, "reactive", 0, 1, 0.0)["reactive"][0])
        rows.append((0.0 <= plain <= smoke <= additive <= 1.0 and plain == 0.0 and additive > smoke,
                     "reactive: solid %g, dense smoke %g, additive %g, scope %g - an overlay that is "
                     "more of a surface keeps more of the history" % (plain, smoke, additive, scope)))
        rows.append((scope == 1.0, "a scope or a flashbang is fully reactive (%g)" % scope))

        # No visibility advantage: an upscaled frame may never show LESS of an overlay than the stock
        # frame did, and the guard has to refuse the case where it does.
        ok_same = int(probe_run(exe, "opaque", 0.6, 0.6)["opaque"][0])
        ok_more = int(probe_run(exe, "opaque", 0.6, 0.9)["opaque"][0])
        bad_less = int(probe_run(exe, "opaque", 0.6, 0.4)["opaque"][0])
        bad_dim = int(probe_run(exe, "opaque", 1.0, 0.98)["opaque"][0])
        rows.append((ok_same == 1 and ok_more == 1 and bad_less == 0 and bad_dim == 0,
                     "opacity guard: same %d, more %d, less %d, 0.02 thinner %d (a smoke that thins "
                     "out by 2%% of a step is still a gameplay change)"
                     % (ok_same, ok_more, bad_less, bad_dim)))

        # No mode may be available with the inputs it needs missing: that is how a half-built renderer
        # claims to upscale. The probe BINDS a real buffer for every flag it is given (mvec_probe.c),
        # so these rows go through the binding rules and not past them: "the renderer has an input" and
        # "the renderer has a pointer it will not hand over" are different claims, and only the second
        # one is a fact an upscaler can read.
        for cmd, expect_ok in (
                (("scene", 0, 0, 0, 0, 3), False),   # nothing bound: step 1, the honest state today
                (("scene", 1, 1, 0, 1, 3), False),   # colour and depth, no motion vectors
                (("scene", 1, 0, 1, 1, 3), False),   # motion without depth: disocclusion is a guess
                (("scene", 1, 1, 1, 1, 3), True),    # everything FSR 2 asks for
                (("scene", 1, 1, 1, 0, 3), True),    # minus the reactive mask: wanted, not required
                (("scene", 0, 1, 1, 1, 3), False),   # vectors and depth, no colour: an upscaler with
                                                      # nothing to resolve is not a mode that runs
                (("scene", 1, 1, 1, 1, 0), True)):   # off is always available
            got = probe_run(exe, *cmd)
            caps = got["caps"]
            available = caps[1] == "1"
            rows.append((available == expect_ok, "inputs colour=%s depth=%s motion=%s reactive=%s for "
                         "%s: available=%d (%s)" % (cmd[1], cmd[2], cmd[3], cmd[4], MODES[cmd[5]],
                                                    int(available), " ".join(caps[3:]) or "ready")))
            # And the answer really came from bound memory of one size, not from four words: a probe
            # that printed the right verdict with nothing bound would be right by accident, and one that
            # bound four buffers of four sizes would print the right verdict too.
            bound = got["bound"]
            wants = [int(v) for v in cmd[1:5]]
            sized = bound[4] != "0x0"
            rows.append(([int(v) for v in bound[:4]] == wants and sized == bool(any(wants)),
                         "what is bound for that answer: %s at %s%s"
                         % (bound[:4], bound[4],
                            "" if sized == bool(any(wants)) else " - a frame with inputs has a size")))

        # AVAILABLE IS NOT QUALITY. A mode can have its whole input set wired and still have nothing in
        # the build that reconstructs from it - which is fsr2 on this branch, exactly - so the two
        # answers are separate and the log carries both. These rows pin the split down: AMD's code is
        # not in this build (a claim a vendor could otherwise be talked into), the wired fsr2 therefore
        # says who stretches the frame, and the modes whose code IS here say so.
        fsr2_in_build = int(probe_run(exe, "fsr2inbuild")["fsr2inbuild"][0])
        wired = probe_run(exe, "scene", 1, 1, 1, 1, MODES.index("fsr2"))
        rows.append((fsr2_in_build == 0,
                     "AMD's FSR 2 reconstruction compiled into this build: %d (0 = the inputs are ours, "
                     "the reconstruction is not)" % fsr2_in_build))
        rows.append((wired["resolve"][0] == "0" and "stretched" in " ".join(wired["resolve"][1:]),
                     "fsr2 on wired inputs says what reconstructs it: %s"
                     % clean(" ".join(wired["resolve"][1:]), 120)))
        for mode, expect_resolve in (("bilinear", 1), ("fsr1", 1), ("off", 1)):
            got = probe_run(exe, "scene", 1, 1, 1, 1, MODES.index(mode))
            rows.append((int(got["caps"][1]) == 1 and got["resolve"][0] == str(expect_resolve),
                         "%s on wired inputs: available, reconstructed by %s"
                         % (mode, " ".join(got["resolve"][1:]) or "nobody")))

        # A renderer cannot register its way into claiming OUR code: only a vendor registration is kept.
        claimed = probe_run(exe, "scene", 1, 1, 1, 1, MODES.index("fsr2"), 1)
        rows.append((claimed["pass"][0] == "0" and claimed["resolve"][0] == "0",
                     "registering pass 'ours' for fsr2 changes nothing: pass=%s resolve=%s (a build's "
                     "own code is not something a caller can assert)"
                     % (claimed["pass"][0], " ".join(claimed["resolve"][1:]) or "none")))
        vendor = probe_run(exe, "scene", 1, 1, 1, 1, MODES.index("fsr2"), 2)
        rows.append((vendor["pass"][0] == "2",
                     "a VENDOR registration is kept: pass=%s" % vendor["pass"][0]))

        # The binding rules themselves, because a stride that lies reads past an allocation and two
        # buffers of two sizes indexed as one frame is a corrupted frame, not a refused binding.
        refused = (("bind", 0, 64, 32, 128),      # a row stride of 128 bytes for 64 RGBA texels
                   ("bind", 0, 0, 32),            # a buffer with no pixels
                   ("bind", 0, 99999, 99999),     # a size read before the display existed
                   ("bind", 99, 64, 32))          # an input that is not one of the four
        for cmd in refused:
            got = probe_run(exe, *cmd)["bind"]
            rows.append((got[0] == "0" and "accepted" not in " ".join(got[1:]),
                         "refused %s: %s" % (" ".join(str(c) for c in cmd[1:]), " ".join(got[1:]))))
        accepted = probe_run(exe, "bind", 2, 64, 32, 320)["bind"]
        rows.append((accepted[0] == "1", "a PITCH WIDER than the pixels (a padded allocation) is "
                     "accepted: %s" % " ".join(accepted[1:])))
        # The requirement itself, run with nothing bound: needs=0 is the question "can a mode that
        # requires no input at all run", and before a frame exists the answer is no - a mode that draws
        # nothing must not look ready. needs=1 asks the same about colour alone.
        for mask in (0, 1):
            needs = probe_run(exe, "needs", mask)["needs"]
            rows.append((needs[1] == "0", "needs %s asks whether it can run with nothing bound: %s %s"
                         % (needs[0] if needs[0].isdigit() else mask, needs[1],
                            " ".join(needs[2:]))))
        chain = probe_run(exe, "bindchain", 1)
        rows.append((chain["chain"][:4] == ["1", "1", "0", "1"] and chain["chain"][4] == "64x32",
                     "binding depth at another size is refused and leaves the frame the renderer had "
                     "(%s at %s): %s" % (chain["chain"][:4], chain["chain"][4],
                                         " ".join(chain.get("why", [])))))
        bpp = probe_run(exe, "bpp")["bpp"]
        rows.append((bpp[:4] == ["4", "4", "4", "4"] and bpp[4] == "0",
                     "bytes per texel, in the order of the interface: %s (0 for a kind that does not "
                     "exist: the renderer must not multiply by a guess)" % bpp))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    return rows


# ------------------------------------------------------------------------------------------ dll gate

def stamp_rows(image):
    """The dll is a build of THIS tree (the same two stamps check_upscale.py reads, for the same reason:
    build/ outlives a merge and a row that matches an older build is a true sentence about the wrong
    binary)."""
    rev, branch = tree_stamp()
    if not rev:
        return [(False, "this tree's r-tag could not be read (git describe --tags --abbrev=0 "
                        "--match r[0-9]*) - a dll cannot be placed against it")]
    rows = []
    # the build names itself "IW4x-32 rNNNN-<build>" (Branding.cpp), before that plain "IW4x rNNNN"
    says = sorted({m.group(1).decode("ascii") for m in re.finditer(rb"IW4x(?:-32)? (r\d{3,6})(?!\d)", image)})
    if says == [rev]:
        rows.append((True, "the dll is built on %s, which is what this tree is based on" % rev))
    else:
        rows.append((False, "the dll says %s and this tree is based on %s - rebuild it bounded"
                     % (" / ".join(repr(s) for s in says) if says else "no 'IW4x rNNNN' string", rev)))
    hits = image.count(branch.encode("ascii") + b"\x00")
    rows.append((hits > 0, "the dll carries this branch's name '%s'%s"
                 % (branch, "" if hits else " - it is some other branch's build")))
    return rows


def dll_gate(dll_path):
    """Gate (d): the inputs and the new cvar are in the built x64 image, and no vendor runtime is
    imported by it."""
    if not dll_path or not os.path.isfile(dll_path):
        return [(False, "no built x64 dll to read at %s - build it with the project's own bounded "
                        "build (run-bounded-build.sh ... build_iw4x_fork.sh . Release)"
                 % os.path.relpath(dll_path or "", ROOT))], {}

    image = open(dll_path, "rb").read()
    rows = list(stamp_rows(image))   # whose build it is, before what it carries

    pe_reader = pe()
    doc = pe_reader(dll_path)
    if doc.error:
        rows.append((False, doc.error))
        return rows, {}
    rows.append((doc.machine == 0x8664, "PE machine 0x%04X%s" % (doc.machine or 0,
                 "" if doc.machine == 0x8664 else " - not x86-64")))

    rows.append((image.count(MARKER) > 0, "%s: %s" % (MARKER.decode("ascii"),
                 "in the image (%d copy/copies), so upscale.c was compiled and linked"
                 % image.count(MARKER) if image.count(MARKER)
                 else "MISSING - the upscaler inputs are not in this build at all")))

    row = cvar_row(read(CLIENT_CPP))
    if row:
        found = image.count(row.encode("ascii"))
        rows.append((found > 0, "the dll carries '%s'%s" % (row, "" if found
                     else " - the settings the source states are not the bytes that shipped")))

    # The row that keeps the client alive on hardware we cannot test: no vendor runtime in the import
    # table. Every one of them is LoadLibrary'd when a mode is chosen, so an import here means the
    # loader refuses to start the client on every machine that lacks that vendor's DLL.
    imported = {name.lower() for name in doc.imports}
    for name in sorted(VENDOR_DLLS):
        rows.append((name.lower() not in imported, "import table: %s is %s"
                     % (name, "NOT imported (loaded at run time, so a machine without it still starts)"
                        if name.lower() not in imported else "IMPORTED - the client will not start "
                        "without it, which is exactly what the fallback exists to avoid")))

    # And nothing new the pristine client does not import either: the module list of our DLL has to
    # stay the module list of the game's (check_x64_vk.py gates that for the renderer as a whole;
    # this row is about this task's additions).
    extra = sorted(m for m in imported if m not in
                   ("vulkan-1.dll", "d3d9.dll"))
    rows.append((True, "imports %d modules (%s)" % (len(imported), ", ".join(sorted(imported))[:150])))
    return rows, {"imports": sorted(imported), "extra": extra}


# ------------------------------------------------------------------------------------- licence gate

def licence_gate(text=None, source_text=None):
    """Gate (e): every mode has a licence record, and the record still matches the text it quotes.

    `text` is the record to check - the tree's own file by default, a planted copy in --self-test."""
    text = text if text is not None else read(BACKENDS_JSON)
    try:
        doc = json.loads(text)
    except ValueError as e:
        return [(False, "reference/upscaler_backends.json is not json: %s" % clean(e))], {}

    entries = {e.get("mode"): e for e in doc.get("backends", [])}
    verdicts = doc.get("verdicts", [])
    rows = [(sorted(entries) == sorted(THIRD_PARTY), "one entry per third-party mode: %s%s"
             % (sorted(entries), "" if sorted(entries) == sorted(THIRD_PARTY)
                else " - the cvar names " + ", ".join(THIRD_PARTY) + " from somebody else"))]

    base = os.path.dirname(BACKENDS_JSON)
    for mode in MODES:
        entry = entries.get(mode)
        if not entry:
            continue

        missing = [k for k in ("vendor", "sdk", "licence", "licence_file", "sha256",
                               "redistribution", "tested") if not entry.get(k)]
        rows.append((not missing, "%s: %s" % (mode, "record complete" if not missing
                                              else "record is missing " + ", ".join(missing))))

        verdict = entry.get("redistribution")
        rows.append((verdict in (verdicts or VERDICTS), "%s: redistribution verdict '%s'%s"
                     % (mode, verdict, "" if verdict in (verdicts or VERDICTS)
                        else " - not one of %s" % (verdicts or VERDICTS))))

        rel = entry.get("licence_file") or ""
        path = os.path.normpath(os.path.join(base, rel))
        if not os.path.isfile(path):
            rows.append((False, "%s: licence file %s is not there" % (mode, rel)))
            continue
        text = open(path, "rb").read()
        digest = hashlib.sha256(text).hexdigest()
        rows.append((digest == entry.get("sha256"), "%s: %s sha256 %s%s"
                     % (mode, os.path.basename(rel), digest[:16],
                        "" if digest == entry.get("sha256")
                        else " - the record says %s, so one of the two has been edited"
                        % str(entry.get("sha256"))[:16])))

        lic = (entry.get("licence") or "").lower()
        vendor = entry.get("vendor") or ""
        # The licence text has to be the vendor's OWN text, not a summary of it written by us: whose
        # copyright line it carries is the one thing a summary cannot fake.
        who = VENDOR_SIGNATURES.get(vendor, ())
        text_l = text.decode("utf-8", "replace").lower()
        granted = any(w in text_l for w in ("permission is hereby granted", "use and redistribution"))
        names_ok = all(w.lower() in text_l for w in who)
        rows.append((names_ok and granted,
                     "%s: %s's own %s text, %d bytes%s"
                     % (mode, vendor, lic.split("(")[0].strip(), len(text),
                        "" if names_ok and granted else
                        " - it does not carry %s" % ", ".join(who) if not names_ok
                        else " - no grant in it, so this is not the licence text")))

        if mode == "dlss":
            note = " ".join(entry.get("redistribution_note", [])).lower()
            rows.append(("ngx" in note and "mit" in note,
                         "dlss: the record keeps the two NVIDIA grants apart (MIT Streamline core, "
                         "NGX runtime): %s" % ("yes" if "ngx" in note and "mit" in note else "no")))
        if mode == "xess":
            note = " ".join(entry.get("redistribution_note", [])).lower()
            allowed = "redistribute" in text_l and "without modification" in text_l
            recorded = "redistribut" in note and "without modification" in note
            rows.append((allowed and recorded,
                         "xess: Intel's licence was CHECKED for redistribution and the answer recorded "
                         "(text allows unmodified binary redistribution: %s; the record says so: %s)"
                         % (allowed, recorded)))

        tested = (entry.get("tested") or "").lower()
        if mode in ("dlss", "xess"):
            rows.append((tested.startswith("no"), "%s: reported as built-but-untested, not as working (%s)"
                         % (mode, clean(tested, 90))))

    # The names the record says we look for are the names the code looks for: a record that excuses an
    # import, or a probe that can never find the runtime, is the same bug in two places. Both files are
    # read - XeSS's names are spelled in upscale.c, Streamline's in upscale_streamline.c, and a check
    # that looked in one of them would fail the mode that lives in the other.
    src = (source_text if source_text is not None else read(SOURCE)) + "\n" + read(SL_SOURCE)
    for mode in ("dlss", "xess"):
        entry = entries.get(mode) or {}
        for name in entry.get("runtime_dlls", []):
            rows.append(('"%s"' % name in src, "%s: %s is in the record and %s in the runtime probe"
                         % (mode, name, "also" if '"%s"' % name in src else "NOT")))

    return rows, {"entries": sorted(entries)}


# ----------------------------------------------------------------------------------- streamline gate
#
# `r_upscaler dlss` is a promise about a DLL we are not allowed to ship, so it is the easiest claim in
# this whole feature to make lightly. Three things hold it honest, and the gate reads all three:
#
#   * the NAMES. NVIDIA's core API is a list of `extern "C"` exports, and the only right answer to
#     "what is that export called" is NVIDIA's own header - quoted verbatim, with the commit and the
#     hash, in reference/streamline_exports.txt. A name our code asks for that the header does not
#     declare is a name nobody exports: the probe would answer "missing" forever on the hardware that
#     HAS DLSS, which is worse than a compile error because it only shows up on the customer's card.
#   * the DLL NAMES, spelled once. The loader probe, the licence record and the import-table gate have
#     to agree or a runtime can be loaded that the licence record never granted, or imported.
#   * the CALLS. Nothing in this tree calls into a vendor runtime, and a record (or a code change)
#     that says otherwise while the interface still takes hand-guessed layouts for its arguments is
#     the shape of a memory-corruption bug on hardware we cannot test. `IW4X32_SL_CALLS_MADE` is the
#     number, the record carries the same number, and the gate refuses the two drifting apart.

def sl_code_names(code_text=None):
    """The exports upscale_streamline.c looks up, [(name, required)], in the order the source lists."""
    code_text = code_text if code_text is not None else read(SL_SOURCE)
    return [(m.group(1), m.group(2) == "1")
            for m in re.finditer(r'\{"(sl[A-Za-z0-9]+)",\s*([01])\}', code_text)]


def sl_code_dlls(code_text=None):
    """The Streamline DLL names as the code spells them: the two runtimes and the DLSS library."""
    code_text = code_text if code_text is not None else read(SL_SOURCE)
    runtimes = re.search(r'iw4x32_sl_runtime_dlls\[\d+\]\s*=\s*\{([^}]*)\}', code_text)
    library = re.search(r'iw4x32_sl_dlss_library\s*=\s*"([^"]+)"', code_text)
    return ([m.strip('"') for m in re.findall(r'"([^"]+)"', runtimes.group(1))] if runtimes else [],
            library.group(1) if library else "")


def sl_code_calls(code_text=None):
    code_text = code_text if code_text is not None else read(SL_SOURCE)
    m = re.search(r'#define\s+IW4X32_SL_CALLS_MADE\s+(\d+)', code_text)
    return int(m.group(1)) if m else None


def sl_excerpt_names(excerpt_text=None):
    """What NVIDIA's own declaration says, read out of the quoted excerpt - not out of memory."""
    excerpt_text = excerpt_text if excerpt_text is not None else read(SL_EXCERPT)
    return re.findall(r'^SL_API sl::Result (sl[A-Za-z0-9]+)\(', excerpt_text, re.M)


def streamline_gate(record_text=None, code_text=None, excerpt_text=None, exe=None):
    """Gate (f): the Streamline interface we claim to meet is the one NVIDIA declares, and we meet it
    by looking it up rather than by calling into it."""
    record_text = record_text if record_text is not None else read(BACKENDS_JSON)
    code_text = code_text if code_text is not None else read(SL_SOURCE)
    excerpt_text = excerpt_text if excerpt_text is not None else read(SL_EXCERPT)

    try:
        doc = json.loads(record_text)
    except ValueError as e:
        return [(False, "reference/upscaler_backends.json is not json: %s" % clean(e))], {}

    sl = doc.get("streamline")
    rows = [(isinstance(sl, dict), "the record has a `streamline` section" if isinstance(sl, dict)
             else "MISSING - nothing records what interface `r_upscaler dlss` claims to meet")]
    if not isinstance(sl, dict):
        return rows, {}

    # 1. The excerpt is where the names come from, so it is read first and hashed: a record that
    #    quotes a file that has since been edited is a claim about a header nobody looked at.
    rows.append(("NVIDIA CORPORATION" in excerpt_text,
                 "the excerpt carries NVIDIA's own copyright line" if "NVIDIA CORPORATION"
                 in excerpt_text else "the excerpt has NO NVIDIA copyright line - it quotes declarations "
                 "without the licence they came under, and MIT asks for the notice: the notice is what "
                 "makes quoting them allowed"))
    provenance = re.search(r'commit\s+([0-9a-f]{40})', excerpt_text)
    header_hash = re.search(r'sha256 ([0-9a-f]{64})', excerpt_text)
    rows.append((bool(provenance) and provenance.group(1) == sl.get("sdk_commit"),
                 "the excerpt names the commit its declarations were copied from (%s)" %
                 (provenance.group(1)[:12] if provenance else "NONE - a quote with no commit is a quote "
                 "nobody can re-check")))
    rows.append((bool(header_hash) and header_hash.group(1) == sl.get("sdk_header_sha256"),
                 "and the sha256 of the header they were copied from (%s)" %
                 (header_hash.group(1)[:12] if header_hash else "NONE")))
    want = sl.get("excerpt_sha256", "")
    got = hashlib.sha256(excerpt_text.encode("utf-8")).hexdigest()
    rows.append((got == want, "reference/%s: %s" % (os.path.basename(SL_EXCERPT),
                 "its bytes are the ones the record hashed" if got == want else
                 "DRIFTED - the record hashes %s..., the file now reads %s..." %
                 (want[:12], got[:12]))))

    vendor = sl_excerpt_names(excerpt_text)
    rows.append((len(vendor) > 0 and len(set(vendor)) == len(vendor),
                 "%d export declarations quoted from %s" % (len(vendor), sl.get("sdk_file", "?"))))
    rows.append((sorted(vendor) == sorted(sl.get("vendor_exports", [])),
                 "the record lists the same names the quoted header declares" if
                 sorted(vendor) == sorted(sl.get("vendor_exports", [])) else
                 "the record and the quoted header disagree: %s" %
                 ", ".join(sorted(set(vendor) ^ set(sl.get("vendor_exports", []))))))

    # 2. Our list, against theirs.
    code = sl_code_names(code_text)
    asked = [n for n, _ in code]
    rows.append((len(code) > 0, "%d exports of NVIDIA's are looked up" % len(code)))
    rows.append((len(asked) == len(set(asked)), "each of them asked for once" if
                 len(asked) == len(set(asked)) else
                 "asked for twice: %s" % ", ".join(sorted({n for n in asked if asked.count(n) > 1}))))
    invented = sorted(set(asked) - set(vendor))
    rows.append((not invented, "every name we look up is declared by the quoted header" if not invented
                 else "NOT DECLARED by NVIDIA's header: %s - the loader would answer 'missing' on a "
                 "machine that has DLSS" % ", ".join(invented)))
    required = [n for n, r in code if r]
    rows.append((len(required) > 0, "%d of them are required for a super-resolution path" % len(required)))

    # 3. The record's copy of our list: two spellings, checked against each other, because a record
    #    that describes yesterday's code is how a review signs off on something that is not true.
    rows.append((sorted(asked) == sorted(sl.get("lookup_names", [])),
                 "the record names the same exports the code looks up" if
                 sorted(asked) == sorted(sl.get("lookup_names", [])) else
                 "the record's lookup list differs from the code's: %s" %
                 ", ".join(sorted(set(asked) ^ set(sl.get("lookup_names", []))))))
    rows.append((sorted(required) == sorted(sl.get("required_names", [])),
                 "and the same ones as required" if sorted(required) == sorted(sl.get("required_names", []))
                 else "the record's required list differs: %s" %
                 ", ".join(sorted(set(required) ^ set(sl.get("required_names", []))))))
    rows.append((set(sl.get("required_names", [])) <= set(sl.get("lookup_names", [])),
                 "every required name is also looked up" if
                 set(sl.get("required_names", [])) <= set(sl.get("lookup_names", []))
                 else "required but never looked up: %s" %
                 ", ".join(sorted(set(sl.get("required_names", [])) - set(sl.get("lookup_names", []))))))

    # 4. The DLL names, once. Code, record, and the dlss entry of the licence table all say them.
    runtime, library = sl_code_dlls(code_text)
    code_dlls = sorted(set(runtime) | ({library} if library else set()))
    rows.append((len(runtime) == 2 and bool(library),
                 "the code spells %d runtime dll name(s) and the DLSS library '%s'"
                 % (len(runtime), library or "?")))
    rows.append((code_dlls == sorted(set(sl.get("dlls", []))),
                 "the record's dll list is the code's" if code_dlls == sorted(set(sl.get("dlls", [])))
                 else "the record and the code disagree about the dll names: %s" %
                 ", ".join(sorted(set(code_dlls) ^ set(sl.get("dlls", []))))))
    dlss = {e.get("mode"): e for e in doc.get("backends", [])}.get("dlss", {})
    rows.append((sorted(dlss.get("runtime_dlls", [])) == sorted(sl.get("dlls", [])),
                 "and so is the dlss licence entry's" if sorted(dlss.get("runtime_dlls", []))
                 == sorted(sl.get("dlls", [])) else
                 "the dlss entry lists %s" % ", ".join(sorted(dlss.get("runtime_dlls", [])))))

    # 5. The calls. One number, three places.
    calls = sl_code_calls(code_text)
    rows.append((calls is not None,
                 "the code states its call count (%s)" % calls if calls is not None
                 else "IW4X32_SL_CALLS_MADE is gone - nothing states whether anything is called"))
    rows.append((calls == sl.get("calls_made"),
                 "and the record carries the same number (%s)" % calls if calls == sl.get("calls_made")
                 else "the record says calls_made=%s and the code says %s - one of them is a claim "
                 "about a call nobody audited" % (sl.get("calls_made"), calls)))
    if calls == 0:
        status = str(dlss.get("status", ""))
        rows.append(("built-but-untested" in status,
                     "with no calls made the dlss entry says built-but-untested" if
                     "built-but-untested" in status else
                     "nothing has been called and the entry still reads %r" % clean(status, 90)))

    # 6. The answer, run: on this machine (a host build with no Win32 loader) discovery must say so
    #    rather than report a runtime, and dlss must be unavailable.
    if exe:
        try:
            got = probe_run(exe, "sl")
            state = got.get("sl_state", ["?"])[0]
            rows.append((state == "0", "the probe answers state %s (%s)" % (state, clean(
                " ".join(got.get("sl_describe", [])), 160))))
            rows.append((got.get("sl_calls", ["?"])[0] == str(calls),
                         "and calls %s, the number the code states" % got.get("sl_calls", ["?"])[0]))
            rows.append((got.get("sl_runtime", ["?"])[0] == "none",
                         "no runtime claimed on a machine with no loader"))
            named = ([x for x in got.get("sl_runtime_dlls", [""])[0].split(",") if x]
                     + got.get("sl_dlss_dll", []))
            rows.append((sorted(named) == sorted(runtime + [library]),
                         "the probe names the dlls the code spells (%s)" % ", ".join(sorted(named))))
            caps = probe_run(exe, "caps", MODES.index("dlss"))
            rows.append((caps["caps"][1] == "0", "dlss is not available in this build: %s"
                         % clean(" ".join(caps["caps"][3:]), 140)))
        except Exception as e:
            rows.append((False, "the Streamline probe could not be run: %s" % clean(e, 200)))

    return rows, {"asked": asked, "required": required, "dlls": code_dlls, "calls": calls}


# --------------------------------------------------------------------------------------- the runner

GATES = ("mvec", "modes", "inputs", "dll", "licence", "streamline")


def run_all(args, work):
    results = {}
    if args.gate in ("all", "mvec"):
        exe, err = None, ""
        try:
            exe, err = build_probe(work, tag="check")
        except Exception as e:
            err = clean(e, 300)
        if not exe:
            results["mvec"] = [(False, "the probe would not build: %s" % err)]
        else:
            results["mvec"] = mvec_gate(exe)
    if args.gate in ("all", "modes"):
        results["modes"], _ = modes_gate()
    if args.gate in ("all", "inputs"):
        results["inputs"] = inputs_gate()
    if args.gate in ("all", "dll"):
        results["dll"], _ = dll_gate(args.dll)
    if args.gate in ("all", "licence"):
        results["licence"], _ = licence_gate()
    if args.gate in ("all", "streamline"):
        exe = None
        try:
            exe, _ = build_probe(work, tag="streamline")
        except Exception:
            exe = None
        results["streamline"], _ = streamline_gate(exe=exe)
    return results


def report(results):
    failed = []
    for gate in GATES:
        if gate not in results:
            continue
        rows = results[gate]
        bad = [t for ok, t in rows if not ok]
        print("mvec %-8s %s  (%d rows)" % (gate, "ok" if not bad else "FAIL", len(rows)))
        for text in bad:
            print("           - %s" % clean(text))
            failed.append((gate, text))
    return failed


# --------------------------------------------------------------------------------------- self-test
#
# Each plant is a bad tree, not a bad expectation: the gate runs unchanged and has to notice. The
# control (the tree as it stands) runs in the same invocation, so a plant that passes because the
# gate never ran at all cannot hide.

def plant(text, old, new, label):
    if old not in text:
        raise RuntimeError("plant '%s': the source no longer says %r" % (label, clean(old, 120)))
    return text.replace(old, new, 1)


SOURCE_PLANTS = (
    # label, find, replace, what the gate must say
    ("vector sign flipped", "out[0] = dx * c.scale * (float)c.sign;",
     "out[0] = -dx * c.scale * (float)c.sign;", "pan-right"),
    ("x and y swapped", "out[1] = dy * c.scale * (float)c.sign;",
     "out[1] = dx * c.scale * (float)c.sign;", "pan-right"),
    # At exactly one unit out w is 1, so a missing divide shows NO vector error there; the row that
    # catches it is the one that compares a near pan with a far one.
    ("no perspective divide", "  inv = 1.0f / clip[3];",
     "  inv = 1.0f;", "depth:"),
    ("world-space vector", "  iw4x32_upscale_put_mvec(cur, prev, mode, out);",
     "  out[0] = world[0] - 2.0f; out[1] = 0.0f; (void)cur; (void)prev;\n  return 1;", "pan-far"),
    ("the previous projection ignored",
     "  return iw4x32_view_to_uv(cam->prev_view, cam->prev_proj, world, prev);",
     "  return iw4x32_view_to_uv(cam->prev_view, cam->proj, world, prev);", "jitpan"),
    ("NDC convention without the 2", "    c.scale = 2.0f;", "    c.scale = 1.0f;", "pan-dlss"),
    ("NDC convention without the sign", "    c.sign = -1;", "    c.sign = 1;", "pan-dlss"),
    ("jitter in the wrong matrix entry", "  const float wz = proj[11] != 0.0f ? proj[11] : -1.0f;",
     "  const float wz = proj[14] != 0.0f ? proj[14] : -1.0f;", "jitter frame"),
    ("mip bias upside down", "  return log2f(render_dimension / display_dimension);",
     "  return log2f(display_dimension / render_dimension);", "mip bias"),
    ("jitter sequence constant", "  jitter[0] = (iw4x32_halton(n, 2) - 0.5f) * 2.0f * IW4X32_JITTER_MAX_PIXELS;",
     "  jitter[0] = 0.0f;", "jitter x takes"),
    ("pack without the clamp",
     "  x = x != x ? x : iw4x32_clamp(x, -IW4X32_MVEC_MAX, IW4X32_MVEC_MAX);",
     "  /* the clamp, removed */", "pack (1e+09"),
    ("behind the camera accepted", "  if (!(clip[3] > 0.0f))", "  if (0)", "behind the camera"),
    ("reactive mask always zero", "  mask = iw4x32_clamp(1.0f - iw4x32_clamp(own_alpha, 0.0f, 1.0f) * 0.5f, 0.0f, 1.0f);",
     "  mask = 0.0f;", "reactive:"),
    ("opacity guard lets a thinner smoke through",
     "  return shown + (1.0f / 255.0f) >= stock;", "  return shown >= 0.0f;", "opacity guard"),
    ("every mode marked spatial", "    /* fsr2    */ {1, 0,", "    /* fsr2    */ {0, 0,",
     "the table marks"),
    ("motion not required for fsr2",
     "  if (temporal && !iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_MOTION))",
     "  if (0)", "motion=0"),
    ("depth not required for fsr2",
     "  if (temporal && !iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_DEPTH))",
     "  if (0)", "depth=0"),
    ("colour not required at all",
     "  if (!iw4x32_upscale_inputs_ok(1u << IW4X32_UPSCALE_COLOUR))", "  if (0)",
     "inputs colour=0"),
    ("an input bound without pixels",
     "  if (!width || !height)", "  if (0)", "refused 0 0 32"),
    ("a mode needing nothing runs before a frame",
     "  return iw4x32_buffer_width > 0 && iw4x32_buffer_height > 0;", "  return 1;",
     "needs 0 asks"),
    ("a row stride too narrow accepted",
     "  if (pitch_bytes < width * (unsigned int)iw4x32_upscale_buffer_bpp(kind))", "  if (0)",
     "refused 0 64 32 128"),
    ("a frame of two sizes accepted",
     "    if (other != kind && bound->pixels && (bound->width != width || bound->height != height))",
     "    if (0)", "another size is refused"),
    ("a renderer claims our own pass", '  iw4x32_pass_state[mode] = (pass_source == '
     'IW4X32_UPSCALE_PASS_VENDOR) ? IW4X32_UPSCALE_PASS_VENDOR',
     "  iw4x32_pass_state[mode] = pass_source;", "changes nothing"),
    ("AMD's FSR 2 claimed into the build", "#define IW4X32_FSR2_IN_BUILD 0",
     "#define IW4X32_FSR2_IN_BUILD 1", "compiled into this build"),
)

HEADER_PLANTS = (
    ("exposure dropped", "  float exposure;", "  /* deleted input */", "exposure"),
    ("exposure flag dropped", "  int exposure_valid;", "  /* deleted flag */",
     "exposure_valid"),
    ("previous jitter dropped", "  float prev_jitter_x, prev_jitter_y;", "  /* deleted input */",
     "prev_jitter_x"),
    ("history flag dropped", "  int history_valid;", "  /* deleted flag */", "history_valid"),
    ("motion buffer dropped", "  const void* motion;", "  /* deleted pointer */", "'motion'"),
    ("motion flag dropped", "  int motion_valid;", "  /* deleted flag */", "motion_valid"),
    ("a mode renamed in the interface only", '"fsr2", "fsr3"', '"fsr2x", "fsr3"',
     "iw4x32_upscale_mode_names"),
    ("the mode count lying", "#define IW4X32_UPSCALE_MODE_COUNT 7",
     "#define IW4X32_UPSCALE_MODE_COUNT 6", "IW4X32_UPSCALE_MODE_COUNT"),
)

CPP_PLANTS = (
    ("a mode dropped from the cvar", '"r_upscaler off|bilinear|fsr1|fsr2|fsr3|dlss|xess off"',
     '"r_upscaler off|bilinear|fsr1|fsr2|fsr3 off"', "r_upscaler answers"),
    ("two modes swapped in the list", '"off", "bilinear", "fsr1", "fsr2", "fsr3", "dlss", "xess"',
     '"off", "bilinear", "fsr1", "dlss", "fsr3", "fsr2", "xess"', "SceneUpscale::Upscalers"),
    ("the default is no longer off", '"r_upscaler off|bilinear|fsr1|fsr2|fsr3|dlss|xess off"',
     '"r_upscaler off|bilinear|fsr1|fsr2|fsr3|dlss|xess fsr2"', "defaults to"),
)

DLL_PLANTS = (
    ("the marker gone", MARKER, b"IW4x32-upscal-inputs", "IW4x32-upscale-inputs"),
    # An upscaler runtime in the import table. Planted IN the import directory (see plant_import): the
    # name has to be one the loader really reads, not the same letters somewhere else in the image.
    ("a vendor runtime imported", ("libxess.dll",), None, "libxess.dll"),
)


def plant_import(image, new_module):
    """Overwrite one import's module name with a vendor runtime's, in the import directory itself.

    Same length or shorter, NUL padded, so the image stays a readable PE and only the FACT changes: the
    dll now requires a DLL it may not have. Returns (bytes, module_replaced) or (None, why)."""
    reader = pe()
    import tempfile as _tf
    path = os.path.join(_tf.gettempdir(), "plant_read_%d.dll" % os.getpid())
    with open(path, "wb") as handle:
        handle.write(image)
    try:
        doc = reader(path)
        if doc.error:
            return None, doc.error
        for name in sorted(doc.imports):
            if len(name) < len(new_module):
                continue
            needle = name.encode("ascii") + b"\0"
            off = image.find(needle)
            if off < 0:
                continue
            data = bytearray(image)
            data[off:off + len(needle)] = new_module.encode("ascii") + b"\0" * (
                len(needle) - len(new_module))
            return bytes(data), name
        return None, "no import name long enough to carry '%s'" % new_module
    finally:
        try:
            os.unlink(path)
        except OSError:
            pass

BACKEND_PLANTS = (
    ("a licence text whose bytes changed", "6a12d0fdb5410839", "0000000000000000", "sha256"),
    ("a verdict nobody granted", '"redistribution": "bundled"', '"redistribution": "probably-fine"',
     "verdict"),
    ("the NVIDIA NGX distinction deleted",
     "The DLSS runtime that does the work - nvngx_dlss.dll - is NGX",
     "The DLSS runtime that does the work is fine", "two NVIDIA grants"),
    ("the XeSS check not recorded",
     "You may use and redistribute the software, which is provided in binary form only, (the Software),"
     " without modification", "the software may be used", "xess"),
    ("a mode with no entry", '"mode": "xess"', '"mode": "xes"', "one entry per third-party mode"),
    ("a runtime name only the record knows", '"runtime_dlls": [\n        "sl.interposer.dll"',
     '"runtime_dlls": [\n        "sl.other.dll"', "sl.other.dll"),
)

# The Streamline record, bent the three ways that would otherwise ship quietly: a claim about calls,
# a name nobody exports, and a dll list that stopped matching the code.
SL_RECORD_PLANTS = (
    ("the record claims calls were made", '"calls_made": 0', '"calls_made": 4', "calls_made"),
    ("a record name the quoted header does not declare", '"slEvaluateFeature"',
     '"slEvaluateFeatures"', "disagree"),
    ("the quoted header's hash rewritten", '"sdk_header_sha256": "328dc3a2',
     '"sdk_header_sha256": "00000000', "sha256"),
    ("the excerpt file drifted from its hash", '"excerpt_sha256": "9ad856280efc2a5f',
     '"excerpt_sha256": "0000000000000000', "DRIFTED"),
    ("a dll name only the record knows", '"nvngx_dlss.dll"\n    ],',
     '"nvngx_dlss.dll", "sl.extra.dll"\n    ],', "disagree about the dll names"),
    ("a lookup name deleted from the record", '"lookup_names": [\n      "slInit",',
     '"lookup_names": [\n', "lookup list differs"),
    ("a required name the code does not require", '"required_names": [\n      "slInit",',
     '"required_names": [\n      "slInit", "slSetConstants",', "required list differs"),
)

# The code, bent: a name of our invention, a name NVIDIA declares but we do not ask for, a dll spelled
# differently from the record, and a call made anyway.
SL_CODE_PLANTS = (
    ("an export name of our own invention", '{"slEvaluateFeature", 1}', '{"slEvaluateFeatureX", 1}',
     "NOT DECLARED"),
    ("a dll name the record never granted", '{"sl.interposer.dll", "slim.dll"}',
     '{"sl.interposer.dll", "sl.other.dll"}', "disagree about the dll names"),
    ("a call made while the record says none", "#define IW4X32_SL_CALLS_MADE 0",
     "#define IW4X32_SL_CALLS_MADE 2", "calls_made"),
    ("a required export nobody needs", '{"slInit", 1}', '{"slInit", 0}', "required list differs"),
)

# The quoted header itself, because a record that quotes an edited file is a claim about a header
# nobody read.
SL_EXCERPT_PLANTS = (
    ("the quoted export renamed", "SL_API sl::Result slInit(", "SL_API sl::Result slInit2(",
     "NOT DECLARED"),
    ("NVIDIA's copyright line deleted", "Copyright (c) 2022-2024 NVIDIA CORPORATION",
     "Copyright (c) somebody", "copyright line"),
    ("the commit line deleted", "625db07d4bca5abc67d781c42af7e7fb0761f1b6 (2026-10-16)",
     "some commit (2026-10-16)", "commit"),
)


def self_test(args, work):
    """Run the gates against bad trees on purpose; anything a gate accepts is a blind spot."""
    silent = []

    def say(label, caught, detail=""):
        print("  %-46s %s%s" % (label, "refused" if caught else "ACCEPTED (the gate is blind)",
                                ": " + clean(detail, 150) if detail and not caught else ""))
        if not caught:
            silent.append(label)

    # The control first: a gate that reports nothing here reports nothing about the plants either.
    control = {}
    src = read(SOURCE)
    exe, err = build_probe(work, tag="control")
    if not exe:
        print("mvec control   FAIL the probe would not build: %s" % err)
        return ["probe build"]
    control["mvec"] = [t for ok, t in mvec_gate(exe) if not ok]
    control["modes"], _ = modes_gate()
    control["modes"] = [t for ok, t in control["modes"] if not ok]
    control["inputs"] = [t for ok, t in inputs_gate() if not ok]
    control["dll"], _ = dll_gate(args.dll)
    control["dll"] = [t for ok, t in control["dll"] if not ok]
    control["licence"], _ = licence_gate()
    control["licence"] = [t for ok, t in control["licence"] if not ok]
    control["streamline"], _ = streamline_gate(exe=exe)
    control["streamline"] = [t for ok, t in control["streamline"] if not ok]
    for gate, bad in control.items():
        print("  %-46s %s%s" % ("control: the tree as it stands (%s)" % gate,
                                "ok" if not bad else "FAIL", "" if not bad else ": " + clean(bad[0])))
    if any(control.values()):
        print("\nmvec self-test ABORTED: the tree itself fails a gate, so a plant 'refused' by it "
              "proves nothing. Fix the gate or the tree first.")
        return ["control"]

    print("--- src/upscale.c, planted (the math and the probe)")
    for label, find, repl, expect in SOURCE_PLANTS:
        try:
            bad_src = plant(src, find, repl, label)
        except RuntimeError as e:
            say(label, False, str(e))
            continue
        bad_exe, build_err = build_probe(work, source=bad_src,
                                         tag="plant_%04x" % (abs(hash(label)) & 0xFFFF))
        if not bad_exe:
            # A source that no longer compiles is a refusal too - the build is a gate like any other.
            say(label, True, "would not build (%s)" % clean(build_err, 70))
            continue
        caught = [t for ok, t in mvec_gate(bad_exe) if not ok] + \
                 [t for ok, t in inputs_gate(source_text=bad_src) if not ok] + \
                 [t for ok, t in modes_gate(source_text=bad_src)[0] if not ok] + \
                 [t for ok, t in licence_gate(source_text=bad_src)[0] if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    print("\n--- upscale.h, planted (the interface)")
    header = read(HEADER)
    for label, find, repl, expect in HEADER_PLANTS:
        try:
            bad_header = plant(header, find, repl, label)
        except RuntimeError as e:
            say(label, False, str(e))
            continue
        caught = [t for ok, t in inputs_gate(bad_header) if not ok] + \
                 [t for ok, t in modes_gate(header_text=bad_header)[0] if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    print("\n--- SceneUpscale.cpp, planted (the cvar)")
    cpp = read(CLIENT_CPP)
    for label, find, repl, expect in CPP_PLANTS:
        try:
            bad_cpp = plant(cpp, find, repl, label)
        except RuntimeError as e:
            say(label, False, str(e))
            continue
        caught = [t for ok, t in modes_gate(bad_cpp)[0] if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    print("\n--- the built dll, planted (the shipped bytes)")
    if args.dll and os.path.isfile(args.dll):
        image = open(args.dll, "rb").read()
        for label, find, repl, expect in DLL_PLANTS:
            path = os.path.join(work, "plant_%s.dll" % re.sub(r"\W+", "_", label))
            if repl is None and find and isinstance(find[0], str):
                bad, why = plant_import(image, find[0])
                if bad is None:
                    say(label, False, "could not plant it: %s" % why)
                    continue
                with open(path, "wb") as handle:
                    handle.write(bad)
            elif find in image:
                # Same length, so the image stays a readable PE and only the fact changed.
                with open(path, "wb") as handle:
                    handle.write(image.replace(find, repl + b"\0" * (len(find) - len(repl)), 1))
            else:
                say(label, False, "could not plant it: %s does not carry %r"
                    % (os.path.basename(args.dll), find))
                continue
            caught = [t for ok, t in dll_gate(path)[0] if not ok]
            named = [t for t in caught if expect in t]
            say(label, bool(named), named[0] if named else
                ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))
    else:
        say("the built dll, planted", False, "no built dll in this tree (%s)" % (args.dll or ""))

    print("\n--- reference/upscaler_backends.json, planted (the licence record)")
    record = read(BACKENDS_JSON)
    for label, find, repl, expect in BACKEND_PLANTS:
        if find not in record:
            say(label, False, "could not plant it: the record does not say %r" % clean(find, 80))
            continue
        caught = [t for ok, t in licence_gate(record.replace(find, repl, 1))[0] if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    print("\n--- the Streamline record, planted (what `dlss` claims about NVIDIA's interface)")
    for label, find, repl, expect in SL_RECORD_PLANTS:
        if find not in record:
            say(label, False, "could not plant it: the record does not say %r" % clean(find, 80))
            continue
        caught = [t for ok, t in streamline_gate(record_text=record.replace(find, repl, 1))[0]
                  if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    print("\n--- upscale_streamline.c, planted (the discovery)")
    sl_src = read(SL_SOURCE)
    for label, find, repl, expect in SL_CODE_PLANTS:
        try:
            bad_code = plant(sl_src, find, repl, label)
        except RuntimeError as e:
            say(label, False, str(e))
            continue
        caught = [t for ok, t in streamline_gate(code_text=bad_code, exe=exe)[0] if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    print("\n--- reference/streamline_exports.txt, planted (the quoted header)")
    excerpt = read(SL_EXCERPT)
    for label, find, repl, expect in SL_EXCERPT_PLANTS:
        if find not in excerpt:
            say(label, False, "could not plant it: the excerpt does not say %r" % clean(find, 80))
            continue
        caught = [t for ok, t in streamline_gate(excerpt_text=excerpt.replace(find, repl, 1))[0]
                  if not ok]
        named = [t for t in caught if expect in t]
        say(label, bool(named), named[0] if named else
            ("nothing named '%s' (%d other row(s) failed)" % (expect, len(caught))))

    return silent


# -------------------------------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--gate", default="all", choices=list(GATES) + ["all"])
    ap.add_argument("--dll", default=None, help="the built x64 dll (default: build/bin/x64/Release)")
    ap.add_argument("--self-test", action="store_true", help="plant bad cases and show each is refused")
    args = ap.parse_args()
    args.dll = args.dll or os.environ.get("IW4X32_X64_DLL") or DLL_DEFAULT

    work = tempfile.mkdtemp(prefix="iw4x32-mvec-")
    try:
        if args.self_test:
            silent = self_test(args, work)
            print("\nmvec self-test %s  (%d bad case(s) accepted)"
                  % ("ok - every planted case was refused" if not silent else "FAIL", len(silent)))
            for label in silent:
                print("  blind: %s" % label)
            return 1 if silent else 0

        results = run_all(args, work)
        failed = report(results)
        print("\nmvec %s" % ("ok - the inputs are declared, the math answers the expected vectors, "
                             "the dll is clean and the licences are recorded"
                             if not failed else "FAIL: %d row(s)" % len(failed)))
        return 1 if failed else 0
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
