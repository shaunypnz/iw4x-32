#!/usr/bin/env python3
"""
check_tables.py - the generated IW4x32Tables.hpp must hold exactly the entries of
iw4x32/reference/engine_patches.json: the counts per kind and per role, and every address,
value and byte of every entry.

    python3 iw4x32/tools/check_tables.py [--json FILE] [--header FILE]

Exits 0 when the header matches, 1 with the first differences listed. Run gen_tables.py to fix it.
"""
import argparse
import json
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
DEFAULT_JSON = os.path.join(ROOT, "iw4x32", "reference", "engine_patches.json")
DEFAULT_HEADER = os.path.join(ROOT, "src", "Components", "Modules", "IW4x32Tables.hpp")

sys.path.insert(0, HERE)
import gen_tables  # the layout token below is gen_tables.py's, so the check cannot drift from the generator

ROLE = {"client": 0, "server": 1}


def num(v):
    return int(v, 16) if isinstance(v, str) else int(v)


def table(text, name):
    # a table with no entries is a nullptr in the header (no zero-length arrays in C++): the component walks it
    # by its constexpr count, which is 0, so an empty row list is the honest reading
    if re.search(r"static const [A-Za-z0-9_]+\* const %s = nullptr;" % name, text):
        return []
    m = re.search(r"static const [A-Za-z0-9_]+ %s\[\] = \{(.*?)\n  \};" % name, text, re.S)
    if not m:
        raise SystemExit("IW4x32Tables.hpp: no %s table" % name)
    rows = []
    for line in m.group(1).splitlines():
        line = line.strip()
        if not line:
            continue
        if not line.startswith("{") or not line.endswith("},"):
            raise SystemExit("IW4x32Tables.hpp: unparsable %s line: %r" % (name, line))
        rows.append(split_fields(line[1:-2]))
    return rows


def split_fields(s):
    out, depth, cur, instr, esc = [], 0, "", False, False
    for ch in s:
        if instr:
            cur += ch
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                instr = False
            continue
        if ch == '"':
            instr = True
            cur += ch
        elif ch == "{":
            depth += 1
            cur += ch
        elif ch == "}":
            depth -= 1
            cur += ch
        elif ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def val(f):
    """header fields are hex (0x...) or plain decimal"""
    return int(f, 16) if f.startswith("0x") or f.startswith("-0x") else int(f)


def bytepool(text):
    m = re.search(r"static const unsigned char IW4x32_Bytes\[(\d+)\] = \{(.*?)\};", text, re.S)
    if not m:
        raise SystemExit("IW4x32Tables.hpp: no IW4x32_Bytes pool")
    data = bytes(int(x, 16) for x in re.findall(r"0x[0-9a-fA-F]{2}", m.group(2)))
    if len(data) != int(m.group(1)):
        raise SystemExit("IW4x32Tables.hpp: IW4x32_Bytes says %s entries, found %d" % (m.group(1), len(data)))
    return data


def counts(rows, key):
    out = {}
    for r in rows:
        k = val(r[key])
        out[k] = out.get(k, 0) + 1
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default=DEFAULT_JSON)
    ap.add_argument("--header", default=DEFAULT_HEADER)
    ap.add_argument("--exe", default=None,
                    help="a pristine iw4x.exe: re-read every site from it (the tables' old values, byte patches "
                         "and hooks must match the file the patcher will find at run time)")
    ap.add_argument("--pairable-exe", default=None,
                    help="an iw4x.exe that says it ALREADY carries this table set (the file pass: patch_engine "
                          "P1-P7). Re-read IW4x32::PairPrePatchedEngine's rules from the file: exit 0 means the "
                          "component would pair it instead of patching it, exit 1 names the first site that says "
                          "otherwise and tallies the pool sites that stayed stock")
    a = ap.parse_args()

    src = json.load(open(a.json))
    if not os.path.exists(a.header):
        sys.exit("MISSING: %s - run iw4x32/tools/gen_tables.py" % a.header)
    text = open(a.header).read()
    pool = bytepool(text)

    bad = []

    def want(cond, msg):
        if not cond:
            bad.append(msg)

    want('IW4x32_ExeMd5 = "%s"' % src["pristine_md5"] in text, "exe md5 %s not in the header" % src["pristine_md5"])
    want("IW4x32_ImageBase = %s" % ("0x%x" % num(src["image_base"])) in text, "image base not in the header")

    # ---- arrays ----
    arrays = table(text, "IW4x32_Arrays")
    want(len(arrays) == len(src["arrays"]), "arrays: %d in the header, %d in the json" % (len(arrays), len(src["arrays"])))
    by_name = {}
    for r, j in zip(arrays, src["arrays"]):
        want(json.loads(r[0]) == j["name"], "array %d: name %s != %s" % (len(by_name), r[0], j["name"]))
        want((val(r[1]), val(r[2]), val(r[3])) == (num(j["old_lo"]), num(j["old_hi"]), num(j["new_size"])),
             "array %s: range/size %s" % (j["name"], r[1:4]))
        want(val(r[6]) == ROLE[j["role"]], "array %s: role" % j["name"])
        want(val(r[7]) == (1 if j["grown_in_place"] else 0), "array %s: grown_in_place" % j["name"])
        # IW4x-32: refBase is the array base of the reference (binary-patched) layout - the json's own 'new'
        # minus new_array_offset, one number per array. The component pairs an already-patched iw4x.exe against
        # it, so a refBase that drifted from the json would point the DLL at a block the engine does not use.
        bases = {(num(o["new"]) - num(o["new_array_offset"])) & 0xFFFFFFFF
                 for o in src["relocation_operands"] if o["array"] == j["name"] and not o.get("fixed")}
        want(len(r) > 8, "array %s: no refBase field in the header" % j["name"])
        if len(r) > 8:
            want((not bases) or bases == {val(r[8])},
                 "array %s: refBase %s, the json says %s" %
                 (j["name"], r[8], ",".join("0x%x" % b for b in sorted(bases)) or "none"))
        by_name[j["name"]] = len(by_name)

    # ---- operands ----
    operands = table(text, "IW4x32_Operands")
    want(len(operands) == len(src["relocation_operands"]),
         "operands: %d in the header, %d in the json" % (len(operands), len(src["relocation_operands"])))
    seen = set()
    for o in src["relocation_operands"]:
        fixed = bool(o.get("fixed"))
        off = num(o["new_array_offset"]) if not fixed else num(o["new"]) - num(o["old"])
        key = (num(o["insn_va"]), num(o["operand_va"]))
        row = next((r for r in operands if (val(r[0]), val(r[1])) == key), None)
        want(row is not None, "operand %s missing" % ("0x%x" % key[1]))
        if not row:
            continue
        want(val(row[2]) == num(o["old"]), "operand 0x%x: old value" % key[1])
        want(val(row[3]) == off & 0xFFFFFFFF, "operand 0x%x: offset 0x%x != 0x%x" % (key[1], val(row[3]), off))
        want(val(row[4]) == by_name[o["array"]], "operand 0x%x: array" % key[1])
        want(val(row[5]) == (1 if fixed else 0), "operand 0x%x: fixed flag" % key[1])
        seen.add(key)
    extra = {(val(r[0]), val(r[1])) for r in operands} - seen
    want(not extra, "operands not in the json: %s" % sorted("0x%x" % e[1] for e in extra))
    # per-array operand blocks
    for i, j in enumerate(src["arrays"]):
        mine = [r for r in operands if val(r[4]) == i]
        want(len(mine) == j["operands"], "array %s: %d operands in the header, %d in the json"
             % (j["name"], len(mine), j["operands"]))
        want(val(arrays[i][4]) == operands.index(mine[0]), "array %s: operand block first" % j["name"])
        want(val(arrays[i][5]) == len(mine), "array %s: operand block count" % j["name"])

    # ---- dual operands (layout-switched addresses inside a moved array) ----
    jd = src.get("dual_operands", [])
    if jd:
        drows = table(text, "IW4x32_DualOperands")
        want(len(drows) == len(jd), "dual operands: %d in the header, %d in the json" % (len(drows), len(jd)))
        for o in jd:
            r = next((x for x in drows if val(x[1]) == num(o["operand_va"])), None)
            want(r is not None, "dual operand %s missing" % o["operand_va"])
            if not r:
                continue
            arr = next(a for a in src["arrays"] if a["name"] == o["array"])
            want((val(r[0]), val(r[2]), val(r[3]), val(r[4]), val(r[5])) ==
                 (num(o["insn_va"]), num(o["old"]), num(o["ours_offset"]), num(o["stock_offset"]), by_name[o["array"]]),
                 "dual operand %s: fields" % o["operand_va"])
            # the stock value must be the stock address the exe holds, seen from the moved array
            want(num(o["old"]) == num(arr["old_lo"]) + num(o["stock_offset"]),
                 "dual operand %s: old %s != %s old_lo + stock_offset" % (o["operand_va"], o["old"], o["array"]))
            want(num(o["ours_offset"]) < num(arr["new_size"]) and num(o["stock_offset"]) < num(arr["new_size"]),
                 "dual operand %s: an offset past the end of %s" % (o["operand_va"], o["array"]))
            want(not any(c["va"] == o["insn_va"] for c in src["code_patches"]),
                 "dual operand %s is also a code patch - the two would fight" % o["insn_va"])
    else:
        want("IW4x32_DualOperands = nullptr;" in text, "IW4x32_DualOperands: the json has none, the header does")
    m = re.search(r"IW4x32_DualOperandsCount = (\d+);", text)
    want(m is not None and int(m.group(1)) == len(jd), "IW4x32_DualOperandsCount != %d" % len(jd))
    want("IW4x32_Players = %d;" % src.get("players", 32) in text, "IW4x32_Players != %d" % src.get("players", 32))

    # ---- IW4x-32: the slot-layout token a client and a server compare at connect (IW4x32.cpp compat) ----
    # It is derived from the json, so a header that was hand-edited or not regenerated after a table change -
    # the one way the compat check could end up advertising a layout its own tables do not lay out - fails here.
    try:
        want("IW4x32_LayoutHash = %s;" % ("0x%x" % gen_tables.layout_hash(src, gen_tables.parse(src))) in text,
             "IW4x32_LayoutHash is not what this json lays out - run gen_tables.py")
    except AssertionError as e:
        want(False, "IW4x32_LayoutHash: the json does not parse as a table set: %s" % e)

    # ---- the in-place cg growth has to fit in the room the tables vacate (IW4x-32) --------------------
    # cg_tail is grown_in_place: cg_s ends at its old_hi and extends by (new - old) of its fixed operands into
    # whatever follows in the image. Every byte of that extension must belong to an array the tables relocate,
    # or CG_Init's memset(cg, 0, <the grown size the tables themselves write>) zeroes live client globals - the
    # client dies seconds after the level loads while a dedicated server (no cgame) never notices. The 48-slot
    # set failed exactly this: growth 0x9B28 into a 0x5318 hole, 0x4810 bytes of globals and the first 12
    # cg_entities entries clobbered (the client_process_up failure).
    tail = next((a for a in src["arrays"] if a["name"] == "cg_tail"), None)
    if tail:
        shifts = {num(o["new"]) - num(o["old"]) for o in src["relocation_operands"] if o.get("fixed")}
        want(len(shifts) == 1, "cg_tail: the fixed operands do not share one shift: %s"
             % sorted("0x%x" % s for s in shifts))
        if len(shifts) == 1:
            shift, at = shifts.pop(), num(tail["old_hi"])          # at = how far cg may grow in place
            need = at + shift
            moved = sorted((num(a["old_lo"]), num(a["old_hi"])) for a in src["arrays"] if not a["grown_in_place"])
            widened = True
            while widened:                                        # merge the relocated ranges into one run
                widened = False
                for lo, hi in moved:
                    if lo <= at < hi:
                        at, widened = hi, True
            want(at >= need,
                 "layout: cg grows in place by 0x%x to 0x%x, but the arrays the tables relocate only cover up to "
                 "0x%x - %d byte(s) of client globals (cg_entities starts at 0x8F60F0) would be zeroed by "
                 "CG_Init's memset(cg). The in-place growth fits at most %d players; past that the tables must "
                 "relocate the globals up to and including cg_entities."
                 % (shift, need, at, need - at, 18 + (at - num(tail["old_hi"])) // 0x52C))

    # ---- cvar domains ----
    cvars = table(text, "IW4x32_CvarDomains")
    want(len(cvars) == len(src["cvar_domains"]), "cvar domains: %d != %d" % (len(cvars), len(src["cvar_domains"])))
    check_bytes(cvars, src["cvar_domains"], pool, bad, "cvar domain")

    # ---- size constants ----
    sizes = table(text, "IW4x32_SizeConstants")
    want(len(sizes) == len(src["size_constants"]), "size constants: %d != %d" % (len(sizes), len(src["size_constants"])))
    role_of = {(num(s["va"]), num(s["old"])): s["role"] for s in src["size_constants"]}
    for o in src["size_constant_operands"]:
        key = (num(o["insn_va"]), num(o["operand_va"]))
        row = next((r for r in sizes if (val(r[0]), val(r[1])) == key), None)
        want(row is not None, "size constant 0x%x missing" % key[0])
        if not row:
            continue
        want((val(row[2]), val(row[3])) == (num(o["old"]), num(o["new"])), "size constant 0x%x: value" % key[0])
        want(val(row[4]) == ROLE[role_of[(key[0], num(o["old"]))]], "size constant 0x%x: role" % key[0])

    # ---- code patches ----
    patches = table(text, "IW4x32_CodePatches")
    want(len(patches) == len(src["code_patches"]), "code patches: %d != %d" % (len(patches), len(src["code_patches"])))
    check_bytes(patches, src["code_patches"], pool, bad, "code patch")
    for r, j in zip(patches, src["code_patches"]):
        want(val(r[5]) == (1 if j.get("dual") else 0), "code patch 0x%x: dual flag" % num(j["va"]))

    # ---- hooks ----
    hooks = table(text, "IW4x32_Hooks")
    want(len(hooks) == len(src["hooks"]), "hooks: %d != %d" % (len(hooks), len(src["hooks"])))
    for r, j in zip(hooks, src["hooks"]):
        want(val(r[0]) == num(j["va"]), "hook: address %s != %s" % (r[0], j["va"]))
        want(json.loads(r[4]) == j["stub"], "hook 0x%x: stub %s != %s" % (num(j["va"]), r[4], j["stub"]))
        want(val(r[2]) == len(bytes.fromhex(j["replaced"])), "hook 0x%x: replaced length" % num(j["va"]))
        want(pool[val(r[1]):val(r[1]) + val(r[2])] == bytes.fromhex(j["replaced"]), "hook 0x%x: replaced bytes" % num(j["va"]))
        want(val(r[3]) == ROLE[j["role"]], "hook 0x%x: role" % num(j["va"]))

    # ---- IW4x-32 wide regions: an instruction that grew because its per-player count left the byte form ----
    jwide = src.get("wide_patches", [])
    wides, wfix = [], []
    if jwide:
        wides = table(text, "IW4x32_Wide")
        wfix = table(text, "IW4x32_WideFixups")
        want(len(wides) == len(jwide), "wide regions: %d in the header, %d in the json" % (len(wides), len(jwide)))
        nfix, regions = 0, []
        for r, j in zip(wides, jwide):
            rep, stub = bytes.fromhex(j["replaced"]), bytes.fromhex(j["stub"])
            va, back = num(j["va"]), num(j["back"])
            want((val(r[0]), val(r[3])) == (va, back), "wide 0x%x: va/back %s %s != %s %s" %
                 (va, r[0], r[3], j["va"], j["back"]))
            want((val(r[4]), val(r[5])) == (len(rep), len(stub)),
                 "wide 0x%x: lengths %s %s != %d %d" % (va, r[4], r[5], len(rep), len(stub)))
            want(pool[val(r[1]):val(r[1]) + len(rep)] == rep, "wide 0x%x: replaced bytes" % va)
            want(pool[val(r[2]):val(r[2]) + len(stub)] == stub, "wide 0x%x: stub bytes" % va)
            want((val(r[6]), val(r[7])) == (ROLE[j["role"]], 1 if j.get("dual") else 0),
                 "wide 0x%x: role/dual" % va)
            want(len(rep) >= 5, "wide 0x%x: %d replaced bytes - the jmp alone is 5" % (va, len(rep)))
            want(stub != rep, "wide 0x%x: its stub replays the pristine bytes" % va)
            fx = j.get("fixups", [])
            want((val(r[8]), val(r[9])) == (nfix, len(fx)),
                 "wide 0x%x: fixup block %s %s != %d %d" % (va, r[8], r[9], nfix, len(fx)))
            for f, row in zip(fx, wfix[val(r[8]):val(r[8]) + len(fx)]):
                want((val(row[0]), val(row[1]), val(row[2])) == (f["at"], f["past"], num(f["target"])),
                     "wide 0x%x: fixup %s != %s..%s %s" % (va, row, f["at"], f["past"], f["target"]))
                want(val(row[1]) <= len(stub), "wide 0x%x: fixup ends past its stub" % va)
                # a branch the stub re-bases must not jump back into the region it left: the bytes there are
                # already the jmp, so the branch would land in the redirect and loop
                want(not (va <= num(f["target"]) < back), "wide 0x%x: fixup %s jumps back into its own region" %
                     (va, f["target"]))
            nfix += len(fx)
            regions.append((va, back))
        want(len(wfix) == nfix, "wide fixups: %d in the header, %d in the json" % (len(wfix), nfix))
        # the redirect clobbers its whole region: no region may cover another region or any in-place patch
        regions.sort()
        for (alo, ahi), (blo, bhi) in zip(regions, regions[1:]):
            want(ahi <= blo, "wide regions 0x%x and 0x%x overlap" % (alo, blo))
        # {va, oldFirst, newFirst, len, ...} for the byte patches, {va, replacedFirst, replacedLen, ...} for hooks
        for kind, rows, lenidx in (("code patch", patches, 3), ("cvar domain", cvars, 3), ("hook", hooks, 2)):
            for r in rows:
                va, ln = val(r[0]), val(r[lenidx])
                for lo, hi in regions:
                    want(not (va < hi and va + ln > lo),
                         "wide region 0x%x covers the %s at 0x%x" % (lo, kind, va))

    # ---- the script-variable pool (IW4x-32) ----
    psec = src.get("pool")
    paddr, pconst = [], []
    if psec:
        paddr = table(text, "IW4x32_PoolAddresses")
        pconst = table(text, "IW4x32_PoolConstants")
        want(len(paddr) == len(psec["address_sites"]),
             "pool address sites: %d in the header, %d in the json" % (len(paddr), len(psec["address_sites"])))
        want(len(pconst) == len(psec["constant_sites"]),
             "pool constant sites: %d in the header, %d in the json" % (len(pconst), len(psec["constant_sites"])))
        # every pool site carries the whole instruction it was found in, and its operand address must be that
        # instruction's ONE match for the old value - the rule the tables are built with. A site whose operand_va
        # is off by two bytes passes every count and makes the patcher refuse the exe at run time, so it is
        # checked here, where a mistake costs seconds instead of a live test.
        #
        # The geometry numbers .text folds are not only the six stock ones: the compiler also folds DERIVED
        # forms, and every one of them has to follow its base or the pool runs half grown (measured on the
        # test host at 25-48 connections, banks below cap, fault at the free-list unlink 0x437190):
        #   parent_cap - 1  the parent pool's last index, a walk bound (0x4a5fd3 cmp esi, 0x9000)
        #   child_cap  - 2  the child bank's GSC name-hash modulus (39 sites: mov reg, 0xc7ff / div reg,
        #                   each next to `and reg,1 ; imul reg,reg,child_cap`, which is the bank's base)
        #   entries    - 2  the whole block's walk bound (0x406771)
        #   (entries-2)/6   that same bound through a division: the script-thread dump counts the block six
        #                   entries per step and sizes its record array from that count, then fills it walking
        #                   the block one entry at a time (0x4066ae mov esi, 0x5aab) - rewrite one bound and not
        #                   the other and the fill overruns the array (the 63-bot crash at 0x61C6BF)
        #   0x10000 + parent_cap - 1  the end of the parent-object id range: an object id is 0x10000 + its parent
        #                   index, and the id decoder (0x44a0f0, inlined at 0x44b11f/0x4a0345/0x4bc0ed/0x61cda4/
        #                   0x61d026: cmp reg, 0x19000) sends any id past it to kind 6 - so left stock over a grown
        #                   parent bank every object above index 0x9000 loses its refcount add/release and the
        #                   unlink at 0x61D340 spins on a chain the release never cleaned (63-bot hang, 54 clients)
        def geom_forms(pc, cc, c0, c1, ent):
            return ((pc, "parent_cap", pc), (pc - 1, "parent_last", pc - 1),
                    (0x10000 + pc - 1, "parent_id_end", 0x10000 + pc - 1), (c0, "child0_base", c0),
                    (cc, "child_cap", cc), (cc - 2, "child_span", cc - 2), (c1, "child1_base", c1),
                    (c1 - 1, "child0_last", c1 - 1), (ent, "entries", ent),
                    (ent - 1, "child1_last", ent - 1), (ent - 2, "block_span", ent - 2),
                    ((ent - 2) // 6, "block_walk6", (ent - 2) // 6))

        old_forms = geom_forms(*(num(psec[k]) for k in ("old_parent_cap", "old_child_cap",
                                                        "old_child0_base", "old_child1_base",
                                                        "old_entries")))
        new_forms = geom_forms(*(num(psec[k]) for k in ("parent_cap", "child_cap", "child0_base",
                                                        "child1_base", "entries")))
        stock_consts, new_of = {}, {}
        for (value, kind, mapped), (value2, kind2, mapped2) in zip(old_forms, new_forms):
            want(kind not in new_of and value not in stock_consts,
                 "pool geometry: %s named twice in one geometry set" % kind)
            if value in stock_consts and stock_consts[value] != kind:
                # two spellings of one number (child0_base - 1 == parent_cap): they must mean the same thing
                want(new_of[stock_consts[value]] == mapped2,
                     "pool geometry: %#x is both %s and %s, which map to %#x and %#x"
                     % (value, stock_consts[value], kind, new_of[stock_consts[value]], mapped2))
            stock_consts[value] = kind
            new_of[kind] = mapped2
        for s in psec["address_sites"] + psec["constant_sites"]:
            if "bytes" not in s:
                bad.append("pool site %s carries no instruction bytes - every pool site must, so the tables can "
                           "be checked without the exe" % s.get("operand_va", "?"))
                continue
            raw = bytes.fromhex(s["bytes"])
            le = struct.pack("<I", num(s["old"]))
            at = [i for i in range(len(raw) - 3) if raw[i:i + 4] == le]
            want(len(at) == 1, "pool site %s: %s appears %d times in its own instruction %s"
                 % (s["insn_va"], s["old"], len(at), s["bytes"]))
            want(len(at) == 1 and num(s["operand_va"]) == num(s["insn_va"]) + at[0],
                 "pool site %s: operand %s is not where %s sits in [%s] %s"
                 % (s["insn_va"], s["operand_va"], s["old"], s["bytes"], s.get("insn_text", "")))
        for s in psec["constant_sites"]:
            kind = stock_consts.get(num(s["old"]))
            want(kind is not None, "pool constant site %s: %s is not a stock pool geometry value "
                 "(nor a derived form of one)" % (s["insn_va"], s["old"]))
            want(kind is not None and num(s["new"]) == new_of[kind],
                 "pool constant site %s: %s -> %s, want %s" % (s["insn_va"], s["old"], s["new"],
                                                               "0x%x" % new_of[kind] if kind else "-"))
        # the sampler reads the block address out of the allocator's own instruction: that site must be in the set
        want(any(s["insn_va"] == psec.get("alloc_site") and num(s["old"]) == num(psec["base"]) + 4
                 for s in psec["address_sites"]),
             "pool: no site at the allocator (%s) holding base+4 - the pool sampler cannot find the block" %
             psec.get("alloc_site"))
        by_op = {val(r[0]): r for r in paddr}
        want(len(by_op) == len(paddr), "pool address sites: duplicate operand addresses in the header")
        for s in psec["address_sites"]:
            r = by_op.get(num(s["operand_va"]))
            want(r is not None, "pool address site 0x%x missing" % num(s["operand_va"]))
            if not r:
                continue
            want(val(r[1]) == num(s["old"]), "pool address site 0x%x: old value" % num(s["operand_va"]))
            want(val(r[2]) == num(s["offset"]), "pool address site 0x%x: offset" % num(s["operand_va"]))
            want(num(s["old"]) == num(psec["base"]) + num(s["offset"]),
                 "pool address site 0x%x: old != base + offset" % num(s["operand_va"]))
        want(len({val(r[0]) for r in pconst}) == len(pconst), "pool constant sites: duplicates in the header")
        for s in psec["constant_sites"]:
            r = next((x for x in pconst if val(x[0]) == num(s["operand_va"])), None)
            want(r is not None, "pool constant site 0x%x missing" % num(s["operand_va"]))
            if not r:
                continue
            want((val(r[1]), val(r[2])) == (num(s["old"]), num(s["new"])),
                 "pool constant site 0x%x: value" % num(s["operand_va"]))
        # the geometry itself: parent, then child0, then child1, one contiguous block of 16-byte entries
        pc, c0, cc, c1, ent = (num(psec[k]) for k in ("parent_cap", "child0_base", "child_cap",
                                                      "child1_base", "entries"))
        want(c0 == pc + 1, "pool geometry: child0_base %x != parent_cap %x + 1" % (c0, pc))
        want(c1 == c0 + cc, "pool geometry: child1_base %x != child0_base %x + child_cap %x" % (c1, c0, cc))
        want(ent == c1 + cc, "pool geometry: entries %x != child1_base %x + child_cap %x" % (ent, c1, cc))
        want(pc > num(psec["old_parent_cap"]) and cc > num(psec["old_child_cap"]),
             "pool geometry: the new pools are not bigger than the stock ones - what is this relocation for?")
        want(ent * 0x10 > num(psec["old_entries"]) * 0x10, "pool geometry: the new block is not bigger")
        # every link in a pool entry is 16 bits: the init writes entry+0 = index - the pool's first index (up to
        # cap-1) and the allocator walks the free list as next = base + (index + word)*16. A pool of 0x10000
        # entries or more truncates its own links, and the first script the level compiles fails on it.
        want(pc < 0x10000 and cc < 0x10000,
             "pool geometry: parent_cap %x and child_cap %x must stay under 0x10000 - every pool link is 16 bits"
             % (pc, cc))
        for key, name in (("base", "Pool_StockBase"), ("old_parent_cap", "Pool_OldParentCap"),
                          ("old_child0_base", "Pool_OldChild0Base"), ("old_child_cap", "Pool_OldChildCap"),
                          ("old_child1_base", "Pool_OldChild1Base"), ("old_entries", "Pool_OldEntries"),
                          ("parent_cap", "Pool_ParentCap"), ("child0_base", "Pool_Child0Base"),
                          ("child_cap", "Pool_ChildCap"), ("child1_base", "Pool_Child1Base"),
                          ("entries", "Pool_Entries")):
            want("IW4x32_%s = %s;" % (name, "0x%x" % num(psec[key])) in text, "IW4x32_%s wrong or missing" % name)

    # ---- counts per kind and per role ----
    kinds = [("arrays", arrays, 6), ("cvar domains", cvars, 4), ("size constants", sizes, 4),
             ("code patches", patches, 4), ("hooks", hooks, 3), ("wide", wides, 6)]
    for name, rows, roleidx in kinds:
        got = counts(rows, roleidx)
        exp = {}
        for j in src[{"arrays": "arrays", "cvar domains": "cvar_domains", "size constants": "size_constants",
                      "code patches": "code_patches", "hooks": "hooks", "wide": "wide_patches"}[name]]:
            exp[ROLE[j["role"]]] = exp.get(ROLE[j["role"]], 0) + 1
        want(got == exp, "%s per role: %s != %s" % (name, got, exp))
    got_op = {}
    for r in operands:
        got_op[val(arrays[val(r[4])][6])] = got_op.get(val(arrays[val(r[4])][6]), 0) + 1
    exp_op = {}
    for j in src["arrays"]:
        exp_op[ROLE[j["role"]]] = exp_op.get(ROLE[j["role"]], 0) + j["operands"]
    want(got_op == exp_op, "operands per role: %s != %s" % (got_op, exp_op))
    want(counts(patches, 5) == {0: sum(1 for j in src["code_patches"] if not j.get("dual")),
                                1: sum(1 for j in src["code_patches"] if j.get("dual"))}, "code patches per dual")

    # ---- the constexpr counts must match the tables ----
    pool_kinds = (("PoolAddresses", paddr), ("PoolConstants", pconst)) if psec else ()
    for name, rows in (("Arrays", arrays), ("Operands", operands), ("CvarDomains", cvars),
                       ("SizeConstants", sizes), ("CodePatches", patches), ("Hooks", hooks),
                       ("Wide", wides), ("WideFixups", wfix)) + pool_kinds:
        m = re.search(r"IW4x32_%sCount = (\d+);" % name, text)
        want(m is not None and int(m.group(1)) == len(rows), "IW4x32_%sCount != %d" % (name, len(rows)))
    m = re.search(r"IW4x32_DualCount = (\d+);", text)
    want(m is not None and int(m.group(1)) == sum(1 for j in src["code_patches"] if j.get("dual")), "IW4x32_DualCount")

    # ---- optional: every site against the pristine exe it was read out of (--exe) ----
    if a.exe:
        check_against_exe(src, a.exe, bad)
    if a.pairable_exe:
        check_pairable_exe(src, a.pairable_exe, bad)

    if bad:
        print("check_tables: %d problem(s):" % len(bad))
        for b in bad[:40]:
            print("  " + b)
        return 1
    print("check_tables: ok - %d arrays, %d operands, %d cvar domains, %d size constants, "
          "%d code patches, %d hooks, %d wide regions match engine_patches.json" %
          (len(arrays), len(operands), len(cvars), len(sizes), len(patches), len(hooks), len(wides))
          + (", %d pool addresses, %d pool constants" % (len(paddr), len(pconst)) if psec else ""))
    return 0


def check_against_exe(src, path, bad):
    """re-read the tables from the pristine exe: this is exactly what the component's VerifyEngine does in the
    running game, so a table that does not match the exe fails here instead of refusing to patch at run time."""
    data = open(path, "rb").read()
    base = num(src["image_base"])
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    off = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    secs = []
    for _ in range(nsec):
        vsz, rva, rsz, ro = struct.unpack_from("<IIII", data, off + 8)
        secs.append((base + rva, vsz, ro, rsz))
        off += 40

    def at(va, n):
        for va_lo, vsz, ro, rsz in secs:
            if va_lo <= va < va_lo + vsz and va - va_lo < rsz:
                return data[ro + va - va_lo:ro + va - va_lo + n]
        return None

    def want(cond, msg):
        if not cond:
            bad.append(msg)

    import hashlib
    want(hashlib.md5(data).hexdigest() == src["pristine_md5"],
         "%s: md5 %s, the tables want %s" % (path, hashlib.md5(data).hexdigest(), src["pristine_md5"]))
    for o in src["relocation_operands"]:
        want(at(num(o["operand_va"]), 4) == struct.pack("<I", num(o["old"])),
             "exe: operand 0x%x does not hold %s" % (num(o["operand_va"]), o["old"]))
    for o in src.get("dual_operands", []):
        want(at(num(o["operand_va"]), 4) == struct.pack("<I", num(o["old"])),
             "exe: dual operand 0x%x does not hold %s" % (num(o["operand_va"]), o["old"]))
    for s in src["size_constant_operands"]:
        want(at(num(s["operand_va"]), 4) == struct.pack("<I", num(s["old"])),
             "exe: size constant 0x%x does not hold %s" % (num(s["operand_va"]), s["old"]))
    for group in ("cvar_domains", "code_patches"):
        for p in src[group]:
            want(at(num(p["va"]), len(bytes.fromhex(p["old"]))) == bytes.fromhex(p["old"]),
                 "exe: bytes at 0x%x are not the %s old bytes" % (num(p["va"]), group))
    for h in src["hooks"]:
        want(at(num(h["va"]), len(bytes.fromhex(h["replaced"]))) == bytes.fromhex(h["replaced"]),
             "exe: bytes at 0x%x are not the hook %s bytes being replaced" % (num(h["va"]), h["stub"]))
    # a wide region is judged by the pristine bytes it replaces: the component re-reads exactly these before it
    # writes the redirect, and the stub has to replay them (one instruction in its wide form)
    for w in src.get("wide_patches", []):
        rep = bytes.fromhex(w["replaced"])
        want(at(num(w["va"]), len(rep)) == rep,
             "exe: bytes at 0x%x are not the wide region's %s replaced bytes" % (num(w["va"]), w["va"]))
        for f in w.get("fixups", []):
            want(num(w["back"]) <= num(f["target"]) or num(f["target"]) < num(w["va"]),
                 "exe: wide %s fixup %s aims inside the region it left" % (w["va"], f["target"]))
    psec = src.get("pool")
    if psec:
        for s in psec["address_sites"] + psec["constant_sites"]:
            if "bytes" not in s:
                continue
            want(at(num(s["operand_va"]), 4) == struct.pack("<I", num(s["old"])),
                 "exe: pool site 0x%x does not hold %s" % (num(s["operand_va"]), s["old"]))
            want(at(num(s["insn_va"]), len(bytes.fromhex(s["bytes"]))) == bytes.fromhex(s["bytes"]),
                 "exe: instruction at 0x%x is not [%s]" % (num(s["insn_va"]), s["bytes"]))


def check_pairable_exe(src, path, bad):
    """Re-read the pairing rules (IW4x32::PairArrays / PairPool / PairPrePatchedEngine) from an iw4x.exe that was
    built by applying THIS table set to the file instead of patching it in memory. The component pairs such an exe
    - it cannot patch it again, and refusing it leaves the DLL's Game:: pointers on the stock 18-slot arrays while
    the engine addresses the wide ones - so this file, which already re-reads the tables against the pristine exe,
    re-reads them against the patched one: what the component would print at run time, printed here instead.

    The pool tally is the part the file-patch build is judged on: a bank that moved while the DERIVED forms of the
    same geometry stayed stock is not a bigger pool but a corrupt one (the name-hash bucket is computed for the
    stock bank, the free-block search lands on a live entry, the unlink at 0x437190 follows that variable's own
    bytes), and the block must keep entries - 2 a whole multiple of six or the script-thread dump's record array
    is sized short. Both are measured off the exe's own operands, not off the tables."""
    data = open(path, "rb").read()
    base = num(src["image_base"])
    secs, end = pe_sections(data, base)

    def at(va, n):
        for va_lo, vsz, ro, rsz in secs:
            if va_lo <= va < va_lo + vsz and va - va_lo < rsz:
                return data[ro + va - va_lo:ro + va - va_lo + n]
        return None  # virtual but not in the file: a section the patcher added carries no raw bytes

    def dword(va):
        raw = at(va, 4)
        return None if raw is None else struct.unpack("<I", raw)[0]

    def why(cond, rule, va):
        if not cond:
            bad.append("pair: %s @ %#x" % (rule, va))
            return False
        return True

    # arrays: one base per array, inside this image, not the stock range it replaced; cg_s grew in place
    shift = {(num(o["new"]) - num(o["old"])) & 0xFFFFFFFF for o in src["relocation_operands"] if o.get("fixed")}
    shift = shift.pop() if len(shift) == 1 else None
    bases, operands_stock = {}, 0
    for o in src["relocation_operands"]:
        va, value = num(o["operand_va"]), dword(num(o["operand_va"]))
        if value is None:
            why(False, "operand outside the file", va)
            continue
        if o.get("fixed"):
            if shift is None or value != (num(o["old"]) + shift) & 0xFFFFFFFF:
                why(False, "absolute operand", va)
            continue
        cand = (value - num(o["new_array_offset"])) & 0xFFFFFFFF
        if bases.setdefault(o["array"], cand) != cand:
            why(False, "array operands", va)
        if value == num(o["old"]):
            operands_stock += 1
    for a in src["arrays"]:
        if a["grown_in_place"]:
            continue
        b = bases.get(a["name"], 0)
        if not why(bool(b) and base <= b < end and base <= b + num(a["new_size"]) - 1 < end,
                   "array outside the image", num(a["old_lo"])):
            continue
        why(not (num(a["old_lo"]) <= b < num(a["old_hi"])), "array left at its stock address", num(a["old_lo"]))

    for s in src["size_constant_operands"]:
        why(dword(num(s["operand_va"])) == num(s["new"]), "size constant", num(s["operand_va"]))
    for o in src.get("dual_operands", []):
        b, value = bases.get(o["array"], 0), dword(num(o["operand_va"]))
        why(value in ((b + num(o["ours_offset"])) & 0xFFFFFFFF, (b + num(o["stock_offset"])) & 0xFFFFFFFF),
            "dual operand", num(o["operand_va"]))
    for group in ("cvar_domains", "code_patches"):
        for p in src[group]:
            new = bytes.fromhex(p["new"])
            raw = at(num(p["va"]), len(new))
            if raw != new and not (group == "code_patches" and p.get("dual")):
                why(False, "dvar domain" if group == "cvar_domains" else "code patch", num(p["va"]))
    for h in src["hooks"]:
        va, raw = num(h["va"]), at(num(h["va"]), 5)
        target = 0
        if raw is not None and raw[0] == 0xE9:
            target = (va + 5 + struct.unpack("<i", raw[1:5])[0]) & 0xFFFFFFFF
        why(raw is not None and raw[0] == 0xE9 and base <= target < end, "hook site", va)

    # ---- the pool: geometry READ BACK off the exe, then the rules that block imposed on it ----
    psec = src.get("pool")
    if not psec:
        return
    old_geom = dict((k, num(psec["old_" + k])) for k in ("parent_cap", "child0_base", "child_cap",
                                                         "child1_base", "entries"))
    want_geom = dict((k, num(psec[k])) for k in ("parent_cap", "child0_base", "child_cap",
                                                 "child1_base", "entries"))
    read_parent = read_child = 0
    width_conflict = []
    for s in psec["constant_sites"]:
        va, value = num(s["operand_va"]), dword(num(s["operand_va"]))
        old = num(s["old"])
        if old == old_geom["parent_cap"]:
            if read_parent and value != read_parent:
                width_conflict.append("parent bank width @ %#x" % va)
            read_parent = value
        if old == old_geom["child_cap"]:
            if read_child and value != read_child:
                width_conflict.append("child bank width @ %#x" % va)
            read_child = value
    for msg in width_conflict:
        bad.append("pair: " + msg)
    # the geometry the exe names is the geometry it runs: every other constant is judged against THAT, the way
    # IW4x32::PoolIndexValue does, so an exe whose banks obey the rules but are not the tables' numbers is paired
    # and reported as itself - only a site that contradicts its own block (or never moved) refuses the pairing.
    forms = pool_index_forms(old_geom, read_parent, read_child)
    stock_sites, other_sites, kinds, stock_by_kind = [], [], {}, {}
    first_mismatch = None
    for s in psec["constant_sites"]:
        va, value = num(s["operand_va"]), dword(num(s["operand_va"]))
        old = num(s["old"])
        if value == forms.get(old, old):
            continue
        kinds[s.get("kind", "?")] = kinds.get(s.get("kind", "?"), 0) + 1
        (stock_sites if value == old else other_sites).append(va)
        if value == old:
            stock_by_kind.setdefault(s.get("kind", "?"), []).append(va)
        if first_mismatch is None:
            first_mismatch = ("pool geometry constant left at its stock value" if value == old
                              else "pool geometry constant of another geometry", va)
    print("  pool geometry read from %s: parent %s, child bank %s, %d constant site(s): %d agree with the block "
          "they sit in, %d are still stock, %d name another block%s" %
          (os.path.basename(path), read_parent or "-", read_child or "-", len(psec["constant_sites"]),
           len(psec["constant_sites"]) - len(stock_sites) - len(other_sites), len(stock_sites), len(other_sites),
           "" if not kinds else " (" + ", ".join("%s %d" % kv for kv in sorted(kinds.items())) + ")"))
    # a site that never moved is a site the file pass has to add: name them by kind, by address, so the patcher
    # can diff its own pool site list against this one instead of guessing which forms it folded away.
    for kind in sorted(stock_by_kind):
        vas = stock_by_kind[kind]
        print("  left stock (%s, %d): %s" % (kind, len(vas), ", ".join("%#x" % v for v in vas)))
    why(bool(read_parent) and bool(read_child), "pool bank widths", 0)
    if read_parent and read_child:
        if first_mismatch is not None:  # the site the component would refuse on, in the tables' own order
            bad.append("pair: %s @ %#x" % first_mismatch)
        why(read_parent < 0x10000 and read_child < 0x10000, "pool bank over the 16-bit links", 0)
        ent = read_parent + 1 + 2 * read_child
        if (ent - 2) % 6:
            why(False, "pool block the script-thread dump cannot count", 0)
            # stated where the fault is, because the fix is one entry of bank width: the same child banks pair
            # at a parent cap six apart from the one the exe names.
            fix = [p for p in range(read_parent, min(0x10000, read_parent + 7))
                   if (p + 1 + 2 * read_child - 2) % 6 == 0]
            if fix:
                print("  fix: these child banks (%d x 2) pair at a parent cap of %d, not %d - %d entries, "
                      "entries - 2 = %d = 6 x %d (the tables themselves run %d + 2x%d)" %
                      (read_child, fix[0], read_parent, fix[0] + 1 + 2 * read_child, fix[0] + 2 * read_child - 1,
                       (fix[0] + 2 * read_child - 1) // 6, want_geom["parent_cap"], want_geom["child_cap"]))
        if operands_stock == 0 and (read_parent, read_child) != (want_geom["parent_cap"], want_geom["child_cap"]):
            print("  note: this exe runs parent %d + 2x%d, the tables would allocate parent %d + 2x%d - the "
                  "component pairs it anyway and reports the banks it read"
                  % (read_parent, read_child, want_geom["parent_cap"], want_geom["child_cap"]))
    base_site = 0
    for s in psec["address_sites"]:
        va, value = num(s["operand_va"]), dword(num(s["operand_va"]))
        offset = pool_address_offset(num(s["offset"]), read_parent, read_child, old_geom)
        if value is None or value < offset or (base_site and value - offset != base_site):
            bad.append("pair: pool address site @ %#x" % va)
            continue
        base_site = value - offset
    why(bool(base_site) and base <= base_site < end and base_site != num(psec["base"]), "pool block", 0)
    print("  arrays: %d, %d operand(s) still on their stock address; pool block %s" %
          (len(src["arrays"]), operands_stock, hex(base_site) if base_site else "-"))


def pe_sections(data, base):
    """(one entry per PE section as (va, virtual size, raw offset, raw size), base + SizeOfImage). A file-pass
    build adds sections, so an address is only inside the file if its section carries raw bytes for it."""
    pe = struct.unpack_from("<I", data, 0x3C)[0]
    nsec = struct.unpack_from("<H", data, pe + 6)[0]
    off = pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
    secs = []
    for _ in range(nsec):
        vsz, rva, rsz, ro = struct.unpack_from("<IIII", data, off + 8)
        secs.append((base + rva, vsz, ro, rsz))
        off += 40
    return secs, base + struct.unpack_from("<I", data, pe + 4 + 20 + 0x38)[0]


def pool_index_forms(old_geom, parent_cap, child_cap):
    """Every pool index constant the stock block folds, and what it must hold under the geometry the exe names -
    IW4x32::PoolIndexValue's table, DERIVED forms included (that is what a file pass that names only the seven bank
    immediates forgets, and the free-list unlink fault is what follows)."""
    if not parent_cap or not child_cap:
        return {}
    child0, child1 = parent_cap + 1, parent_cap + 1 + child_cap
    entries, walk = child1 + child_cap, child1 + child_cap - 2
    pc, cc = old_geom["parent_cap"], old_geom["child_cap"]
    return {pc: parent_cap, pc - 1: parent_cap - 1,               # the parent bank's width, its walk bound
            0x10000 + pc - 1: 0x10000 + parent_cap - 1,           # the parent-object id range end
            old_geom["child0_base"]: child0, cc: child_cap, cc - 2: child_cap - 2,  # the bank's hash modulus
            old_geom["child1_base"]: child1, old_geom["child1_base"] - 1: child1 - 1,
            old_geom["entries"] - 1: entries - 1, old_geom["entries"] - 2: walk,
            (old_geom["entries"] - 2) // 6: walk // 6}            # the dump's six-at-a-time count


def pool_address_offset(old_offset, parent_cap, child_cap, old_geom):
    """The offset a pool ADDRESS site carries under the geometry the exe names (IW4x32::PoolAddressOffset): a site
    anchored on one of the header entries keeps its offset, one anchored on a bank's first entry moves with it."""
    entry, field = divmod(old_offset, 16)
    if entry == old_geom["child0_base"]:
        return (parent_cap + 1) * 16 + field
    if entry == old_geom["child1_base"]:
        return (parent_cap + 1 + child_cap) * 16 + field
    return old_offset


def check_bytes(rows, entries, pool, bad, what):
    def want(cond, msg):
        if not cond:
            bad.append(msg)

    for r, j in zip(rows, entries):
        old, new = bytes.fromhex(j["old"]), bytes.fromhex(j["new"])
        ln = val(r[3])
        want(val(r[0]) == num(j["va"]), "%s: address %s != %s" % (what, r[0], j["va"]))
        want(ln == len(old), "%s 0x%x: length %d != %d" % (what, num(j["va"]), ln, len(old)))
        want(pool[val(r[1]):val(r[1]) + ln] == old, "%s 0x%x: old bytes" % (what, num(j["va"])))
        want(pool[val(r[2]):val(r[2]) + ln] == new, "%s 0x%x: new bytes" % (what, num(j["va"])))
        want(val(r[4]) == ROLE[j["role"]], "%s 0x%x: role" % (what, num(j["va"])))


if __name__ == "__main__":
    sys.exit(main())
