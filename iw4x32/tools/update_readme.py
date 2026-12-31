#!/usr/bin/env python3
"""update_readme.py - keep the home page (README.md) in step with the release being cut.

Every release rewrites the marked parts of README.md from the tree it is built from:
  <!--iw4x32:slots-->N<!--/iw4x32:slots-->        the player limit (Game::MAX_CLIENTS)
  <!--iw4x32:version-->V<!--/iw4x32:version-->    this IW4x-32 release
  <!--iw4x32:iw4x-->rNNNN<!--/iw4x32:iw4x-->      the official IW4x it is built on
  <!--iw4x32:patches--> ... <!--/iw4x32:patches-->  "what we changed": a short plain list, each line only when its
                                                    source file is in the tree (`IW4x-32:` markers in src/)

    update_readme.py --iw4x r5510 [--version v2.56-r5510] [--slots 128] [--readme README.md] [--check]

--check prints nothing and exits 1 when README.md is not what this would write (for tests and CI).
Run from the repository root (or pass --root). Only the standard library; works on Windows and Linux.
"""
import argparse
import os
import re
import subprocess
import sys

# (source files, one plain line). A line is written when one of its files carries the marker; "" = always.
LINES = [
    ("", "The player limit goes from 18 to {slots}."),
    ("", "The game's per-player tables are made bigger in memory when it starts. The game's own exe is not modified."),
    ("src/Components/Modules/Network src/Components/Modules/Dedicated", "Networking, the server browser and server status can count past 18 players."),
    ("src/Components/Modules/Voice", "Voice, votes, UAV and the game scripts work for the extra players too."),
    ("src/Components/Modules/IW4x32Bots src/Components/Modules/IW4x32NativeBots",
     "Bot aiming and pathfinding can run in the DLL instead of in scripts, which leaves room for more bots."),
    ("src/Components/Modules/IW4x32GraphicsMenu", "There is a graphics menu, with our own Vulkan renderer as an option."),
    ("src/Components/Modules/Gore", "Blood and wounds were redone, and can be turned off."),
    ("", "Updates come from this repo, and only signed ones are installed. Crash reports are switched off."),
]
MARK = "IW4x-32:"


def git(root, *args):
    r = subprocess.run(["git", *args], cwd=root, capture_output=True, text=True)
    return r.returncode, r.stdout


def marked_files(root):
    """{path: number of IW4x-32: markers} under src/ (tracked files only)"""
    rc, out = git(root, "grep", "-c", "-F", MARK, "--", "src")
    files = {}
    for line in out.splitlines():
        path, _, n = line.rpartition(":")
        if path and n.isdigit():
            files[path.replace("\\", "/")] = int(n)
    return files


def slots_of(root):
    src = open(os.path.join(root, "src", "Game", "Functions.hpp"), encoding="utf-8", errors="replace").read()
    m = re.search(r"MAX_CLIENTS\s*=\s*(\d+)", src)
    return int(m.group(1)) if m else 18


def render(root, tag, slots):
    files = marked_files(root)
    out = [f"IW4x-32 is official IW4x {tag} with these changes:", ""]
    out += ["- " + line.format(slots=slots) for where, line in LINES
            if not where or any(f.startswith(tuple(where.split())) for f in files)]
    out += ["", f"Every change in the source has a comment starting with `{MARK}`, so `git grep \"{MARK}\"` finds them all.",
            f"When IW4x puts out a new version we merge it, rebuild, and test on a {slots}-slot server with bots and a "
            "real client before releasing."]
    return "\n".join(out)


def apply(text, values, patches):
    for key, val in values.items():
        if val is not None:
            text = re.sub(rf"(<!--iw4x32:{key}-->).*?(<!--/iw4x32:{key}-->)", lambda m: m.group(1) + str(val) +
                          m.group(2), text, flags=re.S)
    return re.sub(r"(<!--iw4x32:patches-->).*?(<!--/iw4x32:patches-->)",
                  lambda m: m.group(1) + "\n" + patches + "\n" + m.group(2), text, flags=re.S)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--iw4x", required=True, help="the official IW4x tag this release is built on, e.g. r5510")
    ap.add_argument("--version", help="this IW4x-32 release, e.g. v2.56-r5510 (left as it is when not given)")
    ap.add_argument("--slots", type=int, help="the player limit (default: Game::MAX_CLIENTS in src/)")
    ap.add_argument("--root", default=".")
    ap.add_argument("--readme", default="README.md")
    ap.add_argument("--check", action="store_true")
    a = ap.parse_args(argv)
    root = os.path.abspath(a.root)
    path = os.path.join(root, a.readme)
    raw = open(path, "rb").read()
    eol = "\r\n" if b"\r\n" in raw else "\n"
    text = raw.decode("utf-8").replace("\r\n", "\n")
    slots = a.slots or slots_of(root)
    new = apply(text, {"slots": slots, "version": a.version, "iw4x": a.iw4x}, render(root, a.iw4x, slots))
    if a.check:
        return 0 if new == text else 1
    if new != text:
        open(path, "wb").write(new.replace("\n", eol).encode("utf-8"))
        print(f"update_readme: {a.readme} updated ({a.iw4x}, {slots} players"
              + (f", {a.version}" if a.version else "") + ")")
    else:
        print(f"update_readme: {a.readme} already up to date")
    return 0


if __name__ == "__main__":
    sys.exit(main())
