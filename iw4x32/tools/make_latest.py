#!/usr/bin/env python3
"""make_latest.py - write the IW4x-32 player kit's hash files: latest.json (repo root) and SHA256SUMS.txt (kit).

    python3 iw4x32/tools/make_latest.py [--dll PATH] [--version v2.6-r5550] [--iw4x r5550] [--kit DIR] [--out FILE]

  --dll PATH   copy a built x64 Release iw4x.dll into <kit>/files/iw4x.dll before hashing (what the release
               workflow does; without it the kit's committed DLL is used as it is)
  --version    the release version: latest.json's "version", the tag in base_url and README.txt line 1
  --iw4x       the official IW4x release this kit is made for (and with it IW4x's pinned x64 iw4x.exe)

x64 only (owner 2026-12-20). What it writes:
  - the X64_EXE_SHA / OFFICIAL_VER constants in the launchers (files/iw4x32.ps1, files/iw4x32.py) are set to
    the Steam x64 build and the official IW4x release the kit is made for;
  - <kit>/files/SHA256SUMS.txt: "sha256  path" for every kit file (CRLF, plain sha256sum format, for players);
  - latest.json at the repo root: what the installed players' auto-update reads (see iw4x32_update.py/.ps1) -
    version, the official block naming IW4x's pinned x64 iw4x.exe (the manifest names no 32-bit files),
    base_url (the tag's copy of the kit on GitHub raw) and the SHA-256 of every kit file. "legacy" names the
    v2.0 compatibility shims (top-level iw4x32_update.ps1/.py): they are listed so that a v2.0 updater fetches
    them, the zip leaves them out and v2.1+ launchers skip them. "issued"/"expires" (IW4x-32, security review
    M3): the UTC moment the release was cut and 45 days after it - a launcher refuses a manifest whose expires
    has passed, and never installs a manifest issued before what it installed last (the launchers' replay floor).
Bytes are hashed exactly as they sit in the tree: GitHub raw serves them unchanged (see the -text rule for the
kit in .gitattributes), and the updater compares those bytes' SHA-256 with what is written here."""
import argparse, hashlib, json, os, re, shutil, sys
from datetime import datetime, timedelta, timezone
import next_version                                   # the version format: iw4x32/tools/next_version.py

REPO = "shaunypnz/iw4x-32"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# IW4x's own x64 iw4x.exe (iw4x-rawfiles, put in the game folder by the official launcher) per IW4x release - the
# image every engine address in our DLL is for. A new one: add its SHA-256 here (and re-derive
# iw4x32/reference/x64_engine_tables.json for it); the launchers refuse any other iw4x.exe.
OFFICIAL_BY_IW4X = {
    "r5550": {"iw4x.exe": "76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde"},
    "r5562": {"iw4x.exe": "76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde"},
}
# Steam's own iw4mp.exe (app 10190, build 25374019, October 2026). Nothing of ours loads into it and today's launchers
# never look at it, but v2.57 - v2.60 compare the game folder's iw4mp.exe with official["iw4mp.exe"] BEFORE they update
# themselves, with a hash no Steam install has. Naming Steam's real one here is what lets those installs update.
STEAM_IW4MP = "926f8a47959f2b24420898d07f599883e0866050d42d5289f94eef546a4a3492"
# the constants as the launchers write them:  $X64_EXE_SHA = '...'  (ps1)  /  X64_EXE_SHA = "..."  (py)
OFFICIAL_CONST = {"X64_EXE_SHA": re.compile(r"^(\$?X64_EXE_SHA = [\"'])[0-9A-Za-z_]*", re.M),
                  "VER": re.compile(r"^(\$?OFFICIAL_VER = [\"'])[0-9A-Za-z_]*", re.M)}
SUMS = "files/SHA256SUMS.txt"
LEGACY = ["iw4x32_update.ps1", "iw4x32_update.py"]   # v2.0 shims: in the manifest, not in the zip
# the 32-bit launchers (v2.56 and older) skip "legacy" files: they would put this x64 dll next to the 32-bit iw4x.exe
# and start that. They update everything else, play once more, and the new launcher fetches the dll at the next start
# (finish_x64_update in iw4x32.py / Finish-X64Update in iw4x32.ps1, which never skip it).
KEEP_FROM_X86 = ["files/iw4x.dll"]


def sha(b):
    return hashlib.sha256(b).hexdigest()


JUNK = re.compile(r"(^|/)(__pycache__|\.git|\.DS_Store|Thumbs\.db)|\.pyc$|~$")


def kit_files(kit):
    """every kit file, path relative to the kit, SHA256SUMS.txt itself excluded (it lists the others).
    Build/editor leftovers (__pycache__, .pyc, dotfiles, backup tildes) are never kit files: players
    download everything listed, so a stray .pyc in the kit folder must not end up in the manifest."""
    out = []
    for d, sub, names in os.walk(kit):
        sub[:] = sorted(dn for dn in sub if not JUNK.search(dn))
        for n in sorted(names):
            p = os.path.relpath(os.path.join(d, n), kit).replace(os.sep, "/")
            if p != SUMS and not JUNK.search(p):
                out.append(p)
    return sorted(out)


def sync_official(kit, iw4x, off):
    """set X64_EXE_SHA= / OFFICIAL_VER= in the launchers to the Steam x64 build and IW4x release the kit is for"""
    done = []
    want = {"X64_EXE_SHA": off["iw4x.exe"], "VER": iw4x}
    for p in kit_files(kit):
        if not p.endswith((".ps1", ".py")):
            continue
        text = open(os.path.join(kit, p), "rb").read().decode("utf-8")
        new = text
        for k, rx in OFFICIAL_CONST.items():
            new = rx.sub(lambda m, v=want[k]: m.group(1) + v, new)
        if new != text:
            open(os.path.join(kit, p), "wb").write(new.encode("utf-8"))
            done.append(p)
    return done


def main():
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("--dll", help="built x64 Release iw4x.dll to copy into the kit first")
    ap.add_argument("--version", default="v2.0")
    ap.add_argument("--iw4x", default="r5550", choices=sorted(OFFICIAL_BY_IW4X))
    ap.add_argument("--kit", default=os.path.join(ROOT, "iw4x32", "release"))
    ap.add_argument("--out", default=os.path.join(ROOT, "latest.json"))
    a = ap.parse_args()

    try:
        next_version.check(a.version, a.iw4x)               # v2.N-rNNNN, its rNNNN = --iw4x
    except ValueError as e:
        sys.exit(f"make_latest: {e}")
    if a.dll:
        dst = os.path.join(a.kit, "files", "iw4x.dll")
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copy2(a.dll, dst)
        os.chmod(dst, 0o644)
        print(f"make_latest: {a.dll} -> {os.path.relpath(dst, ROOT)}")
    dll = os.path.join(a.kit, "files", "iw4x.dll")
    if not os.path.isfile(dll):
        sys.exit(f"make_latest: {dll} is missing - build x64 Release and pass --dll, or copy the DLL in by hand")

    OFFICIAL = OFFICIAL_BY_IW4X[a.iw4x]
    for p in sync_official(a.kit, a.iw4x, OFFICIAL):
        print(f"make_latest: official IW4x {a.iw4x} hashes set in {p}")
    digest = sha(open(dll, "rb").read())
    mach = None
    with open(dll, "rb") as f:
        head = f.read(0x40)
        if len(head) >= 0x40 and head[:2] == b"MZ":
            f.seek(int.from_bytes(head[0x3c:0x40], "little"))
            pe = f.read(6)
            if len(pe) == 6 and pe[:4] == b"PE\0\0":
                mach = int.from_bytes(pe[4:6], "little")
    if mach != 0x8664:
        sys.exit(f"make_latest: {dll} is not an x64 PE (machine {mach or 'not a PE'}) - the kit ships the x64 iw4x.dll only")

    files = {p: sha(open(os.path.join(a.kit, p), "rb").read()) for p in kit_files(a.kit)}
    sums = os.path.join(a.kit, *SUMS.split("/"))
    with open(sums, "wb") as f:
        for p, h in files.items():
            if p not in LEGACY:
                f.write(f"{h}  {p}\r\n".encode())
    files[SUMS] = sha(open(sums, "rb").read())

    manifest = {"version": a.version, "iw4x": a.iw4x, "official": dict(OFFICIAL, **{"iw4mp.exe": STEAM_IW4MP}),
                "base_url": f"https://raw.githubusercontent.com/{REPO}/{a.version}/iw4x32/release/",
                "files": files, "legacy": [p for p in LEGACY + KEEP_FROM_X86 if p in files]}
    issued = datetime.now(timezone.utc).replace(microsecond=0)
    manifest["issued"] = issued.isoformat()                  # IW4x-32 (M3): cut now, valid 45 days:
    manifest["expires"] = (issued + timedelta(days=45)).isoformat()   # a stale manifest must never install files
    with open(a.out, "w", newline="\n") as f:
        json.dump(manifest, f, indent=1)
        f.write("\n")
    print(f"make_latest: {os.path.relpath(a.out, ROOT)} - {a.version} on {a.iw4x}, {len(files)} file(s), "
          f"iw4x.dll {digest[:12]}...")


if __name__ == "__main__":
    main()
