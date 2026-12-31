#!/usr/bin/env python3
"""IW4x-32: rt_fixture.py - the small fixture scene and its own brute-force reference.

The RT path cannot run on the RX 570 (no ray queries), so what proves it here is equality with an
independent answer on a scene small enough to scan by hand: this file holds the scene (world
triangles, two xmodels, instances with scale/rotation/translation, the rays the three effects ask
- sun, AO, reflection) and computes every expected answer twice over:

  * a C header (emit_header) the checker's replay builds and traces through the REAL module
    (iw4x32/vkrender/src/vk_rt.c), and
  * the expected table (expected_lines) from a brute-force Moller-Trumbore scan in Python double -
    no BVH, no transforms of the ray, no float: an independent route to the same tuple.

check_rt.py's `fixture` gate pins this file's two outputs against each other (the header and the
table describe the same numbers); its `replay` gate pins the module's answers, ray by ray, against
the table. --print-header dumps the header for eyeballing; --print-expected the table.

The scene's conventions, which the reference repeats on purpose (they are declared in vk_rt.h):
double-sided triangles (back faces hit), and a hit needs tmin < t < tmax strictly.

"""
import math
import struct

# ---------------------------------------------------------------- scene builders

def _tri(a, b, c):
    return [float(a[0]), float(a[1]), float(a[2]),
            float(b[0]), float(b[1]), float(b[2]),
            float(c[0]), float(c[1]), float(c[2])]


def _quad(a, b, c, d):
    return [_tri(a, b, c), _tri(a, c, d)]


def _axis_matrix(sx, sy, sz, ry_deg, tx, ty, tz):
    """world = Ry * S * local + t, as row-major 3x4 (the vk_rt.h layout)."""
    th = math.radians(ry_deg)
    c, s = math.cos(th), math.sin(th)
    return [c * sx, 0.0, s * sz, float(tx),
            0.0, float(sy), 0.0, float(ty),
            -s * sx, 0.0, c * sz, float(tz)]


def _rx_matrix(s, rx_deg, tx, ty, tz):
    th = math.radians(rx_deg)
    c, s2 = math.cos(th), math.sin(th)
    return [float(s), 0.0, 0.0, float(tx),
            0.0, c * float(s), -s2 * float(s), float(ty),
            0.0, s2 * float(s), c * float(s), float(tz)]


def _identity():
    return [1.0, 0.0, 0.0, 0.0,
            0.0, 1.0, 0.0, 0.0,
            0.0, 0.0, 1.0, 0.0]


# G0: world, flat. Floor, a wall with a window hole, a slab, a small ceiling patch.
def world_tris():
    tris = []
    # floor y=0 over [-10,10]^2 (two tris)
    tris += _quad((-10, 0, -10), (10, 0, -10), (10, 0, 10), (-10, 0, 10))
    # wall z=-6, x in [-8,8], y in [0,4], hole x in [-1,1], y in [1,2.5]
    tris += _quad((-8, 0, -6), (-1, 0, -6), (-1, 4, -6), (-8, 4, -6))
    tris += _quad((1, 0, -6), (8, 0, -6), (8, 4, -6), (1, 4, -6))
    tris += _quad((-1, 0, -6), (1, 0, -6), (1, 1, -6), (-1, 1, -6))
    tris += _quad((-1, 2.5, -6), (1, 2.5, -6), (1, 4, -6), (-1, 4, -6))
    # slab y=2 over x in [4,7], z in [-2,2] (two tris) - the sun blocker
    tris += _quad((4, 2, -2), (7, 2, -2), (7, 2, 2), (4, 2, 2))
    # ceiling patch y=4 over x in [-3,3], z in [2,8] (two tris) - an "indoors" blocker
    tris += _quad((-3, 4, 2), (3, 4, 2), (3, 4, 8), (-3, 4, 8))
    return tris


# G1: unit box sitting on y=0 (12 tris - over the leaf bound, so its BVH is a real tree)
def box_tris():
    p = [(-0.5, 0, -0.5), (0.5, 0, -0.5), (0.5, 0, 0.5), (-0.5, 0, 0.5),
         (-0.5, 1, -0.5), (0.5, 1, -0.5), (0.5, 1, 0.5), (-0.5, 1, 0.5)]
    tris = []
    tris += _quad(p[0], p[1], p[2], p[3])        # bottom
    tris += _quad(p[4], p[5], p[6], p[7])        # top
    tris += _quad(p[0], p[1], p[5], p[4])        # front z=-0.5
    tris += _quad(p[3], p[2], p[6], p[7])        # back z=+0.5
    tris += _quad(p[0], p[3], p[7], p[4])        # left x=-0.5
    tris += _quad(p[1], p[2], p[6], p[5])        # right x=+0.5
    return tris


# G2: pyramid, flat: base (2 tris) + 4 sides
def pyramid_tris():
    a = (-0.5, 0, -0.5)
    b = (0.5, 0, -0.5)
    c = (0.5, 0, 0.5)
    d = (-0.5, 0, 0.5)
    apex = (0.0, 1.0, 0.0)
    tris = [_tri(a, b, c), _tri(a, c, d)]
    tris.append(_tri(a, b, apex))
    tris.append(_tri(b, c, apex))
    tris.append(_tri(a, d, apex))
    tris.append(_tri(d, c, apex))
    return tris


def scene():
    """geoms: list of (name, tris, flat). insts: list of (geom, m12, mask, custom)."""
    geoms = [
        ("world", world_tris(), 1),
        ("box", box_tris(), 0),
        ("pyramid", pyramid_tris(), 0),
    ]
    insts = [
        (0, _identity(), 1, 0),
        (1, _axis_matrix(1, 1, 1, 0, 2, 0, 0), 3, 101),   # mask 3: the mask probes need one
        (1, _axis_matrix(2, 2.5, 2, 30, -3, 0, 2), 1, 102),
        (2, _rx_matrix(1.5, 18, 0, 0, -4), 1, 103),
    ]
    return geoms, insts


# ---------------------------------------------------------------- rays

def _norm(v):
    l = math.sqrt(v[0] ** 2 + v[1] ** 2 + v[2] ** 2)
    return (v[0] / l, v[1] / l, v[2] / l)


SUN = _norm((0.4, 1.0, -0.36))   # up toward the sun


def rays():
    """(kind, ro, rd, tmin, tmax, mask). kind is a label only - the module answers the same two
    questions either way."""
    r = []
    tmin = 0.001

    # sun / shadow rays from floor points (up at the SUN): occluded by the slab or the ceiling?
    floor_pts = [(-2, 0.05, -1), (5, 0.05, 0), (5, 0.05, 3), (0, 0.05, 4), (0, 0.05, -4),
                 (2, 0.05, 0), (6.5, 0.05, 1.9), (4.1, 0.05, -1.9), (7.1, 0.05, 0),
                 (-2.9, 0.05, 7.9), (-6, 0.05, -5), (9.9, 0.05, 9.9), (-3.1, 0.05, 1.9)]
    for p in floor_pts:
        r.append(("sun", p, SUN, tmin, 30.0, 1))

    # AO fans at floor points: 10 directions each, near-hemisphere + grazing
    ao_pts = [(-2, 0.02, -1), (5, 0.02, 0), (2, 0.02, 0), (0, 0.02, 4)]
    for p in ao_pts:
        for k in range(10):
            a = k * (2.0 * math.pi / 10.0) + 0.117
            tilt = [0.05, 0.55, 0.95][k % 3]
            d = _norm((math.cos(a) * (1.0 - tilt), tilt + 0.02, math.sin(a) * (1.0 - tilt)))
            r.append(("ao", p, d, tmin, 2.5, 1))

    # reflection / mirror rays: camera looking at the floor; floor normal +y flips rd.y
    cam = (0.0, 1.6, 6.0)
    for tx, tz in [(0, 0), (2, 0), (3, -0.5), (-3, 2), (0, -4), (5.5, 0),
                   (0.2, -5.9), (-5, -5), (2, 5), (5.5, 8), (-3, -6)]:
        d0 = _norm((tx - cam[0], 0.0 - cam[1], tz - cam[2]))
        if d0[1] >= -1e-9:
            continue
        # mirror about the y=0 floor: origin at the floor point (plus bias), y of the direction flipped
        s = (0.0 - cam[1]) / d0[1]
        fx, fz = cam[0] + s * d0[0], cam[2] + s * d0[2]
        d1 = (d0[0], -d0[1], d0[2])
        r.append(("refl", (fx, 0.02, fz), d1, tmin, 25.0, 1))

    # mask probes: the same ray at mask 1 (everything) and mask 2 (only the mask-3 box).
    # it must hit the floor first and the wall never - so mask 1 hits, mask 2 must MISS,
    # and "mask leaks" reads straight off the expected table.
    r.append(("mask", (0, 1.6, 6.0), _norm((0, -1.6, -10)), tmin, 25.0, 1))
    r.append(("mask", (0, 1.6, 6.0), _norm((0, -1.6, -10)), tmin, 25.0, 2))
    return r


# ---------------------------------------------------------------- C header

def _c(f):
    """float literal that survives the float round-trip textually (repr of the f32 value)."""
    return "%.9g" % struct.unpack("f", struct.pack("f", f))[0]


def emit_header():
    geoms, insts = scene()
    out = []
    out.append("/* IW4x32: generated by iw4x32/vkrender/tools/rt_fixture.py - do not hand-edit.")
    out.append(" * The checker's fixture scene; the same numbers, brute-forced in Python, are the")
    out.append(" * expected table check_rt.py compares against. */")
    out.append("#ifndef IW4X32_RT_FIXTURE_H")
    out.append("#define IW4X32_RT_FIXTURE_H")
    out.append("")
    out.append("#include <stdint.h>")
    out.append("")
    for gi, (name, tris, flat) in enumerate(geoms):
        out.append("/* geom %d: %s, %d tris, %s */" % (gi, name, len(tris), "flat" if flat else "bvh"))
        out.append("static const float rt_fix_geom%d[] = {" % gi)
        for t in tris:
            out.append("  " + ", ".join(_c(v) for v in t) + ",")
        out.append("};")
    out.append("")
    out.append("static const uint32_t rt_fix_geom_tri[] = {" +
               ", ".join(str(len(t)) for (_, t, _) in geoms) + "};")
    out.append("static const int rt_fix_geom_flat[] = {" +
               ", ".join(str(f) for (_, _, f) in geoms) + "};")
    out.append("")
    out.append("static const uint32_t rt_fix_inst_geom[] = {" +
               ", ".join(str(g) for (g, _, _, _) in insts) + "};")
    out.append("static const uint32_t rt_fix_inst_mask[] = {" +
               ", ".join(str(m) for (_, _, m, _) in insts) + "};")
    out.append("static const uint32_t rt_fix_inst_custom[] = {" +
               ", ".join(str(c) for (_, _, _, c) in insts) + "};")
    out.append("static const float rt_fix_inst_m[][12] = {")
    for (_, m, _, _) in insts:
        out.append("  {" + ", ".join(_c(v) for v in m) + "},")
    out.append("};")
    out.append("")
    rs = rays()
    out.append("/* kind, ro(3), rd(3), tmin, tmax, ray_mask */")
    out.append("static const float rt_fix_ray[][8] = { /* ro3 rd3 tmin tmax */")
    for (kind, ro, rd, tmin, tmax, mask) in rs:
        out.append("  {" + ", ".join(_c(v) for v in list(ro) + list(rd) + [tmin, tmax]) +
                   "}, /* %s mask=%d */" % (kind, mask))
    out.append("};")
    out.append("static const uint32_t rt_fix_ray_mask[] = {" +
               ", ".join(str(m) for (_, _, _, _, _, m) in rs) + "};")
    out.append("#define RT_FIX_GEOM_COUNT %d" % len(geoms))
    out.append("#define RT_FIX_INST_COUNT %d" % len(insts))
    out.append("#define RT_FIX_RAY_COUNT %d" % len(rs))
    out.append("#endif")
    out.append("")
    return "\n".join(out)


# ---------------------------------------------------------------- reference

def _xform(m, p):
    return (m[0] * p[0] + m[1] * p[1] + m[2] * p[2] + m[3],
            m[4] * p[0] + m[5] * p[1] + m[6] * p[2] + m[7],
            m[8] * p[0] + m[9] * p[1] + m[10] * p[2] + m[11])


def world_triangles():
    """every (inst_idx, geom_idx, prim_idx, v9_world) - the brute force list."""
    geoms, insts = scene()
    out = []
    for ii, (gi, m, _mask, _cu) in enumerate(insts):
        for pi, t in enumerate(geoms[gi][1]):
            a = _xform(m, t[0:3])
            b = _xform(m, t[3:6])
            c = _xform(m, t[6:9])
            out.append((ii, gi, pi, a, b, c))
    return out


def _mt(ro, rd, a, b, c):
    """Moller-Trumbore, double; both-sided; returns t or None (window applied by caller)."""
    e1 = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
    e2 = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
    p = (rd[1] * e2[2] - rd[2] * e2[1],
         rd[2] * e2[0] - rd[0] * e2[2],
         rd[0] * e2[1] - rd[1] * e2[0])
    det = e1[0] * p[0] + e1[1] * p[1] + e1[2] * p[2]
    if abs(det) <= 1e-12:
        return None
    inv = 1.0 / det
    tv = (ro[0] - a[0], ro[1] - a[1], ro[2] - a[2])
    u = (tv[0] * p[0] + tv[1] * p[1] + tv[2] * p[2]) * inv
    if u < 0.0 or u > 1.0:
        return None
    q = (tv[1] * e1[2] - tv[2] * e1[1],
         tv[2] * e1[0] - tv[0] * e1[2],
         tv[0] * e1[1] - tv[1] * e1[0])
    v = (rd[0] * q[0] + rd[1] * q[1] + rd[2] * q[2]) * inv
    if v < 0.0 or u + v > 1.0:
        return None
    t = (e2[0] * q[0] + e2[1] * q[1] + e2[2] * q[2]) * inv
    return t


def _normal(a, b, c):
    e1 = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
    e2 = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
    n = (e1[1] * e2[2] - e1[2] * e2[1],
         e1[2] * e2[0] - e1[0] * e2[2],
         e1[0] * e2[1] - e1[1] * e2[0])
    l = math.sqrt(n[0] ** 2 + n[1] ** 2 + n[2] ** 2)
    if l == 0.0:
        return (0.0, 0.0, 0.0)
    return (n[0] / l, n[1] / l, n[2] / l)


def ray_answer(ro, rd, tmin, tmax, mask):
    """the brute-force answer for one ray: None or (t, inst, geom, prim, normal)."""
    geoms, insts = scene()
    best = None
    for (ii, gi, pi, a, b, c) in world_triangles():
        if insts[ii][2] & mask == 0:
            continue
        t = _mt(ro, rd, a, b, c)
        if t is None or not (tmin < t < tmax):
            continue
        if best is None or t < best[0]:
            best = (t, ii, gi, pi, _normal(a, b, c))
    return best


def expected_lines():
    out = []
    for i, (kind, ro, rd, tmin, tmax, mask) in enumerate(rays()):
        ans = ray_answer(ro, rd, tmin, tmax, mask)
        if ans is None:
            out.append("ray %03d %s miss" % (i, kind))
        else:
            t, ii, gi, pi, n = ans
            out.append("ray %03d %s hit t=%.4f inst=%u geom=%u prim=%u n=%.4f,%.4f,%.4f"
                       % (i, kind, t, ii, gi, pi, n[0], n[1], n[2]))
    return out


if __name__ == "__main__":
    import sys
    if "--print-header" in sys.argv:
        print(emit_header())
    elif "--print-expected" in sys.argv:
        print("\n".join(expected_lines()))
    else:
        geoms, insts = scene()
        rs = rays()
        print("fixture: %d geoms (%d tris), %d instances, %d rays"
              % (len(geoms), sum(len(t) for (_, t, _) in geoms), len(insts), len(rs)))
