#!/usr/bin/env python3
"""
gen_tables.py - engine_patches.json -> src/Components/Modules/IW4x32Tables.hpp

    python3 iw4x32/tools/gen_tables.py [--json FILE] [--out FILE]

engine_patches.json is every change IW4x-32 makes to a pristine r5154 iw4x.exe (image base
0x400000): arrays to enlarge, the operands that address them, byte patches, size constants and
hooks. The component (src/Components/Modules/IW4x32.cpp) applies them to the running exe.

The 'new' values in the JSON are the addresses of the reference build's fixed layout. The
component allocates each array wherever VirtualAlloc gives it, so the header stores the offset
inside the array instead: operand = base(array) + offset. Absolute (fixed) operands address cg_s,
which grew in place - they all shift by one constant (CgTailShift).

The header also carries IW4x32_LayoutHash: a hash of the entries that decide where players and
bodies sit (layout_facts). A client and a server exchange it at connect time (IW4x32.cpp compat) so
two builds refuse each other when their table sets lay the slots out differently.
"""
import argparse
import json
import os

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))          # the worktree root
DEFAULT_JSON = os.path.join(ROOT, "iw4x32", "reference", "engine_patches.json")
DEFAULT_OUT = os.path.join(ROOT, "src", "Components", "Modules", "IW4x32Tables.hpp")

ROLE = {"client": 0, "server": 1}


def num(v):
    """JSON numbers are hex strings; signed ones (sentinel offsets) carry a minus sign."""
    return int(v, 16) if isinstance(v, str) else int(v)


def hx(v):
    return "0x%x" % (v & 0xFFFFFFFF)


def bytehex(s):
    return bytes.fromhex(s)


def pool_rules(poolsec):
    """The geometry rules the exe imposes on the script-variable pool (see the notes in the 'pool' section and
    iw4x32/tools/test_pool_free_list.py). Returns the geometry it checked, and refuses a set that breaks one:
    a header built on a broken geometry compiles, loads, and faults in the allocator's free-list walk later.

        child0_base = parent_cap + 1        index 0 is the header, 1..parent_cap the parent pool
        child1_base = child0_base + child_cap, entries = child1_base + child_cap
        both caps under 0x10000             every link inside an entry is a WORD counting from its bank's
                                            first entry (the bank init at 0x61C0F0 stores index - first, the
                                            free-block search at 0x61C1B0 adds first back and scales by 16)
        (entries - 2) % 6 == 0             the script-thread dump counts the block six entries per step
                                            (0x4066ae mov esi, (entries-2)/6) and sizes its record array from
                                            that count, then walks it again one entry at a time (0x406771
                                            mov [esp + 0x10], entries - 2): only an exact multiple of six lets
                                            one constant be both counts, so the fill cannot pass the array
    """
    g = dict((k, num(poolsec[k])) for k in ("parent_cap", "child0_base", "child_cap", "child1_base",
                                            "entries"))
    bad = []
    if g["child0_base"] != g["parent_cap"] + 1:
        bad.append("child0_base %s is not parent_cap + 1" % hx(g["child0_base"]))
    if g["child1_base"] != g["child0_base"] + g["child_cap"]:
        bad.append("child1_base %s is not child0_base + child_cap" % hx(g["child1_base"]))
    if g["entries"] != g["child1_base"] + g["child_cap"]:
        bad.append("entries %s is not child1_base + child_cap" % hx(g["entries"]))
    for k in ("parent_cap", "child_cap"):
        if g[k] >= 0x10000:
            bad.append("%s %s is not under 0x10000 - the pool's links are WORDs" % (k, hx(g[k])))
    if (g["entries"] - 2) % 6:
        bad.append("entries - 2 is %d, not a whole multiple of six - the dump counts six entries per step "
                   "(0x4066ae) and walks them one by one (0x406771)" % (g["entries"] - 2))
    # A grown pool rewrites the derived geometry forms too - the span the GSC name hash divides by is
    # child_cap - 2 (0x412de7 mov esi, 0xc7ff / div esi feeds the free-block search at 0x61C1B0, next to
    # `and ecx, 1 ; imul ecx, ecx, child_cap`, which builds the very same bank's first index). Leave one of
    # them stock over a grown bank and the bucket is computed for the stock bank: the walk lands on a live
    # entry, reads that variable's own bytes as a link, and follows them out of the block.
    if g["parent_cap"] != num(poolsec["old_parent_cap"]) or g["child_cap"] != num(poolsec["old_child_cap"]):
        olds = set(num(s["old"]) for s in poolsec["constant_sites"])
        derived = {"parent_cap - 1": num(poolsec["old_parent_cap"]) - 1,
                   # the parent-object id range end (0x44a0f0's cmp eax, 0x19000): ids are 0x10000 + index
                   "0x10000 + parent_cap - 1": 0x10000 + num(poolsec["old_parent_cap"]) - 1,
                   "child_cap - 2": num(poolsec["old_child_cap"]) - 2,
                   "entries - 2": num(poolsec["old_entries"]) - 2,
                   "(entries - 2) / 6": (num(poolsec["old_entries"]) - 2) // 6}
        for name, value in sorted(derived.items()):
            if value not in olds:
                bad.append("no constant site names the derived form %s (%s) - a grown bank with that span "
                           "stock hashes chains into entries it does not own" % (name, hx(value)))
        # ... and every site that IS in the set must actually move: a site whose new value equals its old one is a
        # geometry constant the pass would leave at the stock number while the banks around it grow, which is the
        # half-patch that faults in the free-list unlink (0x437190) rather than a smaller pool. iw4x32/tools/
        # check_pool_ceiling.py re-reads the same rule off the committed json.
        for s in poolsec["constant_sites"]:
            if num(s["old"]) == num(s["new"]):
                bad.append("constant site %s left at its stock value %s while the banks grow"
                           % (hx(num(s["operand_va"])), hx(num(s["old"]))))
    if bad:
        raise SystemExit("gen_tables: pool geometry breaks the engine's own rules:\n  " + "\n  ".join(bad))
    return g


def parse(src):
    """engine_patches.json -> the entries the header and the layout hash are built from"""
    base = num(src["image_base"])
    arrays = src["arrays"]
    by_name = {arr["name"]: i for i, arr in enumerate(arrays)}

    # ---- operands: keep the offset inside the new array, not the reference build's address ----
    operands = []
    for o in src["relocation_operands"]:
        fixed = bool(o.get("fixed"))
        if fixed:
            offset = num(o["new"]) - num(o["old"])
        else:
            offset = num(o["new_array_offset"])
        operands.append(dict(insn=num(o["insn_va"]), operand=num(o["operand_va"]),
                             old=num(o["old"]), offset=offset, array=by_name[o["array"]],
                             fixed=fixed))
    operands.sort(key=lambda o: (o["array"], o["operand"]))

    # ---- dual operands: an address the layout switch rewrites (array base + one offset per layout) ----
    duals = sorted((dict(insn=num(o["insn_va"]), operand=num(o["operand_va"]), old=num(o["old"]),
                         ours=num(o["ours_offset"]), stock=num(o["stock_offset"]), array=by_name[o["array"]])
                    for o in src.get("dual_operands", [])), key=lambda o: o["operand"])

    # ---- the reference build's static layout: where a binary-patched iw4x.exe puts each array ----
    # patch_engine applies the same json to the pristine exe as a file pass and puts the enlarged arrays in a
    # zero-filled section, so every operand of one array carries (that array's base there + its offset). One
    # number per array: IW4x32_Arrays[].refBase, which IW4x32::PairPrePatchedEngine reads an already-patched
    # exe back against. It says where a PATCHER put an array, not where a player sits, so it is deliberately
    # not a layout fact - the layout hash must not move over it.
    refbase = {}
    for o in src["relocation_operands"]:
        if o.get("fixed"):
            continue  # cg_s grew in place: no base to read back
        b = (num(o["new"]) - num(o["new_array_offset"])) & 0xFFFFFFFF
        if refbase.setdefault(o["array"], b) != b:
            raise SystemExit("array %s: its operands do not share one reference base (%s vs %s)" %
                             (o["array"], hx(refbase[o["array"]]), hx(b)))
    for arr in arrays:
        arr["ref_base"] = refbase.get(arr["name"], 0)

    # every array's operands go in one block so the component can walk them per array
    first = {}
    for i, o in enumerate(operands):
        first.setdefault(o["array"], i)

    # ---- byte patches (code patches + cvar domains + the bytes a hook overwrites) ----
    pool = bytearray()

    def pool_add(data):
        at = len(pool)
        pool.extend(data)
        return at

    cvars = []
    for c in src["cvar_domains"]:
        old, new = bytehex(c["old"]), bytehex(c["new"])
        assert len(old) == len(new)
        cvars.append(dict(va=num(c["va"]), old=pool_add(old), new=pool_add(new), len=len(old),
                          role=ROLE[c["role"]]))

    patches = []
    for p in src["code_patches"]:
        old, new = bytehex(p["old"]), bytehex(p["new"])
        assert len(old) == len(new) and old != new
        patches.append(dict(va=num(p["va"]), old=pool_add(old), new=pool_add(new), len=len(old),
                            role=ROLE[p["role"]], dual=bool(p.get("dual"))))

    hooks = []
    for h in src["hooks"]:
        rep = bytehex(h["replaced"])
        hooks.append(dict(va=num(h["va"]), rep=pool_add(rep), len=len(rep),
                          role=ROLE[h["role"]], stub=h["stub"], what=h["what"]))

    # ---- wide patches: past 127 players a per-player count no longer fits a sign-extended imm8/disp8, so the
    # instruction has to grow: a 5-byte jmp at the region start, the region replayed in its wide form in a stub the
    # component writes into executable memory it allocates, then a jmp back. The generator works the regions out
    # on the pristine exe; gen_tables.py re-checks here that they are whole, disjoint, and touch nothing another
    # pass writes (an in-place patch inside a region would be replayed from the pristine bytes and lost).
    wide_fixups, wides = [], []
    for w in src.get("wide_patches", []):
        rep, stub = bytehex(w["replaced"]), bytehex(w["stub"])
        va, back = num(w["va"]), num(w["back"])
        if len(rep) < 5:
            raise SystemExit("wide %s: %d replaced bytes - less than the 5-byte jmp that redirects it" %
                             (w["va"], len(rep)))
        if back != va + len(rep):
            raise SystemExit("wide %s: back %s is not the end of the %d-byte region" % (w["va"], w["back"],
                                                                                    len(rep)))
        if stub == rep:
            raise SystemExit("wide %s: its stub replays the pristine bytes - nothing went wide" % w["va"])
        fx_first = len(wide_fixups)
        for f in w.get("fixups", []):
            if f["at"] + 4 > len(stub) or f["past"] > len(stub) or f["past"] < f["at"] + 4:
                raise SystemExit("wide %s: fixup at %d..%d outside its %d-byte stub" %
                                 (w["va"], f["at"], f["past"], len(stub)))
            # the field is zero for a branch that grew out of rel8, or the pristine rel32 for one that already
            # was rel32; the installer re-bases it to the target from wherever the stub lands
            wide_fixups.append(dict(field=f["at"], past=f["past"], target=num(f["target"])))
        wides.append(dict(va=va, rep=pool_add(rep), replen=len(rep), stub=pool_add(stub), stublen=len(stub),
                          back=back, role=ROLE[w["role"]], dual=bool(w.get("dual")),
                          fixup_first=fx_first, fixup_count=len(wide_fixups) - fx_first))

    # every byte this build writes in place must belong to exactly one pass
    busy = [(x["va"], x["len"], "code patch") for x in patches]
    busy += [(x["va"], x["len"], "cvar domain") for x in cvars]
    busy += [(x["va"], x["len"], "hook") for x in hooks]
    busy += [(x["va"], x["replen"], "wide region") for x in wides]
    busy.sort()
    for (a, la, ka), (b, lb, kb) in zip(busy, busy[1:]):
        if a != b and a + la > b:
            raise SystemExit("%s %s overlaps the %s at %s" % (ka, hx(a), kb, hx(b)))

    # ---- size constants: 4-byte operands, from the operand table (it knows the operand VA) ----
    what = {(num(s["va"]), num(s["old"])): s for s in src["size_constants"]}
    sizes = []
    for o in src["size_constant_operands"]:
        key = (num(o["insn_va"]), num(o["old"]))
        s = what.pop(key, None) or what[(num(o["operand_va"]), num(o["old"]))]
        sizes.append(dict(insn=num(o["insn_va"]), operand=num(o["operand_va"]),
                          old=num(o["old"]), new=num(o["new"]), role=ROLE[s["role"]]))
    assert not what, "size_constants without an operand entry: %r" % (what,)

    # ---- cg_tail grows inside cg_s: every absolute operand shifts by one constant ----
    shifts = {o["offset"] for o in operands if o["fixed"]}
    assert len(shifts) == 1, "fixed operands do not share one shift: %r" % (shifts,)
    shift = shifts.pop()

    dual = sum(1 for p in patches if p["dual"])

    # ---- the script-variable pool: one relocated block, addressed by absolute address and by pool index ----
    poolsec = src.get("pool")
    pool_addr, pool_const = [], []
    if poolsec:
        pool_rules(poolsec)
        for s in poolsec["address_sites"]:
            pool_addr.append(dict(operand=num(s["operand_va"]), old=num(s["old"]), offset=num(s["offset"])))
        for s in poolsec["constant_sites"]:
            pool_const.append(dict(operand=num(s["operand_va"]), old=num(s["old"]), new=num(s["new"])))
        pool_addr.sort(key=lambda x: x["operand"])
        pool_const.sort(key=lambda x: x["operand"])

    return dict(base=base, arrays=arrays, by_name=by_name, operands=operands, duals=duals, first=first,
                bytes=pool, cvars=cvars, patches=patches, hooks=hooks, wides=wides, wide_fixups=wide_fixups,
                sizes=sizes, shift=shift, dual=dual, poolsec=poolsec, pool_addr=pool_addr, pool_const=pool_const)


def layout_facts(src, t):
    """IW4x-32: the entries that decide where players and bodies sit in memory.

    A connect only works when both sides lay the slots out the same way. The slot count is not enough:
    the cg_s growth (post_cg_globals moved out of the way), the cg_tail shift, the compass/score/voice
    array sizes, the per-layout (dual) operands and the entity-layout byte patches all come out of the
    table set, so two builds with an equal player count and a different set are still incompatible.
    The layout hash is FNV-1a over these lines; hook VAs and the script-variable pool are left out -
    they do not move a player's or a body's place. Order is the json order, so the same json always
    hashes the same.
    """
    facts = ["players %d" % src.get("players", 32), "cg_tail_shift %s" % hx(t["shift"])]
    for a in t["arrays"]:
        facts.append("array %s %s..%s size %s role %s%s" %
                     (a["name"], hx(num(a["old_lo"])), hx(num(a["old_hi"])), hx(num(a["new_size"])), a["role"],
                      " grown" if a["grown_in_place"] else ""))
    for d in t["duals"]:
        facts.append("dual_operand %s ours %s stock %s" % (hx(d["operand"]), hx(d["ours"]), hx(d["stock"])))
    for s in t["sizes"]:
        facts.append("size %s %s->%s" % (hx(s["operand"]), hx(s["old"]), hx(s["new"])))
    for c in t["cvars"]:
        facts.append("domain %s %s->%s" %
                     (hx(c["va"]), t["bytes"][c["old"]:c["old"] + c["len"]].hex(),
                      t["bytes"][c["new"]:c["new"] + c["len"]].hex()))
    for p in t["patches"]:
        if p["dual"]:
            facts.append("dual_patch %s %s->%s" %
                         (hx(p["va"]), t["bytes"][p["old"]:p["old"] + p["len"]].hex(),
                          t["bytes"][p["new"]:p["new"] + p["len"]].hex()))
    # a wide region IS a player-count bound: the same site reads a different limit in another table set, so a
    # build that laid the slots out for 128 and one that grew the instructions for 96 must not trade snapshots.
    for w in t["wides"]:
        facts.append("wide %s %s..%s stub %s back %s" %
                     (hx(w["va"]), t["bytes"][w["rep"]:w["rep"] + w["replen"]].hex(), hx(w["back"]),
                      t["bytes"][w["stub"]:w["stub"] + w["stublen"]].hex(), hx(w["back"])))
    return facts


def layout_hash(src, t):
    h = 0x811C9DC5
    for ch in ("\n".join(layout_facts(src, t)) + "\n").encode():
        h = ((h ^ ch) * 0x01000193) & 0xFFFFFFFF
    return h


def emit_bytes(out, name, data):
    out.append("static const unsigned char %s[%d] = {" % (name, len(data)))
    for i in range(0, len(data), 24):
        out.append("  " + ",".join("0x%02x" % b for b in data[i:i + 24]) +
                   ("," if i + 24 < len(data) else ""))
    out.append("};")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--json", default=DEFAULT_JSON)
    ap.add_argument("--out", default=DEFAULT_OUT)
    a = ap.parse_args()

    src = json.load(open(a.json))
    t = parse(src)
    base, arrays, by_name = t["base"], t["arrays"], t["by_name"]
    operands, duals, first = t["operands"], t["duals"], t["first"]
    pool, cvars, patches, hooks, sizes = t["bytes"], t["cvars"], t["patches"], t["hooks"], t["sizes"]
    wides, wide_fixups = t["wides"], t["wide_fixups"]
    shift, dual = t["shift"], t["dual"]
    poolsec, pool_addr, pool_const = t["poolsec"], t["pool_addr"], t["pool_const"]
    lhash = layout_hash(src, t)

    o = []
    o.append("/* generated by iw4x32/tools/gen_tables.py from iw4x32/reference/engine_patches.json - do not edit */")
    o.append("/* %s: %d players, %d arrays, %d operands (+%d dual), %d cvar domains, %d size constants, %d code patches (%d dual), %d hooks%s%s */" %
             (src["file"], src.get("players", 32), len(arrays), len(operands), len(duals), len(cvars), len(sizes), len(patches), dual, len(hooks),
              ", %d wide regions (%d wide fixups)" % (len(wides), len(wide_fixups)) if wides else "",
              ", %d pool addresses, %d pool constants" % (len(pool_addr), len(pool_const)) if poolsec else ""))
    o.append("#pragma once")
    o.append("")
    o.append("namespace Components")
    o.append("{")
    o.append("  // the pristine engine these tables were built for - the component refuses to patch anything else")
    o.append('  inline constexpr const char* IW4x32_ExeMd5 = "%s";' % src["pristine_md5"])
    o.append("  inline constexpr unsigned int IW4x32_ImageBase = %s;" % hx(base))
    o.append("  inline constexpr unsigned int IW4x32_Players = %d;  // the slot count these tables lay the engine out for" % src.get("players", 32))
    o.append("  inline constexpr unsigned int IW4x32_CgTailShift = %s;  // cg_s grew: absolute cg_tail operands" % hx(shift))
    o.append("  inline constexpr unsigned int IW4x32_LayoutHash = %s;  // what these tables lay the slots out to be - a client and a server refuse each other over a different hash (gen_tables.py layout_facts)" % hx(lhash))
    o.append("")
    o.append("  enum IW4x32Role")
    o.append("  {")
    o.append("    IW4X32_CLIENT = 0,   // needed by players")
    o.append("    IW4X32_SERVER = 1,   // only to host more than 18 slots")
    o.append("  };")
    o.append("")
    o.append("  struct IW4x32Array")
    o.append("  {")
    o.append("    const char* name;")
    o.append("    unsigned int oldLo, oldHi;      // the stock array in the exe image")
    o.append("    unsigned int newSize;           // allocate this many zeroed bytes")
    o.append("    unsigned int operandFirst, operandCount;")
    o.append("    unsigned char role, grownInPlace;")
    o.append("    unsigned int refBase;           // the array base of the reference (binary-patched) layout, 0 = grew in place")
    o.append("  };")
    o.append("")
    o.append("  struct IW4x32Operand")
    o.append("  {")
    o.append("    unsigned int insnVa, operandVa;")
    o.append("    unsigned int old;               // the value the stock exe holds there")
    o.append("    unsigned int offset;            // new value = array base + offset")
    o.append("    unsigned short array;           // index into IW4x32_Arrays")
    o.append("    unsigned char fixed;            // absolute: cg_s grew in place, new = old + CgTailShift")
    o.append("  };")
    o.append("")
    o.append("  // an operand inside a moved array whose value depends on the server's player/body layout: the")
    o.append("  // layout switch writes array base + oursOffset (our layout) or base + stockOffset (stock 18-slot)")
    o.append("  struct IW4x32DualOperand")
    o.append("  {")
    o.append("    unsigned int insnVa, operandVa;")
    o.append("    unsigned int old;               // the value the stock exe holds there")
    o.append("    unsigned int oursOffset, stockOffset;")
    o.append("    unsigned short array;           // index into IW4x32_Arrays")
    o.append("  };")
    o.append("")
    o.append("  struct IW4x32BytePatch")
    o.append("  {")
    o.append("    unsigned int va;")
    o.append("    unsigned int oldFirst, newFirst;    // index into IW4x32_Bytes")
    o.append("    unsigned char len, role, dual;")
    o.append("  };")
    o.append("")
    o.append("  struct IW4x32SizeConstant")
    o.append("  {")
    o.append("    unsigned int insnVa, operandVa;")
    o.append("    unsigned int oldValue, newValue;")
    o.append("    unsigned char role;")
    o.append("  };")
    o.append("")
    o.append("  struct IW4x32Hook")
    o.append("  {")
    o.append("    unsigned int va;")
    o.append("    unsigned int replacedFirst;     // index into IW4x32_Bytes: the bytes the jmp overwrites")
    o.append("    unsigned char replacedLen, role;")
    o.append("    const char* stub;               // IW4x32::HookStub name")
    o.append("  };")
    o.append("")
    o.append("  // IW4x-32: past 127 players a per-player count no longer fits a sign-extended imm8/disp8, so the")
    o.append("  // instruction that carries it has to grow: the component writes a 5-byte jmp at `va`, its copy of")
    o.append("  // the region's `stub` bytes (the whole region replayed, the marked instruction in its imm32/disp32")
    o.append("  // form) into one executable block it allocates, and a jmp back to `backVa`. `replacedFirst")
    o.append("  // /replacedLen` are the pristine region bytes - verified before anything is written, and written")
    o.append("  // back on a stock 18-slot server when `dual`. A rel32 branch the region carries is re-based at")
    o.append("  // install time from IW4x32_WideFixups (the rel32 field and the end of its instruction as offsets")
    o.append("  // into the stub, and the address it must reach). gen_tables.py refuses regions that overlap each")
    o.append("  // other or any other in-place patch.")
    o.append("  struct IW4x32Wide")
    o.append("  {")
    o.append("    unsigned int va;")
    o.append("    unsigned int replacedFirst, stubFirst, backVa;")
    o.append("    unsigned char replacedLen, stubLen, role, dual;")
    o.append("    unsigned int fixupFirst, fixupCount;   // index into IW4x32_WideFixups")
    o.append("  };")
    o.append("")
    o.append("  struct IW4x32WideFixup")
    o.append("  {")
    o.append("    unsigned int field;   // the rel32 inside the stub: its offset")
    o.append("    unsigned int past;    // just past that branch (the address its rel32 counts from)")
    o.append("    unsigned int target;  // the address the branch must reach")
    o.append("  };")
    o.append("")
    if poolsec:
        o.append("  // IW4x-32: the GSC script-variable pool, relocated and grown (see engine_patches.json 'pool')")
        o.append("  struct IW4x32PoolAddress")
        o.append("  {")
        o.append("    unsigned int operandVa;     // the instruction operand holding a pool address")
        o.append("    unsigned int old;           // the value the stock exe holds there")
        o.append("    unsigned int offset;        // new value = pool base + offset")
        o.append("  };")
        o.append("")
        o.append("  struct IW4x32PoolConstant")
        o.append("  {")
        o.append("    unsigned int operandVa;     // the instruction operand holding a pool INDEX constant")
        o.append("    unsigned int oldValue;      // the stock geometry value")
        o.append("    unsigned int newValue;      // the grown geometry value")
        o.append("  };")
        o.append("")

    for name, count in (("Arrays", len(arrays)), ("Operands", len(operands)), ("CvarDomains", len(cvars)),
                        ("SizeConstants", len(sizes)), ("CodePatches", len(patches)), ("Hooks", len(hooks)),
                        ("Wide", len(wides)), ("WideFixups", len(wide_fixups)),
                        ("PoolAddresses", len(pool_addr)), ("PoolConstants", len(pool_const)),
                        ("DualOperands", len(duals))):
        o.append("  inline constexpr unsigned int IW4x32_%sCount = %d;" % (name, count))
    o.append("  inline constexpr unsigned int IW4x32_DualCount = %d;" % dual)
    o.append("")
    o.append("  static const IW4x32Array IW4x32_Arrays[] = {")
    for i, arr in enumerate(arrays):
        n = len([x for x in operands if x["array"] == i])
        o.append("    {%s,%s,%s,%s,%d,%d,%d,%d,%s}," %
                 (json.dumps(arr["name"]), hx(num(arr["old_lo"])), hx(num(arr["old_hi"])), hx(num(arr["new_size"])),
                  first.get(i, len(operands)), n, ROLE[arr["role"]], 1 if arr["grown_in_place"] else 0,
                  hx(arr.get("ref_base", 0))))
    o.append("  };")
    o.append("")
    o.append("  static const IW4x32Operand IW4x32_Operands[] = {")
    for x in operands:
        o.append("    {%s,%s,%s,%s,%d,%d}," %
                 (hx(x["insn"]), hx(x["operand"]), hx(x["old"]), hx(x["offset"]), x["array"], 1 if x["fixed"] else 0))
    o.append("  };")
    o.append("")
    if duals:
        o.append("  static const IW4x32DualOperand IW4x32_DualOperands[] = {")
        for x in duals:
            o.append("    {%s,%s,%s,%s,%s,%d}," % (hx(x["insn"]), hx(x["operand"]), hx(x["old"]), hx(x["ours"]),
                                                  hx(x["stock"]), x["array"]))
        o.append("  };")
    else:  # no zero-length arrays in C++: the component walks IW4x32_DualOperandsCount entries
        o.append("  static const IW4x32DualOperand* const IW4x32_DualOperands = nullptr;")
    o.append("")
    emit_bytes(o, "IW4x32_Bytes", bytes(pool))
    o.append("")
    if cvars:
        o.append("  static const IW4x32BytePatch IW4x32_CvarDomains[] = {")
        for x in cvars:
            o.append("    {%s,%d,%d,%d,%d,0}," % (hx(x["va"]), x["old"], x["new"], x["len"], x["role"]))
        o.append("  };")
    else:  # past 127 players the dvar-domain pushes go wide too: no zero-length arrays in C++
        o.append("  static const IW4x32BytePatch* const IW4x32_CvarDomains = nullptr;")
    o.append("")
    o.append("  static const IW4x32SizeConstant IW4x32_SizeConstants[] = {")
    for x in sizes:
        o.append("    {%s,%s,%s,%s,%d}," % (hx(x["insn"]), hx(x["operand"]), hx(x["old"]), hx(x["new"]), x["role"]))
    o.append("  };")
    o.append("")
    o.append("  static const IW4x32BytePatch IW4x32_CodePatches[] = {")
    for x in patches:
        o.append("    {%s,%d,%d,%d,%d,%d}," % (hx(x["va"]), x["old"], x["new"], x["len"], x["role"], 1 if x["dual"] else 0))
    o.append("  };")
    o.append("")
    o.append("  static const IW4x32Hook IW4x32_Hooks[] = {")
    for x in hooks:
        o.append("    {%s,%d,%d,%d,%s}," % (hx(x["va"]), x["rep"], x["len"], x["role"], json.dumps(x["stub"])))
    o.append("  };")
    o.append("")
    if wides:  # no zero-length arrays in C++: the component walks IW4x32_WideCount entries
        o.append("  static const IW4x32Wide IW4x32_Wide[] = {")
        for x in wides:
            o.append("    {%s,%d,%d,%s,%d,%d,%d,%d,%d,%d}," %
                     (hx(x["va"]), x["rep"], x["stub"], hx(x["back"]), x["replen"], x["stublen"], x["role"],
                      1 if x["dual"] else 0, x["fixup_first"], x["fixup_count"]))
        o.append("  };")
        o.append("")
        o.append("  static const IW4x32WideFixup IW4x32_WideFixups[] = {")
        for x in wide_fixups:
            o.append("    {%d,%d,%s}," % (x["field"], x["past"], hx(x["target"])))
        o.append("  };")
    else:
        o.append("  static const IW4x32Wide* const IW4x32_Wide = nullptr;")
        o.append("  static const IW4x32WideFixup* const IW4x32_WideFixups = nullptr;")
    o.append("")
    if poolsec:
        o.append("  // the stock block these sites were found in, and the geometry to run instead. The pool is one")
        o.append("  // contiguous array of 16-byte entries: index 0 is the header, 1..ParentCap the parent pool,")
        o.append("  // Child0Base.. child pool 0, Child1Base.. child pool 1.")
        for key, name in (("base", "Pool_StockBase"), ("old_parent_cap", "Pool_OldParentCap"),
                          ("old_child0_base", "Pool_OldChild0Base"), ("old_child_cap", "Pool_OldChildCap"),
                          ("old_child1_base", "Pool_OldChild1Base"), ("old_entries", "Pool_OldEntries"),
                          ("parent_cap", "Pool_ParentCap"), ("child0_base", "Pool_Child0Base"),
                          ("child_cap", "Pool_ChildCap"), ("child1_base", "Pool_Child1Base"),
                          ("entries", "Pool_Entries")):
            o.append("  inline constexpr unsigned int IW4x32_%s = %s;" % (name, hx(num(poolsec[key]))))
        o.append('  inline constexpr unsigned int IW4x32_Pool_EntrySize = 0x10;')
        o.append("")
        o.append("  static const IW4x32PoolAddress IW4x32_PoolAddresses[] = {")
        for x in pool_addr:
            o.append("    {%s,%s,%s}," % (hx(x["operand"]), hx(x["old"]), hx(x["offset"])))
        o.append("  };")
        o.append("")
        o.append("  static const IW4x32PoolConstant IW4x32_PoolConstants[] = {")
        for x in pool_const:
            o.append("    {%s,%s,%s}," % (hx(x["operand"]), hx(x["old"]), hx(x["new"])))
        o.append("  };")
    o.append("}")
    o.append("")

    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", newline="\n") as f:
        f.write("\n".join(o))
    print("wrote %s: %d arrays, %d operands, %d cvar domains, %d size constants, "
          "%d code patches (%d dual), %d hooks, %d wide regions, %d bytes, layout hash %s" %
          (a.out, len(arrays), len(operands), len(cvars), len(sizes), len(patches), dual, len(hooks), len(wides),
           len(pool), hx(lhash)))
    if poolsec:
        print("  pool: %d address sites, %d constant sites - parent %d entries, child %d entries x2"
              % (len(pool_addr), len(pool_const), num(poolsec["parent_cap"]), num(poolsec["child_cap"])))


if __name__ == "__main__":
    main()
