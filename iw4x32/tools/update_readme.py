#!/usr/bin/env python3
"""update_readme.py - keep the home page (README.md) in step with the release being cut.

Every release rewrites the marked parts of README.md from the tree it is built from:
  <!--iw4x32:slots-->N<!--/iw4x32:slots-->        the player limit (Game::MAX_CLIENTS)
  <!--iw4x32:version-->V<!--/iw4x32:version-->    this IW4x-32 release
  <!--iw4x32:iw4x-->rNNNN<!--/iw4x32:iw4x-->      the official IW4x it is built on
  <!--iw4x32:patches--> ... <!--/iw4x32:patches-->  "what we change in IW4x": every IW4x file this fork touches,
                                                    in plain words, counted from the `IW4x-32:` markers in src/

    update_readme.py --iw4x r5510 [--version v2.56-r5510] [--slots 128] [--readme README.md] [--check]

--check prints nothing and exits 1 when README.md is not what this would write (for tests and CI).
Run from the repository root (or pass --root). Only the standard library; works on Windows and Linux.
"""
import argparse
import json
import os
import re
import subprocess
import sys

# file (or folder prefix) -> area. Order matters: the first match wins.
AREAS = [
    ("src/Game/", "limit"),
    ("src/Components/Modules/IW4x32Bots", "bots"),
    ("src/Components/Modules/IW4x32", "engine"),
    ("src/Components/Modules/Vulkan", "lab"),
    ("src/Components/Modules/RendererStatus", "lab"),
    ("src/Utils/SDL2/", "lab"),
    ("src/Vendor/", "lab"),
    ("src/Components/Modules/Network", "net"),
    ("src/Components/Modules/Dedicated", "net"),
    ("src/Components/Modules/Threading", "net"),
    ("src/Utils/WebIO", "net"),
    ("src/Components/Modules/Voice", "play"),
    ("src/Components/Modules/Vote", "play"),
    ("src/Components/Modules/ForceUAV", "play"),
    ("src/Components/Modules/Weapon", "play"),
    ("src/Components/Modules/GSC/", "play"),
    ("src/Components/Modules/Updater", "safe"),
    ("src/Components/Modules/Exception", "safe"),
    ("src/Components/Loader", "safe"),
]
# area -> (title, what we change, why). {slots} {arrays} {operands} {code} {hooks} are filled in.
TEXT = {
    "limit": ("🎯 Player limit",
              "The max-players number goes from 18 to **{slots}**.",
              "Everything IW4x sizes by it (scoreboard, voice, clan tags, server browser) follows on its own."),
    "engine": ("⚙️ Game engine",
               "At start-up, in memory: {arrays} per-player tables are made bigger, {operands} places that use them "
               "are pointed at the new ones, plus {code} small code fixes and {hooks} hooks.",
               "The game's `iw4mp.exe` was built for 18 players. The file on disk stays the official one."),
    "net": ("🌐 Servers & networking",
            "Status queries, the server browser and dedicated-server networking count past 18.",
            "So big servers show up, fill up and keep up. Normal 18-player servers still work."),
    "play": ("🎮 Gameplay",
             "Voice mute, vote-kick, UAV, weapon loading and game scripts read the bigger player tables.",
             "Without this, players above #18 would be muted, kicked or shown wrong."),
    "bots": ("🤖 Bots",
             "Faster built-in helpers for bot aiming and routing.",
             "So dozens of bots fit in the game's script memory."),
    "safe": ("🔒 Updates & privacy",
             "Loads the IW4x-32 parts, updates from IW4x-32's own signed channel, crash reports stay off.",
             "You get IW4x-32 updates, and nothing is uploaded."),
    "lab": ("🧪 Experimental",
            "Groundwork for what's coming next.",
            "Off by default: it does nothing in normal play."),
    "other": ("📄 Other", "Small fixes.", "See the `IW4x-32:` comments in the file."),
}
ORDER = ["limit", "engine", "net", "play", "bots", "safe", "lab", "other"]
MARK = "IW4x-32:"


def area(path):
    return next((a for p, a in AREAS if path.startswith(p)), "other")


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


def in_upstream(root, tag, path):
    """the file exists in official IW4x <tag>: a change TO IW4x, not a file of our own"""
    return git(root, "cat-file", "-e", f"{tag}:{path}")[0] == 0


def slots_of(root):
    src = open(os.path.join(root, "src", "Game", "Functions.hpp"), encoding="utf-8", errors="replace").read()
    m = re.search(r"MAX_CLIENTS\s*=\s*(\d+)", src)
    return int(m.group(1)) if m else 18


def engine_counts(root):
    try:
        d = json.load(open(os.path.join(root, "iw4x32", "reference", "engine_patches.json"), encoding="utf-8"))
    except (OSError, ValueError):
        d = {}
    n = lambda k: len(d.get(k) or [])
    return {"arrays": n("arrays"), "operands": n("relocation_operands") + n("dual_operands"),
            "code": n("code_patches") + n("wide_patches") + n("size_constants"), "hooks": n("hooks")}


ENGINE_X64 = ("At start-up, in memory: the game's per-player tables are made bigger and the places that use them "
              "are pointed at the new ones.")


def render(root, tag, slots):
    files = marked_files(root)
    nums = dict(engine_counts(root), slots=slots)
    # IW4x-32 x64: the 64-bit line keeps no engine_patches.json table, so the counted sentence would say "0 tables"
    engine_what = TEXT["engine"][1] if any(nums[k] for k in ("arrays", "operands", "code", "hooks")) else ENGINE_X64
    groups = {}
    for path, n in files.items():
        groups.setdefault(area(path), []).append((path, n, in_upstream(root, tag, path)))
    changed = sorted(p for p, _, up in sum(groups.values(), []) if up)
    ours = sorted(p for p, _, up in sum(groups.values(), []) if not up)
    out = [
        f"IW4x-32 isn't a separate game. It's **official IW4x {tag}** with a short list of changes on top. Each time "
        "IW4x releases an update, the same changes are applied again to the new version, rebuilt from this source "
        "and tested on full servers before anything ships. "
        "*This section is rewritten automatically with every release.*",
        "",
        "| | What we change | Why |",
        "|---|---|---|",
    ]
    for a in ORDER:
        if a not in groups:
            continue
        title, what, why = TEXT[a]
        if a == "engine":
            what = engine_what
        out.append(f"| **{title}** | {what.format(**nums)} | {why.format(**nums)} |")
    out += [
        "",
        "**On every IW4x update:**",
        "1. The new official IW4x is merged in.",
        f"2. Our changes are applied on top again. Each one is marked `{MARK}` in the source, so they are easy to find.",
        "3. The DLL is built from this public source, and a clean copy of the published tree must build the same DLL.",
        (f"4. It's live-tested on real servers, from 32 up to {slots} slots, with bots and a real player, and on a "
         "normal IW4x server." if slots > 32 else
         "4. It's live-tested on full 32-slot servers with bots and a real player, and on a normal IW4x server."),
        "5. Only then is it released, and the launchers update themselves.",
        "",
        f"<details><summary><b>Every file we touch</b>: {len(changed)} IW4x files changed, {len(ours)} files of "
        "our own</summary>",
        "",
        "| File | Area | Changes | |",
        "|---|---|---:|---|",
    ]
    for p in changed + ours:
        n = files[p]
        kind = "IW4x file" if p in changed else "ours"
        out.append(f"| `{p}` | {TEXT[area(p)][0]} | {n} | {kind} |")
    out += ["", "</details>"]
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
