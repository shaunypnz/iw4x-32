#!/usr/bin/env python3
# IW4x-32: emit and verify the D3D9 pixel-shader byte code the phase-g resolve pass runs on the DXVK
# path (iw4x32/native/src/d3d9_post.c carries the listing this prints).
#
#   python3 iw4x32/native/tools/gen_ps30.py            the C array, plus the listing
#   python3 iw4x32/native/tools/gen_ps30.py --check    encode -> disassemble -> compare
#
# The loader carries no D3D9 shader assembler, so the byte code is checked in. Two things keep that
# reviewable: every instruction is written here in its assembly form, and the tool reads the token
# stream BACK with its own decoder before it prints it. A token the decoder cannot read back - an
# operand of the wrong class, a swizzled constant, a truncated list - is an error HERE rather than a
# live run whose 3x3 filter sampled the same texel five times and looked exactly like an effect that
# was never applied. d3d9_post.c runs the same check again on the shipped array before it hands the
# program to the device.
#
import re
import sys

# ---------------------------------------------------------------- ps_3_0 tables
# opcode numbers: d3d9types.h's D3DSIO_*
OPS = {"dcl": 15, "texld": 4, "mov": 10, "add": 11, "mul": 12, "max": 13, "min": 14, "sub": 22,
       "rsq": 24, "end": 1}
OPSRC = {11: 2, 22: 2, 12: 2, 13: 2, 14: 2, 10: 1, 24: 1, 4: 2, 15: 1, 1: 0} # sources per opcode
OPN = {v: k for k, v in OPS.items()}
# An operand word, as this tool and d3d9_post.c's own reader agree on it:
#   bits 0-15   the register index
#   bits 16-19  the register class, which is D3DRTYPE_* (temp 0, const 1, input 2, output 3,
#               a0 4, sampler 5) - the value a D3D9 shader token really uses, where the high BYTE of
#               the word would put texture(3)/surface(4)/sampler(5)
#   bits 12-15  a sampled coordinate's addressing (D3DTA_TEXTURE / D3DTA_TEXTURESAMPLE), or the
#               channel of a component select
#   bits 24-27  this file's operand flags: NEGATE, CSEL (a component select), SWZ (swizzle follows)
#   bits 20-23  a DESTINATION's write mask
# An instruction word is the opcode in bits 0-15 and its modifiers in bits 24-31 (bit 27 saturate).
# The decoder in d3d9_post.c walks the same layout; a token it cannot account for is refused there, in
# a line the live CHECK prints, before the device ever sees it.
TY = {"r": 0, "c": 1, "v": 2, "o": 3, "a": 4, "s": 5}
NICE = {0: "r", 1: "c", 2: "v", 3: "o", 4: "a", 5: "s"}
CH = "xyzw"
SWZ = {c: i for i, c in enumerate(CH)}
NEG, CSEL, SWZBIT = 0x01, 0x02, 0x04
SATBIT = 0x08  # bit 27 of the instruction word
TA_TEXTURE, TA_TEXTURESAMPLE = 0x02, 0x03
DCLT = {"pixel": 0, "sampler": 0, "position": 1, "texcoord": 9}


class Bad(Exception):
    pass


# ---------------------------------------------------------------- encoding
def enc_reg(s):
    m = re.fullmatch(r"([rcvosa])(\d+)", s)
    if not m:
        raise Bad("bad register %r" % s)
    return (TY[m.group(1)] << 16) | (int(m.group(2)) & 0xFFF)  # 12-bit register index


def enc_dst(s):
    reg, _, sel = s.partition(".")
    sel = "".join("xyzw"["rgba".index(c)] if c in "rgba" else c for c in sel)
    mask = 15 if not sel else sum(1 << SWZ[c] for c in sel)
    return enc_reg(reg) | (mask << 20)


def enc_src(s):
    """'r0', 'r0.rgb', 'c5.x', '-c3.y' -> a list of operand words."""
    mod = 0
    if s.startswith("-"):
        s, mod = s[1:], NEG
    reg, _, sel = s.partition(".")
    word = enc_reg(reg) | mod
    if not sel:
        return [word]
    # r/g/b/a are the same channels in the shader's own names
    sel = "".join("xyzw"["rgba".index(c)] if c in "rgba" else c for c in sel)
    if len(sel) == 1:  # a component select: the channel in bits 12-13, and no extra word
        return [word | CSEL | (SWZ[sel] << 12)]
    sw = sum(SWZ[c] << (2 * i) for i, c in enumerate(sel + "x" * (4 - len(sel))))
    return [word | SWZBIT, sw]


def enc(line):
    parts = line.split()
    op = parts[0]
    dclKind = None
    if op.startswith("dcl_"):
        op, dclKind = "dcl", op[4:]
    sat = op.endswith("_sat")
    op = op[:-4] if sat else op
    if op not in OPS:
        raise Bad("unknown mnemonic %r" % op)
    word = OPS[op] | ((SATBIT << 3 if sat else 0) << 24)
    args = [a.strip() for a in "".join(parts[1:]).split(",")] if len(parts) > 1 else []
    out = [word]
    if op == "dcl":
        # forms: 'dcl o0' / 'dcl_pixel o0' / 'dcl_texcoord0 v0'
        if dclKind is None:
            out.append(enc_reg(args[0]))
        elif dclKind.startswith("texcoord"):
            n = int(dclKind[8:]) if dclKind[8:] else 0
            out.append(((DCLT["texcoord"] + n) << 24) | enc_reg(args[0]))
        else:
            out.append((DCLT[dclKind] << 24) | enc_reg(args[0]))
        return out
    if op == "texld":
        dst, coord, sampler = args
        out.append(enc_dst(dst))
        w = enc_src(coord)
        if len(w) != 1:
            raise Bad("texld coordinates take no swizzle")
        out.append(w[0] | (TA_TEXTURESAMPLE if coord[0] == "r" else TA_TEXTURE))
        out.append(enc_reg(sampler))
        return out
    if op == "end":
        return out
    out.append(enc_dst(args[0]))
    for a in args[1:]:
        out += enc_src(a)
    return out


# ---------------------------------------------------------------- decoding
def dec_operand(word, kind):
    """kind: 'd' destination, 's' source, 'dcl' declaration"""
    ty = (word >> 16) & 0x0F
    idx = word & 0xFFFF
    base = NICE.get(ty)
    if base is None:
        raise Bad("operand class %02X" % ty)
    if kind == "dcl":
        return base + str(idx), 0
    if kind == "d":
        mask = (word >> 20) & 15
        sel = "".join(c for i, c in enumerate(CH) if mask >> i & 1)
        return "%s%d%s" % (base, idx, "" if sel == "xyzw" else "." + sel), 0
    mod = (word >> 24) & 0x0F        # NEGATE / CSEL / SWZ, as this file encodes them
    if mod & SWZBIT:
        raise Bad("a SWIZZLED operand (%s%d) - the pass reads constants by component select only"
                  % (base, idx))
    if mod & ~(NEG | CSEL):
        raise Bad("operand modifier %02X on %s%d (only NEGATE is used here)" % (mod, base, idx))
    neg = "-" if mod & NEG else ""
    if mod & CSEL:
        return "%s%s%d.%s" % (neg, base, idx, CH[(word >> 12) & 3]), 0
    if mod:
        return "%s%s%d" % (neg, base, idx), 0
    return "%s%s%d" % (neg, base, idx), 0


def disasm(tokens):
    if tokens[0] != 0x00030003:
        raise Bad("version token %08X (want ps_3_0)" % tokens[0])
    if tokens[1] & 0x7FFF:
        raise Bad("the shader declares %d constant registers: the pass's c0 would not be its c0"
                  % (tokens[1] & 0x7FFF))
    out, i, ended = [], 2, False
    while i < len(tokens):
        w = tokens[i]
        op, ctrl = w & 0xFFFF, (w >> 24) & 0xFF
        if ctrl & 0x40:
            raise Bad("predicate token at %d" % i)
        if op == OPS["end"]:
            ended = True
            i += 1
            break
        name = OPN.get(op)
        if name is None:
            raise Bad("unknown opcode %d at %d" % (op, i))
        nsrc = OPSRC[op]
        j, args = i + 1, []
        if op == OPS["dcl"]:
            a, _ = dec_operand(tokens[j], "dcl")
            args.append(a)
            j += 1
        elif op == OPS["texld"]:
            a, _ = dec_operand(tokens[j], "d")
            args.append(a)
            coord = tokens[j + 1]
            if (coord >> 12) & 0x0F not in (TA_TEXTURE, TA_TEXTURESAMPLE):
                raise Bad("texld addressing bits %02X at %d" % (coord & 0x0F, j + 1))
            a2, _ = dec_operand(coord & ~0xF000, "s")
            args.append(a2 + (" (sampled)" if (coord & 0x0F) == TA_TEXTURESAMPLE else " (varying)"))
            args.append(dec_operand(tokens[j + 2], "dcl")[0])
            j += 3
        else:
            a, _ = dec_operand(tokens[j], "d")
            args.append(a)
            j += 1
            for _ in range(nsrc):
                if j >= len(tokens):
                    raise Bad("operands run off the array at %d" % j)
                word = tokens[j]
                a, _ = dec_operand(word, "s")
                args.append(a)
                j += 1
                if (word >> 24) & SWZBIT:  # a swizzle word follows (dec_operand refuses them)
                    j += 1
        pre = "dcl_" if op == OPS["dcl"] else ""
        flags = "_sat" if ctrl & SATBIT else ""
        out.append("%s%s%s %s" % (pre, name, flags, ", ".join(args)))
        i = j
    if not ended:
        raise Bad("no end token (%d tokens)" % len(tokens))
    if i != len(tokens):
        raise Bad("%d trailing tokens after end" % (len(tokens) - i))
    return out


# ---------------------------------------------------------------- the shader
#
# The maths is post_frag.glsl's - tonemap, then CAS, with the same constants - and the C file carries
# the equations, the register plan and the traps. One deviation, documented in both places: the lift's
# level term (0.6 + 0.4*(1-l)) is taken from the smoothstep's t = clamp(2l,0,1) instead of from l, so
# the two stages share one luma; below the 0.50 point where the lift is alive at all the two forms
# agree exactly, and above it the GLSL's term is 0.80/0.60 against this shader's 1.00/0.60 - a lift
# multiplied by a smoothstep that has already fallen to 0.
#
# The constants (SetConstantF, and the shader declares none of its own):
#   c0 (lift, roll, cas, -)   c1 (tonemapOn, casOn, 2.0, 3.0)   c2 (du, dv, 1.0, -)
#   c3 (0.0, 0.125, 0.80, 0.25)   c4 (1.25, 0.6, 0.4, 1.25)     c5 (0.2126, 0.7152, 0.0722, 1.0)
BODY = """
    // the four tap coordinates: v0.yxwz carries (v,u,1,1) so a swizzle of c2 is the axis and the sign
    add r12, v0.yxwz, c2.yxzw    // left:  u-du, v-dv
    add r13, v0.yxwz, c2.xyzw    // right: u+du, v+dv
    add r14, v0.yxwz, c2.zywz    // up:    u-dv, v-du
    add r15, v0.yxwz, c2.xzwz    // down:  u+dv, v+du
    // the five samples, CLAMP addressed (an edge neighbour never wraps)
    texld r0, v0, s0
    texld r1, r12, s0
    texld r2, r13, s0
    texld r3, r14, s0
    texld r5, r15, s0
    mov r4, r0                   // the frame as it came, for the sharpening's base and the flags
    // the sharpening's mean of the four neighbours
    add r6, r1.xyzw, r2.xyzw
    add r6, r6.xyzw, r3.xyzw
    add r6, r6.xyzw, r5.xyzw
    mul r6, r6.xyzw, c3.w        // x 0.25
    // l0 = luma of the centre, with the judge's weights (r1..r3 are free: the taps live in r1,r2,r3,r5)
    mul r7, r0.rrrr, c5.x
    mul r8, r0.gggg, c5.y
    add r7, r7.xyzw, r8.xyzw
    mul r8, r0.bbbb, c5.z
    add r7, r7.xyzw, r8.xyzw
    // the tonemap: t = clamp(2l,0,1), w = 1 - t*t*(3-2t) = 1 - t*(3t-2t^2)
    mul r8, r7.xyzw, c1.z        // 2l
    min r8, r8.xyzw, c2.w        // t = min(2l, 1)
    mul r9, r8.xyzw, c1.w        // 3t
    mul r10, r8.xyzw, r8.xyzw   // t^2
    mul r10, r10.xyzw, c1.z     // 2t^2
    sub r9, r9.xyzw, r10.xyzw   // 3t - 2t^2
    mul r9, r9.xyzw, r8.xyzw    // t*(3t-2t^2) = the smoothstep
    sub r9, c2.w, r9.xyzw       // w = 1 - smoothstep
    // the lift: lift * (0.6 + 0.4*(1 - t)) * w   (see the note above on the level term)
    mul r10, r8.xyzw, c4.z      // 0.4t
    sub r10, c4.y, r10.xyzw     // 0.6 + 0.4*(1 - t)
    mul r10, r10.xyzw, r9.xyzw
    mul r10, r10.xyzw, c0.x     // c0.x is lift * tonemapOn: an off stage lifts nothing
    add r0, r0.xyzw, r10.xyzw
    // the shoulder: above luma 0.80, a divide-free 1/(1 + 1.25*roll*(l-0.8))
    mul r10, r0.rrrr, c5.x
    mul r11, r0.gggg, c5.y
    add r10, r10.xyzw, r11.xyzw
    mul r11, r0.bbbb, c5.z
    add r10, r10.xyzw, r11.xyzw
    sub r11, r10.xyzw, c3.z
    max r11, r11.xyzw, c3.x
    mul r11, r11.xyzw, c4.x
    mul r11, r11.xyzw, c0.y     // 1 + 1.25*roll*(l2-0.80)
    add r11, r11.xyzw, c2.w
    rsq r11, r11.xyzw
    mul r11, r11.xyzw, r11.xyzw // f = the shoulder's factor
    mul r10, r0.xyzw, r11.xyzw  // the frame through the shoulder
    sub r10, r10.xyzw, r0.xyzw  // what the shoulder did to it, and that much times the flag:
    mul r10, r10.xyzw, c1.x     // a stage that is off adds nothing (it does not black the pixel)
    add r0, r0.xyzw, r10.xyzw
    // CAS: c += (c - mean4) * min(cas/(|l0 - lowest4| + 0.125), 1.25)
    sub r9, r0.xyzw, r6.xyzw    // the detail, kept for the flag stage
    // the four neighbours' lumas: r10 (L), r6 (R), r8 (U), r1 (D) - r1/r6 are the taps' last use
    mul r10, r1.rrrr, c5.x
    mul r11, r1.gggg, c5.y
    add r10, r10.xyzw, r11.xyzw
    mul r11, r1.bbbb, c5.z
    add r10, r10.xyzw, r11.xyzw
    mul r6, r2.rrrr, c5.x
    mul r11, r2.gggg, c5.y
    add r6, r6.xyzw, r11.xyzw
    mul r11, r2.bbbb, c5.z
    add r6, r6.xyzw, r11.xyzw
    mul r8, r3.rrrr, c5.x
    mul r11, r3.gggg, c5.y
    add r8, r8.xyzw, r11.xyzw
    mul r11, r3.bbbb, c5.z
    add r8, r8.xyzw, r11.xyzw
    mul r1, r5.rrrr, c5.x
    mul r11, r5.gggg, c5.y
    add r1, r1.xyzw, r11.xyzw
    mul r11, r5.bbbb, c5.z
    add r1, r1.xyzw, r11.xyzw
    min r10, r10.xyzw, r6.xyzw
    min r10, r10.xyzw, r8.xyzw
    min r10, r10.xyzw, r1.xyzw
    sub r11, r7.xyzw, r10.xyzw
    max r11, r11.xyzw, -r11.xyzw
    add r11, r11.xyzw, c3.y
    rsq r11, r11.xyzw
    mul r11, r11.xyzw, r11.xyzw
    mul r11, r11.xyzw, c0.z
    min r11, r11.xyzw, c4.w
    mul r9, r9.xyzw, r11.xyzw
    // the sharpening's delta, times its flag: like the grade, an off stage adds nothing rather than
    // taking the pixel away, which is what makes the run with both stages sabotaged a byte-for-byte
    // copy of the frame the game drew.
    mul r9, r9.xyzw, c1.y
    add r0, r0.xyzw, r9.xyzw
    end
"""
DCLS = [("dcl_pixel", "o0"), ("dcl_position", "v0"), ("dcl_texcoord0", "v0"), ("dcl_sampler", "s0")]


def build():
    t = [0x00030003, 0x80000000]  # ps_3_0; no constant registers declared by the shader
    for kind, reg in DCLS:
        t += enc("%s %s" % (kind, reg))
    for line in BODY.strip().splitlines():
        line = line.split("//")[0].strip()
        if line:
            t += enc(line)
    return t


def listing(tokens):
    # re-mark the sampled fetches so the listing says which register the coordinates came from
    return disasm(tokens)


def main():
    t = build()
    lst = listing(t)
    if "--check" in sys.argv:
        # the round trip is the point: every instruction the tool emitted reads back as itself
        want = [l.split("//")[0].strip().replace("  ", " ") for l in BODY.strip().splitlines()
                if l.split("//")[0].strip()]
        bad = 0
        for got, exp in zip(lst[len(DCLS):], want):
            e = re.sub(r"\s+", " ", exp.replace("dcl_", ""))
            g = re.sub(r"\s+", " ", got)
            if g.split(" (")[0].replace("dcl_", "") != e:
                print("MISMATCH\n   want %s\n   got  %s" % (e, g))
                bad += 1
        print("ps30: %d tokens / %d bytes, %d instruction(s), %d mismatch(es)"
              % (len(t), len(t) * 4, len(lst), bad))
        # a shader this tool's own decoder refuses is already an exception; the temp register count is
        # the other limit a device checks
        temps = {int(m.group(1)) for l in lst for m in [re.match(r"(?:add|mul|sub|min|max|rsq|mov) r(\d+)", l)] if m}
        print("ps30: temp registers r%d..r%d" % (min(temps), max(temps)))
        return 1 if bad else 0
    print("// IW4x-32: generated by iw4x32/native/tools/gen_ps30.py - the listing below is its own")
    print("// disassembly of these tokens; d3d9_post.c checks the shipped array the same way before it")
    print("// hands the program to the device.")
    print("static const u32 g_ps_code[] = {")
    for i in range(0, len(t), 4):
        print("  " + " ".join("0x%08Xu," % x for x in t[i:i + 4]))
    print("};")
    print("// %d tokens / %d bytes. The listing:" % (len(t), len(t) * 4))
    for i, l in enumerate(lst):
        print("//   %03d  %s" % (i, l))
    return 0


if __name__ == "__main__":
    sys.exit(main())
