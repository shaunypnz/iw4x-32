#!/usr/bin/env python3
"""IW4x-32 as a short series of commits on top of official IW4x, one topic each, for whoever wants to merge some of it.

    upstream_series.py [--base upstream/main] [--head HEAD] [--branch for-iw4x] [--stop N]

The commits are made without a checkout: every one is official IW4x plus the files of the topics so far, taken as they
are in --head. The last one is --head's tree exactly (checked). Loader.cpp is the one file all topics share: each commit
has the include and Register() lines of the components it brings. A file that no topic names stops the run, so a new
component gets its place when it is written. iw4x32/UPSTREAM.md is the readable side of the same table (--doc).
"""
import argparse, difflib, fnmatch, os, re, subprocess, sys, tempfile

M = "src/Components/Modules/"
LOADER = "src/Components/Loader.cpp"

# (name, title of the commit, what it is, how to turn it off, the files). A file goes to the first topic that names it.
TOPICS = [
    ("players", "Add support for up to 128 players",
     "The per-client arrays of the x64 game are moved and grown when the DLL loads, from a generated table of addresses "
     "(iw4x32/tools/gen_x64_engine.py). The script engine gets room to match, and scoreboard, card titles and clan tags "
     "are sent in parts above 32 slots.",
     "sv_maxclients 18 or less keeps the stock network layout, so stock clients can join",
     [M + "IW4x32X64.*", M + "IW4x32ScriptPool.*", M + "IW4x32Endon.*", M + "IW4x32Scoreboard.*", "src/Game/*",
      M + "QuickPatch.*", M + "GSC/ScriptPatches.*", M + "Operator.cpp", M + "CardTitles.*", M + "ClanTags.*",
      M + "Weapon.*", M + "ForceUAV.*", M + "Voice.*", M + "Chat.*", M + "Vote.cpp", M + "Security.cpp",
      M + "Console.cpp", M + "Logger.*", M + "Dedicated.*", M + "ModelCache.cpp", M + "NetModelFields.*", M + "Dvar.*",
      "iw4x32/tools/gen_x64_engine.py"]),
    ("server", "Add server protection, status and squads",
     "A rate limit for out-of-band queries, a frame-time governor, JSON status over HTTP, match records, server "
     "identity, routing through a relay, and squads.",
     "each has its own sv_ dvar; squads and the status page are off by default",
     [M + "Oob*", M + "Gateway*", M + "Iw4x32*", M + "PerfGovernor*", M + "StatusApi.*", M + "MatchStats.*",
      M + "JsonText.hpp", M + "IW4x32Squads.*", M + "Auth.cpp", M + "Party.cpp", M + "Playlist.cpp", M + "RCon.*",
      M + "ServerInfo.cpp"]),
    ("renderer", "Add a Vulkan renderer",
     "A Direct3D 9 implementation on Vulkan inside the DLL (iw4x32/vkrender, its own C project), with render scale, "
     "FSR 1, SMAA, HDR output, ray-traced effects, frame generation, HD textures and a frame limiter.",
     "r_backend d3d9 (the default) leaves the game's own renderer in place",
     ["iw4x32/vkrender/*", M + "D3D9Ex.*", M + "HdTextures.*", M + "Materials.cpp", M + "Streaming.cpp",
      M + "LowLatency.*", M + "SceneUpscale.*", M + "Upscale*", M + "LightingShaders/*", M + "IW4x32SunShadow.*",
      M + "Window.cpp", M + "RawMouse.*", M + "MouseStatCore.hpp", M + "Singleton.cpp", "premake5.lua",
      "iw4x32/licenses/*"]),
    ("hud", "Add HUD support for wide screens and full servers",
     "21:9 and 32:9, a kill feed and minimap that stay readable with many players, a compact scoreboard and "
     "connection numbers.",
     "cg_scoreboardCompact and cl_netStats are off by default",
     [M + "Wide.*", M + "Feed.*", M + "DensityLayout.hpp", M + "Minimap.*", M + "NetStats.*", M + "Debug.cpp",
      M + "Scoreboard*"]),
    ("gore", "Add wounds and blood",
     "Wounds that stay on a body, and counters for blood effects and ragdolls. The textures are our own.",
     "cg_goreLevel 0",
     [M + "Gore.*", M + "IW4x32BloodProbe.*", M + "IW4x32RagdollProbe.*", "iw4x32/gore/*", "iw4x32/tools/check_gore.py"]),
    ("menus", "Add the graphics and Commander menus",
     "Menu pages that come with the DLL, through a filter over the menu files, and starting a dedicated server from "
     "the main menu.",
     "leave the commit out; nothing else needs it",
     [M + "Menus.*", M + "IW4x32GraphicsMenu.*", M + "IW4x32CommanderMenu.*", M + "CommanderHost.*"]),
    ("bots", "Add native bots, the new script engine and cheat detection",
     "Parts written in Rust or made for it: the bots' decisions, a new script engine and server-side cheat detection.",
     "bot_native 0, script_engine 0, sv_antiCheat 0",
     ["src/Components/Loader.hpp", M + "IW4x32NativeBots.*", M + "Bots.cpp", M + "GSC/NewEngine*",
      M + "IW4x32AntiCheat.*", "iw4x32/rust/*", "iw4x32/tools/link_rust.py"]),
    ("diagnostics", "Add diagnostic commands",
     "Console commands that read back what a component did (hookmap, ffstat, crashstat, dlstat and others) and the "
     "traces behind them.",
     "nothing runs until the command is typed or its dvar is set",
     [M + "AimResponse.*", M + "BuildStat.*", M + "CrashStat.*", M + "DvarFlags.*", M + "HookMap.*", M + "ModelStat.*",
      M + "PlayerDataStat.*", M + "Stats.*", M + "Rumble.*", M + "Localization.*", M + "Maps.*",
      M + "FileSystem.*", M + "ZoneConvert.*", M + "ServerList.*", M + "ClientCommand.*", M + "Download.*",
      "src/Sentry/*", "src/Utils/*"]),
    ("project", "Add the IW4x-32 name, player kit and release files",
     "Our name in the texts, the installer, the release workflow and this project's own notes. Not meant for official "
     "IW4x.",
     "leave the commit out",
     [M + "Branding.cpp", "src/version.h", "premake/*", "iw4x32/*", ".github/*", "README.md", ".git*", "latest.json*"]),
]


def git(*a, env=None, data=None):
    r = subprocess.run(["git", *a], capture_output=True, input=data, env=env)
    if r.returncode:
        sys.exit(f"git {' '.join(a[:3])}: {r.stderr.decode(errors='replace').strip()[-400:]}")
    return r.stdout


def topic_of(path):
    return next((i for i, t in enumerate(TOPICS) if any(fnmatch.fnmatchcase(path, p) for p in t[4])), None)


def loader_without(final, stock, later):
    """final Loader.cpp without what the components in later add: their line and the comment and blank lines before it"""
    want = final.splitlines(keepends=True)
    added = set()
    for op, _, _, at, end in difflib.SequenceMatcher(None, stock.splitlines(keepends=True), want, False).get_opcodes():
        if op in ("insert", "replace"):
            added.update(range(at, end))
    out, block = [], []
    for n, line in enumerate(want):
        s = line.strip()
        if n in added and (not s or s.startswith("//")):
            block.append(line)
            continue
        if n in added and any(re.search(rf"\b{re.escape(c)}\b", s) for c in later):
            block = []
            continue
        out += block + [line]
        block = []
    return "".join(out + block)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--base", default="upstream/main")
    ap.add_argument("--head", default="HEAD")
    ap.add_argument("--branch", default="for-iw4x")
    ap.add_argument("--stop", type=int, default=len(TOPICS), help="only the first N topics (to build them one by one)")
    ap.add_argument("--doc", action="store_true", help="print the topic table of iw4x32/UPSTREAM.md and stop")
    a = ap.parse_args()

    if a.doc:
        print("| Commit | What it adds | How to keep it off |\n|---|---|---|")
        for _, title, what, off, _ in TOPICS:
            print(f"| {title} | {what} | {off} |")
        return

    base = git("rev-parse", a.base + "^{commit}").decode().strip()
    if git("merge-base", a.base, a.head).decode().strip() != base:
        sys.exit(f"{a.head} does not contain all of {a.base}: merge it first, or the series would undo its commits")

    changes = {}
    raw = git("diff-tree", "-r", "-z", "--no-renames", base, a.head).decode().split("\0")
    for meta, path in zip(raw[0::2], raw[1::2]):
        _, mode, _, sha, _ = meta[1:].split()
        changes[path] = (mode, sha)
    lost = [p for p in changes if p != LOADER and topic_of(p) is None]
    if lost:
        sys.exit("no topic in upstream_series.py names:\n  " + "\n  ".join(lost))

    comp = {}
    for p in changes:
        if p.endswith((".hpp", ".cpp")) and topic_of(p) is not None and p != LOADER:
            if subprocess.run(["git", "cat-file", "-e", f"{base}:{p}"], capture_output=True).returncode:
                comp[os.path.splitext(os.path.basename(p))[0]] = topic_of(p)
    final, stock = (git("show", f"{r}:{LOADER}").decode() for r in (a.head, base))

    parent, tree = base, None
    with tempfile.TemporaryDirectory() as tmp:
        env = {**os.environ, "GIT_INDEX_FILE": os.path.join(tmp, "index")}
        git("read-tree", base, env=env)
        for i, (name, title, what, off, _) in enumerate(TOPICS[:a.stop]):
            rows = "".join(f"{m} {s}\t{p}\0" if m != "000000" else f"0 {'0' * 40}\t{p}\0"
                           for p, (m, s) in sorted(changes.items()) if p != LOADER and topic_of(p) == i)
            later = [c for c, n in comp.items() if n > i]
            text = final if not later else loader_without(final, stock, later)
            sha = git("hash-object", "-w", "--stdin", data=text.encode()).decode().strip()
            rows += f"{changes[LOADER][0]} {sha}\t{LOADER}\0"
            git("update-index", "-z", "--index-info", env=env, data=rows.encode())
            tree = git("write-tree", env=env).decode().strip()
            parent = git("commit-tree", tree, "-p", parent, "-F", "-",
                         data=f"{title}\n\n{what}\n\nTo keep it off: {off}.\n".encode()).decode().strip()
            print(f"{parent[:9]}  {title}")
    if a.stop == len(TOPICS) and tree != git("rev-parse", a.head + "^{tree}").decode().strip():
        sys.exit(f"the series does not end at the tree of {a.head}")
    git("branch", "-f", a.branch, parent)


if __name__ == "__main__":
    main()
