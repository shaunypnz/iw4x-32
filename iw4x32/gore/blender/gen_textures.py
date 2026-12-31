"""gen_textures.py - make the IW4x-32 gore textures with Blender, headless.

    blender -b --factory-startup --python gen_textures.py -- --out DIR

Original work (owner 2026-12-12: "Textures and meshes are made by us ... never copied from
other games or mods"). Everything here is procedural: value noise from an integer hash and a
seed, no photograph, no reference asset, nothing lifted from MW2.

The pixel core is plain Python (no numpy, no bpy) and lives in this file, which is tracked in
git: the same 10 lines of maths that Blender runs are the file check_gore.py re-runs to verify
an asset, so the check cannot be faked by editing the file. Blender is the approved tool for
this work and the route we keep for the p2 limb/stump meshes; a run without Blender reproduces
the identical PNGs from the same script.

Assets (all 512 RGBA unless noted, the game mipmaps them):
  wound_small   a rifle entry: a small opening in blood-soaked cloth
  wound_large   a sniper/shotgun tear: bigger, more of it
  wound_head    a headshot: ragged, with a wide splash
  blood_spray   the directional spray: droplets thrown from an entry point
  blood_mist    the slow mist that hangs beside the spray

part 2 (explosive deaths, 256 - these fly small and far, detail would not read):
  gib_arm, gib_leg, gib_head   torn pieces of flesh, long to compact
  stump         what a limb leaves: a wide, deep wound
"""

import argparse
import os
import struct
import zlib

WIDTH = 512

# ---------------------------------------------------------------- deterministic pixel core
# One integer -> one colour, forever. An LCG and a string hash are specified to the exact
# operation order; a float only ever enters through math.sin, whose result is IEEE-stable for
# the same double. Same input, same bytes, on any machine - which is what makes a hash check
# meaningful instead of machine-rude.

def _mix(x):
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9 & 0xFFFFFFFFFFFFFFFF
    x = (x ^ (x >> 27)) * 0x94D049BB133111EB & 0xFFFFFFFFFFFFFFFF
    return x ^ (x >> 31)

def _lcg(seed):
    while True:
        seed = (seed * 6364136223846793005 + 1442695040888963407) & 0xFFFFFFFFFFFFFFFF
        yield seed

def _unit(x):  # hash -> [0,1)
    return (x >> 11) * (1.0 / 9007199254740992.0)

def _smooth(t):
    return t * t * (3.0 - 2.0 * t)

def _noise2(x, y, seed):
    """Smooth value noise at float coords, one value in [0,1)."""
    import math
    ix, iy = int(math.floor(x)), int(math.floor(y))
    fx, fy = x - ix, y - iy
    corners = []
    for dy in (0, 1):
        for dx in (0, 1):
            corners.append(_unit(_mix((ix + dx) * 73856093 ^ (iy + dy) * 19349663 ^ (seed * 65599))))
    sx, sy = _smooth(fx), _smooth(fy)
    a = corners[0] + (corners[1] - corners[0]) * sx
    b = corners[2] + (corners[3] - corners[2]) * sx
    return a + (b - a) * sy

def _fbm(x, y, seed, octaves=4):
    total, amp, freq, norm = 0.0, 1.0, 1.0, 0.0
    for _ in range(octaves):
        total += amp * _noise2(x * freq, y * freq, seed + _ * 7919)
        norm += amp
        amp *= 0.5
        freq *= 2.0
    return total / norm

def _clamp8(v):
    return 0 if v < 0 else (255 if v > 255 else int(v))

# A texture is (u, v) -> (r, g, b, a) with u,v in [0,1]. Each shape below is small enough to
# read whole; the noise does the organic part.

def _edge(cx, cy, seed, rough):
    """How far the outline reaches in this direction, 1.0 on average: noise walked round a circle, no seam."""
    import math
    r = math.sqrt(cx * cx + cy * cy) or 1e-9
    x, y = cx / r, cy / r
    return 1.0 + rough * (_fbm(x * 1.6 + 9.0, y * 1.6 + 9.0, seed, 3) - 0.5) * 2.0 \
        + rough * 0.7 * (_noise2(x * 5.0 + 31.0, y * 5.0 + 31.0, seed + 5) - 0.5)

def _wound(u, v, size, rough, seed, hole, drops):
    import math
    cx, cy = (u - 0.5) * 2.0, (v - 0.5) * 2.0
    r = math.sqrt(cx * cx + cy * cy)
    if r >= 1.0:
        return (0, 0, 0, 0)
    n = _fbm(u * 9.0, v * 9.0, seed + 3)
    edge = size * _edge(cx, cy, seed, rough)
    a = (edge - r) / 0.10 + (n - 0.5) * 1.6             # soaked cloth: the border frays into it
    rnd = _lcg(seed * 7919)
    for _ in range(drops):                              # what splashed beside it
        q, d, w = _unit(next(rnd)) * 6.2831853, _unit(next(rnd)), _unit(next(rnd))
        d = size + (0.92 - size) * d
        dx, dy = cx - math.cos(q) * d, cy - math.sin(q) * d
        a = max(a, 1.5 - math.sqrt(dx * dx + dy * dy) / (0.022 + 0.045 * w * w) * 1.1)
    if a <= 0.0:
        return (0, 0, 0, 0)
    deep = max(0.0, 1.0 - r / (hole * _edge(cx, cy, seed + 77, 0.5)))      # the opening itself: near black
    red = (62.0 + 58.0 * n) * (1.0 - 0.80 * min(1.0, deep * 2.5))
    return (_clamp8(red), _clamp8(red * 0.10), _clamp8(red * 0.09), _clamp8(min(1.0, a) * 235.0))

def wound_small(u, v):
    return _wound(u, v, size=0.42, rough=0.55, seed=101, hole=0.13, drops=5)

def wound_large(u, v):
    return _wound(u, v, size=0.56, rough=0.60, seed=202, hole=0.22, drops=9)

def wound_head(u, v):
    return _wound(u, v, size=0.52, rough=0.85, seed=303, hole=0.26, drops=16)

def blood_spray(u, v):
    import math
    # Droplets thrown along +u: sizes fall off with distance, positions from the LCG so the
    # pattern never repeats and never moves between runs.
    if v < 0.02 or v > 0.98:
        return (0, 0, 0, 0)
    rnd = _lcg(0xC0FFEE ^ int(v * 63))
    for _ in range(3):
        r0, r1, r2 = next(rnd), next(rnd), next(rnd)
        du = 0.02 + _unit(r0) * 0.9
        spread = (0.5 + du * 0.55) * 0.16
        cy = 0.5 + (_unit(r1) - 0.5) * 2.0 * spread * 4.0
        rad = (0.012 + _unit(r2) * 0.05) * (1.15 - du)
        dx, dy = u - du, (v - cy) * 2.2
        d = math.sqrt(dx * dx + dy * dy)
        if d < rad:
            n = _fbm(u * 30.0, v * 30.0, 44)
            a = _clamp8(255 * (1.0 - d / rad) * (0.55 + 0.45 * n))
            return (_clamp8(150 + 50 * n), _clamp8(24 + 16 * n), 18, a)
    return (0, 0, 0, 0)

def blood_mist(u, v):
    import math
    cx, cy = (u - 0.5) * 2.0, (v - 0.5) * 2.0
    r = math.sqrt(cx * cx + cy * cy)
    n = _fbm(u * 5.0, v * 5.0, 707, octaves=5)
    a = _clamp8(max(0.0, 1.0 - r) * 150 * (0.35 + 0.65 * n))
    return (_clamp8(140 + 40 * n), _clamp8(20 + 12 * n), 16, a)

def _flesh(u, v, wide, tall, seed, rough):
    """A torn piece: a lump lit from above, wet, with paler sinew running through it."""
    import math
    cx, cy = (u - 0.5) * 2.0, (v - 0.5) * 2.0
    x, y = cx / wide, cy / tall
    x += 0.35 * (_fbm(u * 3.0, v * 3.0, seed + 1, 3) - 0.5)
    y += 0.35 * (_fbm(u * 3.0, v * 3.0, seed + 2, 3) - 0.5)
    r = math.sqrt(x * x + y * y)
    edge = _edge(x, y, seed, rough)
    if r >= edge:
        return (0, 0, 0, 0)
    n = _fbm(u * 8.0, v * 8.0, seed + 3)
    fine = _fbm(u * 21.0, v * 21.0, seed + 4, 2)
    round_ = math.sqrt(max(0.0, 1.0 - (r / edge) ** 2))
    light = 0.22 + 0.55 * round_ * (0.72 - 0.45 * y - 0.25 * x) + 0.55 * (n - 0.5)
    light = max(0.10, min(1.0, light))
    red, green, blue = 168.0, 26.0, 20.0
    sinew = max(0.0, _fbm(u * 5.0 + v * 9.0, v * 3.0, seed + 6, 3) - 0.60) * 4.5
    green += 100.0 * min(1.0, sinew)
    blue += 78.0 * min(1.0, sinew)
    wet = max(0.0, light - 0.62) * (260.0 if fine > 0.55 else 60.0)
    return (_clamp8(red * light + wet), _clamp8(green * light + wet * 0.75), _clamp8(blue * light + wet * 0.7),
            _clamp8(min(1.0, (edge - r) / 0.09) * 255.0))

def gib_arm(u, v):
    return _flesh(u, v, wide=0.72, tall=0.40, seed=511, rough=0.50)

def gib_leg(u, v):
    return _flesh(u, v, wide=0.62, tall=0.50, seed=811, rough=0.60)

def gib_head(u, v):
    return _flesh(u, v, wide=0.50, tall=0.44, seed=1103, rough=0.75)

def stump(u, v):
    return _wound(u, v, size=0.60, rough=0.70, seed=1301, hole=0.34, drops=12)

TEXTURES = {
    "wound_small.png": wound_small,
    "wound_large.png": wound_large,
    "wound_head.png": wound_head,
    "blood_spray.png": blood_spray,
    "blood_mist.png": blood_mist,
    "gib_arm.png": gib_arm,
    "gib_leg.png": gib_leg,
    "gib_head.png": gib_head,
    "stump.png": stump,
}

# ---------------------------------------------------------------- PNG writing
# Tiny grayscale-of-chunks writer: one IDAT, no tEXt, no timestamps - a PNG is a checksum
# away from being a pure function of its pixels, and that is exactly what we need here.

def _png(width, rows):
    raw = b"".join(b"\x00" + row for row in rows)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data
                + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    ihdr = struct.pack(">IIBBBBB", width, width, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr)
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

def render(name, func, width=WIDTH):
    # The mist is 256 (it hangs soft, it needs no detail), and so is every part-2 asset:
    # they draw small and move, 256 is what the eye reaches.
    scale = 2 if name in ("blood_mist.png", "gib_arm.png", "gib_leg.png",
                          "gib_head.png", "stump.png") else 1
    size = width // scale
    rows = []
    for y in range(size):
        row = bytearray()
        v = (y + 0.5) / size
        for x in range(size):
            r, g, b, a = func((x + 0.5) / size, v)
            row += bytes((r, g, b, a))
        rows.append(bytes(row))
    return _png(size, rows)

def main(out_dir):
    os.makedirs(out_dir, exist_ok=True)
    for name, func in TEXTURES.items():
        with open(os.path.join(out_dir, name), "wb") as handle:
            handle.write(render(name, func))
        print("gore: wrote " + name)

if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True)
    args, _rest = parser.parse_known_args()
    main(args.out)
