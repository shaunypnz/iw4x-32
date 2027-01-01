#!/usr/bin/env python3
"""IW4x-32 for Linux / Steam Deck - setup, start menu, auto-update, play, host a server, uninstall: all of it is
this file. IW4x-32.sh runs it. Windows: iw4x32.ps1 next to it does the same steps.

  ./IW4x-32.sh                          first time: sets everything up; then the start menu
  ./IW4x-32.sh --play                   IW4x-32 (IW4x-32 servers, and normal IW4x ones)
  ./IW4x-32.sh --vanilla                vanilla IW4x (the official IW4x launcher updates and starts it)
  ./IW4x-32.sh --server [port]          IW4x-32 dedicated server (port 28960, Wine)
  ./IW4x-32.sh --vanilla-server [port]  normal 18-player IW4x server through Wine
  ./IW4x-32.sh --setup [game folder]    do the setup again, e.g. for another game folder
  ./IW4x-32.sh --uninstall              put the official IW4x files back, remove the menu entries
  ./IW4x-32.sh --fix                    the game crashed / hangs and Steam will not start it: close what is left
  --no-update  skip the update check     --dry  only print what would be started
  --self-test  check this launcher's own logic (setup, the x64 gates, updates); starts no game
  --direct     Steam install: only the game's own Proton, never the official launcher as the fallback
  --renderer d3d9|vulkan|vulkan-rt      what draws this start (the start menu's [3] keeps it)
  --slots N    host this many players (up to what files/iw4x.dll is built for)
  anything else goes to the game, e.g.  +connect 1.2.3.4:28960

x64 only. IW4x-32 is one file, files/iw4x.dll. The game that loads it is IW4x's own 64-bit iw4x.exe, which the
OFFICIAL IW4x launcher puts next to Steam's iw4mp.exe (Steam's own iw4mp.exe never loads an iw4x.dll: it is plain
MW2, and it is never touched, checked or started here). Installing IW4x-32 = our x64 iw4x.dll next to iw4x.exe. Only
the iw4x.exe whose SHA-256 is pinned below (X64_EXE_SHA, or the pin in a signed latest.json) is accepted: every
engine address in the DLL is for that one image. No iw4x.exe, a 32-bit one or an older IW4x: the official launcher
updates IW4x first. Any other one: nothing in the game folder is changed and nothing of IW4x-32 is started.
There is no 32-bit IW4x-32 any more; a game folder that still has the old 32-bit IW4x-32 gets its official files
back (from files/backup/; the 32-bit copies are kept in files/backup-x86/) and then the x64 layout.

Setup (the first start does it by itself): finds MW2 (the folder this IW4x-32 folder is in, then every Steam
library: native, Snap, Flatpak), copies IW4x-32 to <game>/IW4x-32 (when that game already has this IW4x-32 or a
newer one, that one is started instead), lets the OFFICIAL IW4x launcher install IW4x when there is none (IW4x-32
never downloads IW4x's own files), backs up the official iw4x.dll, installs files/iw4x.dll and makes the menu
entries.
Versions: IW4x-32's iw4x.dll is built for one IW4x release (x); your official IW4x is y. Both are read from the dlls
themselves. x = y: all good. Otherwise vanilla IW4x runs y and IW4x-32 runs its own x build; a y older than x is
updated with the official launcher first.
Every start: checks GitHub for a new IW4x and a new IW4x-32 - before the start menu, which shows both (5 s, no
network = just start). IW4x itself is only ever updated by the official launcher. IW4x-32 is installed only from a latest.json
signed by a key on the release key list, every file's SHA-256 checked, all downloaded and checked before any is
swapped in; an older release than the installed one is never installed. A signed manifest is still refused when a
"files"/"legacy" path leaves the kit folder, its base_url is not this repo on GitHub (https), its "expires" is in
the past, or its "issued" predates the last install. A failed check never blocks a start.
Steam (Proton): IW4x-32 starts iw4x.exe with the game's own Proton. The Play button in Steam starts plain MW2.
xi: IW4x's own installer keeps IW4x in a folder of its own (default ~/Games/IW4x) and a record of it in
state.json inside its Electron userData. IW4x-32 works with such a folder like any other: it puts its iw4x.dll
next to xi's iw4x.exe and starts it with xi's own Proton on Linux. The old IW4x launcher never runs in an xi
folder and nothing under its .xi/ is written - xi updates IW4x itself, when the player opens xi.
Test hooks: IW4X32_GAME, IW4X32_STEAM, IW4X32_UPDATE_URL, IW4X32_LAUNCHER_RELEASE_URL,
IW4X32_NO_START=1 (print the command, start nothing), IW4X32_NO_SHORTCUTS=1, IW4X32_YES=1 (uninstall without asking),
IW4X32_DESKTOP_DIR=<dir> (where the menu entries go), IW4X32_XI_STATE=<dir> (a dir whose state.json stands in for
xi's record), IW4X32_XI_HOME=<dir> (home for xi's default-folder candidates), IW4X32_XI_RUNNING=1 (xi counts as
running). IW4X32_TEST_RELEASE_KEY / IW4X32_TEST_X64_EXE_SHA are honoured
only with an http://127.0.0.1: update URL (kit_test.sh's and --self-test's fake GitHub)."""
import base64, contextlib, glob, hashlib, io, json, os, re, select, shlex, shutil, signal, subprocess, sys, tarfile, tempfile, time
import urllib.parse, urllib.request
from datetime import datetime, timedelta, timezone

REPO = "shaunypnz/iw4x-32"
OFFICIAL_VER = "r5562"
# IW4x-32: the player count files/iw4x.dll is built for (Game::MAX_CLIENTS) - the most "host" offers
PLAYERS = 128
HOST_SLOTS = 32                          # IW4x-32: what a host gets who does not choose
SLOT_RUNGS = (32, 64, 96, 128)          # IW4x-32: what "host" may be asked for; PLAYERS is the ceiling
# the x64 layout: IW4x's own 64-bit iw4x.exe (from the official launcher, iw4x-rawfiles) loads the iw4x.dll next to
# it. Pinned: the build the DLL's engine addresses are for (a signed latest.json's "official" block may name a newer
# one). Up to v2.60 this said iw4mp.exe - Steam's file, which no player has with this hash: nothing ever started.
X64_EXE = "iw4x.exe"
X64_EXE_SHA = "76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde"
V1_EXE = "2609c2687dd2ffb3f32c7687ed04f57b38ef6879c14b1c546faf8bfd8f35ea6b"   # iw4x.exe of an IW4x-32 v1.x install
# IW4x-32: xi - IW4x's own installer. It installs IW4x into a folder of its own (default ~/Games/IW4x) and keeps a
# record of it in state.json inside its Electron userData (~/.config/<name> on Linux, %APPDATA%\<name> on Windows).
# An xi game folder is a game folder like any other for IW4x-32: our iw4x.dll goes next to xi's iw4x.exe. The old
# IW4x launcher never runs in it, nothing under its .xi/ is written, and xi updates IW4x itself - when the player
# opens xi.
XI_MARKER = ".xi"
XI_NAMES = ("Xi", "xi", "IW4x", "iw4x")     # the userData folder names xi's record may be under (app / product name)
XI_COMMIT = "commit.json"                  # xi's journal: there while xi is changing the installation
XI_APP_ID = "10190"
# the IW4x-32 release keys (RSA-3072, "modulus:exponent" in hex): an update is taken only from a latest.json
# signed with one of them (latest.json.sig next to it) - a release that is not signed by the owner's key never
# reaches this PC. A list so a key rotation can ship the new key with a release while the old one still signs a
# published one; today's key is the only entry. IW4x-32: RELEASE_KEYS, not one key.
RELEASE_KEYS = [
    "b3d1e635d2cbb05774f8f9e016a111bd6f3fc2ef1d2c0010d63003ffb503b5a43bfa5e104a3b039135bb9ca8cf15a18d"
    "0375798e2c246c884c9319c9328463600382e8eab31886ff59f1d2e0ec8eeaad642cf0f46b625b36bc4571c05f050180"
    "f0ba99310892eb4e4bb6d5e6770b6be91d69be07bfefd598381a6a8cf9e84a5be9f94bfdbbb4dbd55f9bc8ea485630b7"
    "de40db5b53df40efb3970f57f2fec67ec4be2a346306a1ef02f0b4db4a22babe70ac14271c152c37a2414c148d821a37"
    "d96d2bba03dcab4e79bd976b664b3875c38ecaa29bd0d173f73a86e2937722e4635cbccac33821da93158ced0069d431"
    "ee291697ccaee886f5afa8cf967e4f7efba9b65e25d9cad1bf377053a8f94ab9a5c1a3850307c6544bf50a5cedfab8a4"
    "a1195926d8e13813457d590db39cca1599c622054b8fd99d576bcda8c36a31ff21970d43464923913da2082c37b669f8"
    "483862b64fc68354e4883543c3e40757284a2912d92502fa2db1384eb192b925039a14a9ff3742537b7e94a333a307fb"
    ":10001"]
# IW4x-32: the only hosts a manifest may download kit files from - this repo, on GitHub, over https. A manifest
# that names anything else (even one signed by a listed key) is refused: the signature alone cannot point the
# downloads at somebody else's server.
BASE_URL_HOSTS = (f"https://raw.githubusercontent.com/{REPO}/", f"https://github.com/{REPO}/")
MANIFEST = os.environ.get("IW4X32_UPDATE_URL") or f"https://github.com/{REPO}/releases/latest/download/latest.json"
if MANIFEST.startswith("http://127.0.0.1:"):          # kit_test.sh's / --self-test's fake GitHub on localhost only
    if os.environ.get("IW4X32_TEST_RELEASE_KEY"):     # the throwaway key(s), comma separated (kit_test.sh uses two)
        RELEASE_KEYS = [k.strip() for k in os.environ["IW4X32_TEST_RELEASE_KEY"].split(",") if k.strip()]
    RELEASE_KEYS = RELEASE_KEYS or ["0:10001"]        # never an empty list: no key, no update
    if re.fullmatch(r"[0-9a-f]{64}", os.environ.get("IW4X32_TEST_X64_EXE_SHA", "")):
        X64_EXE_SHA = os.environ["IW4X32_TEST_X64_EXE_SHA"]
LAUNCHER_RELEASE = os.environ.get("IW4X32_LAUNCHER_RELEASE_URL") or "https://api.github.com/repos/iw4x/launcher/releases/latest"
# where GitHub sends "latest" names the newest official IW4x (.../releases/tag/r5562); no API call, no hourly limit
IW4X_LATEST = os.environ.get("IW4X32_IW4X_LATEST_URL") or (
    "https://github.com/iw4x/iw4x-client/releases/latest" if not MANIFEST.startswith("http://127.0.0.1:") else "")
MW2 = "Call of Duty Modern Warfare 2"
FILES = os.path.dirname(os.path.abspath(__file__))        # <kit>/files: the program, backup/ and mode.txt
KIT = os.path.dirname(FILES)                              # the IW4x-32 folder
GAME = None
MODES = ["iw4x32", "vanilla", "server", "vanilla-server", "uninstall", "fix"]
REMOTE_EVERY = 15 * 60        # s between the official launcher's online checks (GitHub: 60 requests an hour)
# what IW4x-32 v1.x, v2.0 and the v2.1 test builds had in the IW4x-32 folder; everything is IW4x-32.sh + files/ now
LEGACY = ["AI_CREDITS.txt", "CHANGES.txt", "SHA256SUMS.txt", "IW4x-32 Launcher.bat", "IW4x-32 Setup.bat",
          "Install IW4x-32.bat", "Play IW4x-32 (IW4x launcher, no file check).bat", "Play IW4x-32 (no update).bat",
          "Play IW4x-32.bat", "Start IW4x-32 Server.bat", "Uninstall IW4x-32.bat", "install-linux.sh",
          "iw4x32_update.ps1", "iw4x32_update.py", "launcher-linux.sh", "play-linux.sh", "setup-linux.sh",
          "start-server-linux.sh", "uninstall-linux.sh", "server/server_iw4x32.cfg", "server/server_vanilla.cfg",
          "latest.json", "files/iw4x.exe"]                                   # the last two: v1.x kits
LEGACY_DIRS = ["source"]                                                    # v1.x: the patch manifests
# the 32-bit kits' native Linux loader and its DXVK-native: never part of an x64 kit
LEGACY_X86 = ["files/iw4x-native", "files/lib/libdxvk_d3d9.so.0", "files/runtime.txt"]
DESKTOP = ["iw4x32.desktop", "iw4x32-server.desktop", "iw4x32-vanilla.desktop", "iw4x32-wine.desktop",
           "iw4x32-play.desktop", "iw4x32-vanilla-server.desktop", "iw4x32-native.desktop",
           "iw4x32-native-server.desktop", "iw4x32-native-vanilla-server.desktop"]


class Opts:
    mode = None
    port = "28960"
    dry = False
    no_update = os.environ.get("IW4X32_NO_UPDATE") == "1"
    direct = False
    setup = False
    setup_path = None
    game_args = []
    warned = False
    detached = False
    renderer = None                      # picked for this start: an index into RENDERERS
    checked = False                      # the update check of this start is done
    manifest = None                      # ... and the signed latest.json it found
    slots = None                         # this start only: --slots (files/slots.txt is the standing choice)


O = Opts()


def parse(argv):
    i = 0
    while i < len(argv):
        a = argv[i]
        if a == "--self-test":
            sys.exit(self_test())        # the launcher's own logic: no game, no network, nothing installed
        if a in ("--play", "--iw4x32", "--wine", "--proton", "--iw4x32-wine"):
            O.mode = "iw4x32"
        elif a in ("--native", "--iw4x32-native", "--native-server", "--native-vanilla-server"):
            say("the native Linux run of the 32-bit IW4x-32 is gone with it - IW4x-32 is x64 now and runs through "
                "Steam's Proton or Wine: ./IW4x-32.sh --play")
            sys.exit(2)
        elif a in ("--vanilla", "--server", "--vanilla-server", "--uninstall", "--fix"):
            O.mode = a[2:]
        elif a == "--setup":
            O.setup = True
            if i + 1 < len(argv) and not argv[i + 1].startswith(("-", "+")):
                i += 1
                O.setup_path = argv[i]
        elif a == "--no-update":
            O.no_update = True
        elif a == "--renderer" and i + 1 < len(argv) and argv[i + 1] in [r[0] for r in RENDERERS]:
            i += 1
            O.renderer = [r[0] for r in RENDERERS].index(argv[i])
        elif a == "--slots" and i + 1 < len(argv) and argv[i + 1].isdigit():
            i += 1
            O.slots = int(argv[i])       # IW4x-32: host this many players (ask_slots keeps it on the ladder)
        elif a in ("--dry", "--dry-run"):
            O.dry = True
        elif a == "--direct":
            O.direct = True
        elif a == "--migrate":
            pass                           # an IW4x-32 v2.0 script forwarded here (iw4x32_update.py)
        elif a in ("-h", "--help"):
            print(__doc__)
            sys.exit(0)
        elif a.isdigit() and O.mode in ("server", "vanilla-server"):
            O.port = a
        else:
            O.game_args.append(a)
        i += 1


# ---- the look: colours, boxes and live bars in a terminal; plain lines in a log, a pipe or an old terminal ----------
LIVE = (sys.stdout.isatty() and os.environ.get("TERM", "dumb") != "dumb"
        and shutil.get_terminal_size((80, 24)).columns >= 72)
COLOUR = LIVE and "NO_COLOR" not in os.environ
UTF8 = LIVE and "utf" in (sys.stdout.encoding or "").lower()
TICK, CROSS, FULL, EMPTY, ARROW = ("✓", "✗", "█", "░", "→") if UTF8 else ("x", "!", "#", "-", "->")
SPIN = "⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏" if UTF8 else "|/-\\"
COLOURS = {"green": "1;32", "yellow": "1;33", "red": "1;31", "cyan": "1;36", "dim": "2", "bold": "1"}


def paint(text, colour):
    return f"\033[{COLOURS[colour]}m{text}\033[0m" if COLOUR and colour else text


def columns():
    return max(40, shutil.get_terminal_size((80, 24)).columns)


def say(msg):
    print(f"{paint('[IW4x-32]', 'cyan')} {msg}", flush=True)


def warn(msg):
    O.warned = True
    print(f"{paint('[IW4x-32] WARNING:', 'yellow')} {msg}", flush=True)


def live(text=""):
    """the terminal's current line, drawn again (nothing outside a terminal); '' clears it"""
    if LIVE:
        print("\r\033[2K" + text, end="", flush=True)


def bar(part, width=24):
    n = int(min(1.0, max(0.0, part)) * width + 0.5)
    return paint(FULL * n, "green") + paint(EMPTY * (width - n), "dim")


def size(n):
    return f"{n / 1048576:.1f} MB" if n >= 1048576 else f"{max(1, round(n / 1024))} KB"


def banner():
    """the box on top: what this is and which version"""
    w = min(74, columns() - 4)
    tl, tr, bl, br, h, v = "╭╮╰╯─│" if UTF8 else "++++-|"
    ver = f"{installed_version()}  64-bit"
    print("\n  " + paint(tl + h * w + tr, "cyan"))
    for left, right, colour in (("I W 4 x - 3 2", ver, "bold"),
                                (f"Modern Warfare 2 - up to {PLAYERS} players", "", "dim")):
        gap = max(1, w - 4 - len(left) - len(right))
        print(f"  {paint(v, 'cyan')}  {paint(left, colour)}{' ' * gap}{paint(right, 'green')}  {paint(v, 'cyan')}")
    print("  " + paint(bl + h * w + br, "cyan"))


def heading(text):
    print(f"\n  {paint(text, 'cyan')}")


def check_row(box, name, version, text, colour="green"):
    """[x] name  version  what the check found"""
    return f"   [{paint(box, colour)}] {name:<9} {version or '-':<12} {paint(text, colour)}"


class Download:
    """get()'s progress: one live line with a bar, how much, how fast"""
    def __init__(self, name, before=""):
        self.name, self.before, self.t0, self.drawn, self.done = name, before, time.time(), 0.0, 0

    def __call__(self, done, total):
        self.done, now = done, time.time()
        if not LIVE or (now - self.drawn < 0.08 and done != total):
            return
        self.drawn = now
        speed = done / max(0.05, now - self.t0)
        amount = f"{100 * done // total:3d}%  {size(done)} of {size(total)}" if total else size(done)
        name = self.name if len(self.name) <= 26 else "..." + self.name[-23:]
        room = columns() - 1 - (3 + len(self.before) + 27 + 2 + len(amount) + 15)
        live(f"   {self.before}{name:<26} " + (bar(done / total, min(24, room)) + "  " if total and room >= 8 else "")
             + f"{amount}  {size(speed)}/s")

    def finish(self, ok, text=""):
        live()
        if LIVE:
            print(f"   {self.before}{paint(TICK if ok else CROSS, 'green' if ok else 'red')} {self.name}  "
                  + paint(f"{size(self.done)}{text}", "dim"), flush=True)


def F(name):
    return os.path.join(FILES, *name.split("/"))


def G(name):
    return os.path.join(GAME, name)


def sha(p):
    try:
        with open(p, "rb") as f:
            return hashlib.sha256(f.read()).hexdigest()
    except (OSError, TypeError):
        return None


def get(url, timeout=5, progress=None):   # 5 s: a version check must never hold up a game start
    req = urllib.request.Request(url, headers={"User-Agent": "iw4x32-updater", "Cache-Control": "no-cache"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        if not progress:
            return resp.read()
        total, parts, done = int(resp.headers.get("Content-Length") or 0), [], 0
        while True:
            part = resp.read(65536)
            if not part:
                break
            parts.append(part)
            done += len(part)
            progress(done, total)
        if total and done != total:                      # read(n) does not say that the connection broke off
            raise OSError(f"the download stopped after {size(done)} of {size(total)}")
        return b"".join(parts)


def latest_iw4x(timeout=5):
    """the newest official IW4x release ("r5562"); None = could not be found out"""
    if not IW4X_LATEST:
        return None
    req = urllib.request.Request(IW4X_LATEST, method="HEAD", headers={"User-Agent": "iw4x32-updater"})
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        m = re.search(r"/tag/(r\d+)/?$", resp.geturl())
    return m.group(1) if m else None


class Unsigned(Exception):
    """latest.json without a valid signature from the release key"""


class Refused(Exception):
    """a latest.json that is signed by a listed key but must not be used anyway: a file path outside the kit, a
    base_url on a foreign host, an expired release, or an "issued" older than what this kit last installed"""


class UnknownExe(RuntimeError):
    """the game folder's iw4x.exe is not the pinned x64 build: nothing is changed, nothing of ours started"""


def signed(data, sig):
    """RSA PKCS#1 v1.5 SHA-256 over data with any key of RELEASE_KEYS (the same check as the release pipeline's)"""
    for key in RELEASE_KEYS:
        n_hex, e_hex = key.split(":")
        n, e = int(n_hex, 16), int(e_hex, 16)
        k = (n.bit_length() + 7) // 8
        if len(sig) != k:
            continue
        em = pow(int.from_bytes(sig, "big"), e, n).to_bytes(k, "big")
        t = bytes.fromhex("3031300d060960864801650304020105000420") + hashlib.sha256(data).digest()
        if em == b"\x00\x01" + b"\xff" * (k - 3 - len(t)) + b"\x00" + t:
            return True
    return False


def base_url_ok(b):
    """a manifest's download host: this repo on GitHub over https (BASE_URL_HOSTS) - and in the localhost test
    mode (kit_test.sh / --self-test) only that same fake GitHub, the manifest's own host and port"""
    if isinstance(b, str) and b.startswith(BASE_URL_HOSTS):
        return True
    if MANIFEST.startswith("http://127.0.0.1:"):
        return isinstance(b, str) and b.startswith("http://" + urllib.parse.urlsplit(MANIFEST).netloc + "/")
    return False


def safe_kit_path(p):
    """a file path from latest.json's "files"/"legacy": relative, forward slashes, no drive letter or ':', no
    backslash, no empty / "." / ".." segment, and it resolves inside the kit folder - p when it is one, else None.
    One bad path refuses the whole update (nothing is written), same as a bad SHA-256."""
    if (not p or not isinstance(p, str) or ":" in p or "\\" in p or p.startswith("/")
            or os.path.isabs(p) or any(seg in ("", ".", "..") for seg in p.split("/"))):
        return None
    root = os.path.realpath(KIT)
    dst = os.path.realpath(os.path.join(KIT, *p.split("/")))
    return p if dst == root or dst.startswith(root + os.sep) else None


def parse_time(v):
    """a latest.json issued/expires as an aware UTC datetime, None when it is missing or unreadable"""
    try:
        t = datetime.fromisoformat(str(v).strip().replace("Z", "+00:00"))
        return t.replace(tzinfo=timezone.utc) if t.tzinfo is None else t
    except (TypeError, ValueError):
        return None


def manifest_ok(m):
    """everything an update may only do when it holds - raise Refused otherwise. The signature is verified before
    this runs; this is what a valid signature does NOT buy a manifest (security review M2 + M3):
    every "files"/"legacy" path stays inside the kit folder, base_url is this repo on GitHub over https, an
    expired release is not installed, and a manifest older than what this kit last installed is never used."""
    if not isinstance(m, dict):
        raise Refused("latest.json is not a manifest object")
    b = m.get("base_url")
    if not base_url_ok(b):
        if isinstance(b, str) and b.startswith("http://127.0.0.1:"):
            raise Refused(f"latest.json downloads from another localhost ({b[:60]}...) - that is not GitHub")
        raise Refused(f"latest.json downloads from a foreign base_url ({str(b)[:60]}...) - "
                      f"only {' and '.join(BASE_URL_HOSTS)} are allowed")
    files = m.get("files")
    if not isinstance(files, dict) or not files:
        raise Refused('latest.json has no "files"')
    for p in list(files) + list(m.get("legacy") or []):
        if safe_kit_path(p) is None:
            raise Refused(f"latest.json names a path outside the kit folder ({str(p)[:60]}...) - nothing was changed")
    exp = parse_time(m.get("expires"))
    if exp is not None and datetime.now(timezone.utc) >= exp:
        raise Refused("the update information is out of date")     # an old manifest must never install files
    rec = None                                          # the floor: "issued" of what this kit last installed
    try:
        rec = parse_time(open(os.path.join(KIT, "issued.txt"), encoding="utf-8").read().strip())
    except OSError:
        pass
    t = parse_time(m.get("issued"))
    if t is not None and rec is not None and t < rec:    # replay of an older manifest: refuse
        raise Refused(f"the release on GitHub was published {str(m.get('issued'))[:10]}, before what this IW4x-32 "
                      f"last installed ({str(rec)[:10]}) - not downgrading")
    return m


def get_manifest(timeout=5):
    """latest.json - only when latest.json.sig proves a release key signed exactly these bytes AND manifest_ok
    holds (confined paths, pinned host, not expired, no rollback); Unsigned/Refused otherwise"""
    data = get(MANIFEST, timeout)
    try:
        sig = base64.b64decode(get(MANIFEST + ".sig", timeout).strip(), validate=True)
    except Exception as e:
        raise Unsigned(f"no signature for latest.json ({type(e).__name__})")
    if not signed(data, sig):
        raise Unsigned("latest.json is not signed by the IW4x-32 release key")
    return manifest_ok(json.loads(data))


def vtuple(v):
    return tuple(int(x) for x in re.findall(r"\d+", v or "0"))


def kver(v):
    """an IW4x-32 version's order: vMAJOR.MINOR only - the -rNNNN (v2.6-r5278) names the IW4x it is built for"""
    m = re.match(r"v(\d+)\.(\d+)", v or "")
    return (int(m.group(1)), int(m.group(2))) if m else (0, 0)


def interactive():
    return sys.stdin.isatty()


def wait_close():
    if interactive():
        try:
            input("Press Enter to close")
        except EOFError:
            pass


def is_game(d):
    return bool(d) and os.path.isdir(d) and any(os.path.isfile(os.path.join(d, e)) for e in ("iw4mp.exe", "iw4x.exe", "iw2mp.exe"))


def installed_version(kit=None):
    try:
        m = re.match(r"IW4x-32 (v[\d.]+(?:-r\d+)?)", open(os.path.join(kit or KIT, "README.txt"), encoding="utf-8", errors="replace").readline())
        return m.group(1) if m else "v0"
    except OSError:
        return "v0"


def state():
    """files/state.json: when the official launcher last checked online"""
    try:
        return json.load(open(F("state.json")))
    except (OSError, ValueError):
        return {}


def save_state(**kv):
    s = state()
    s.update(kv)
    try:
        json.dump(s, open(F("state.json"), "w"))
    except OSError:
        pass


def record_issued(m):
    """remember the signed manifest's "issued" next to the version marker (README.txt, one level above files/):
    a manifest published BEFORE this install is never accepted afterwards, whatever it claims its version is"""
    t = parse_time(m.get("issued"))
    if t is None:
        return
    try:
        open(os.path.join(KIT, "issued.txt"), "w").write(t.astimezone(timezone.utc).isoformat() + "\n")
    except OSError:
        pass


_DLL = {}


def dll_info(p):
    """(the IW4x release an iw4x.dll is, whether it is IW4x-32's): both are in its strings ("IW4x-32 r5550-170" /
    "IW4x r5550", "iw4x32"); (None, False) for no file / no version in it"""
    try:
        st = os.stat(p)
    except (OSError, TypeError):
        return None, False
    key = (p, st.st_size, st.st_mtime_ns)
    if key not in _DLL:
        data = open(p, "rb").read()
        m = re.search(rb"IW4x-32 (r\d{4,})-\d+|IW4x \(?(r\d{4,})", data)
        _DLL[key] = (next((g.decode() for g in m.groups() if g), None) if m else None,
                     re.search(rb"(?i)iw4x32", data) is not None)
    return _DLL[key]


def pe_machine(p):
    """'x86' / 'x64' from a PE file's COFF header (0x14c / 0x8664), None for anything else (no file, not a PE, a test
    stand-in). IW4x-32 is x64 only: a 32-bit PE is never installed by this kit."""
    try:
        with open(p, "rb") as f:
            head = f.read(0x40)
            if len(head) < 0x40 or head[:2] != b"MZ":
                return None
            off = int.from_bytes(head[0x3c:0x40], "little")
            f.seek(off)
            pe = f.read(6)
    except (OSError, TypeError):
        return None
    if len(pe) < 6 or pe[:4] != b"PE\0\0":
        return None
    return {0x14c: "x86", 0x8664: "x64"}.get(int.from_bytes(pe[4:6], "little"))


def x86_files(root):
    """every 32-bit PE file under root (relative paths) - an x64 kit carries none"""
    out = []
    for d, sub, names in os.walk(root):
        sub[:] = sorted(s for s in sub if s not in ("backup", "backup-x86", "__pycache__") and not s.startswith("."))
        for n in sorted(names):
            if pe_machine(os.path.join(d, n)) == "x86":
                out.append(os.path.relpath(os.path.join(d, n), root).replace(os.sep, "/"))
    return out


def bits(p):
    """' (64-bit)' / ' (32-bit)' for a message, '' when the file says nothing"""
    a = pe_machine(p)
    return " (64-bit)" if a == "x64" else " (32-bit)" if a == "x86" else ""


def built_for():
    """x: the IW4x release this IW4x-32's iw4x.dll is built on"""
    return dll_info(F("iw4x.dll"))[0] or OFFICIAL_VER


def official_dll():
    """the official IW4x iw4x.dll: the one in the game folder, or its backup while IW4x-32's is in"""
    return F("backup/iw4x.dll") if dll_info(G("iw4x.dll"))[1] else G("iw4x.dll")


def iw4x_version():
    """y: the official IW4x release installed in the game folder (None = unknown)"""
    return dll_info(official_dll())[0]


def version_status():
    x, y = built_for(), iw4x_version()
    if not y:
        return f"IW4x-32 is built for IW4x {x} - the version of your IW4x is unknown"
    if y == x:
        return f"IW4x-32 is built for IW4x {x}, your IW4x is {y} - they match"
    return (f"IW4x-32 is built for IW4x {x}, your IW4x is {y} ({'newer' if vtuple(y) > vtuple(x) else 'older'}) - "
            f"vanilla IW4x runs {y}, IW4x-32 runs its own {x} build")


def game_running():
    """only THIS game folder's game counts (a dedicated server elsewhere does not)"""
    for name in (X64_EXE, "iw4mp.exe"):
        r = subprocess.run(["pgrep", "-x", name], capture_output=True, text=True)
        for pid in r.stdout.split():
            try:
                if os.path.realpath(f"/proc/{pid}/cwd") == os.path.realpath(GAME):
                    return True
            except OSError:
                pass
    return False


# ---- the x64 layout: our x64 iw4x.dll next to IW4x's pinned x64 iw4x.exe -------------------------------------------
def x64_pin(m):
    """the expected SHA-256 of IW4x's x64 iw4x.exe: the signed release's pin when online, the built-in one
    otherwise"""
    want = ((m or {}).get("official") or {}).get(X64_EXE) if isinstance(m, dict) else None
    return want if isinstance(want, str) and re.fullmatch(r"[0-9a-f]{64}", want) else X64_EXE_SHA


def check_exe(m=None):
    """an unknown iw4x.exe hash: leave the game as it is and start nothing of ours"""
    have, want = sha(G(X64_EXE)), x64_pin(m)
    if have == want:
        return
    if not have or pe_machine(G(X64_EXE)) == "x86":
        raise UnknownExe(f"IW4x's 64-bit {X64_EXE} is not in {GAME} and the official IW4x launcher did not put it there "
                         "- is the internet working? GitHub allows only so many downloads an hour: start IW4x-32 again "
                         "a little later")
    raise UnknownExe(f"IW4x's x64 {X64_EXE} in {GAME} has an unknown hash ({have[:16]}..., IW4x-32 is made for "
                     f"{want[:16]}...) - nothing was changed and nothing of IW4x-32 is started. An IW4x-32 update for "
                     "this IW4x follows; vanilla IW4x still runs: ./IW4x-32.sh --vanilla")


def ensure_exe(m=None):
    """IW4x's 64-bit iw4x.exe in the game folder. None there, a 32-bit one, or one of an IW4x older than the one
    IW4x-32 is built for: the official launcher installs / updates IW4x. A 64-bit one we do not know next to an IW4x
    that is new enough is left alone (check_exe refuses). In an xi game folder the old launcher never runs: xi
    updates IW4x itself, so a missing or older one is said and nothing is changed (xi_startable)."""
    if GAME and xi_folder() == os.path.realpath(GAME):
        why = xi_startable()
        if why:
            say(why)
            raise UnknownExe(why)
        check_exe(m)                                    # xi's iw4x.exe: the pinned one runs, an unknown one refuses
        return
    if sha(G(X64_EXE)) == x64_pin(m):
        return
    y = iw4x_version()
    if pe_machine(G(X64_EXE)) != "x64" or (y and vtuple(y) < vtuple(built_for())):
        say(f"IW4x's 64-bit {X64_EXE} is not here yet - the official IW4x launcher gets it")
        install_official()
    check_exe(m)


def backup_dll():
    """the official iw4x.dll in the game folder becomes the backup - never an IW4x-32 one (e.g. an older release's),
    never a 32-bit one (the old 32-bit IW4x's: it is kept in files/backup-x86/)"""
    p = G("iw4x.dll")
    if not os.path.isfile(p) or dll_info(p)[1] or pe_machine(p) == "x86":
        return
    os.makedirs(F("backup"), exist_ok=True)
    shutil.copy2(p, F("backup/iw4x.dll"))


def install_ours():
    if pe_machine(F("iw4x.dll")) == "x86":
        raise RuntimeError("files/iw4x.dll is a 32-bit file - IW4x-32 is x64 only; nothing was installed")
    tmp = G("iw4x.dll.iw4x32-new")
    shutil.copy2(F("iw4x.dll"), tmp)
    os.replace(tmp, G("iw4x.dll"))
    if sha(G("iw4x.dll")) != sha(F("iw4x.dll")):
        raise RuntimeError("installing iw4x.dll failed")


def restore_v1_exe():
    """an IW4x-32 v1.x install put its own iw4x.exe in the game folder: the official one comes back from backup/"""
    if sha(G("iw4x.exe")) != V1_EXE:
        return
    for bak in (F("backup/iw4x.exe"), F("backup-x86/iw4x.exe")):
        if sha(bak) and sha(bak) != V1_EXE:
            say("an older IW4x-32 replaced iw4x.exe - putting your official one back")
            shutil.copy2(bak, G("iw4x.exe"))                 # a restore from backup/ only
            return
    say("an older IW4x-32 replaced your iw4x.exe and there is no backup of it - the official IW4x launcher repairs it")
    os.remove(G("iw4x.exe"))


def migrate_x86():
    """a game folder with the old 32-bit IW4x-32 (v2.56 and older: our 32-bit iw4x.dll in the game folder, backup/
    with the official iw4x.exe / iw4x.dll): the official files go back first, the 32-bit copies move to
    files/backup-x86/ (uninstall can still put them back), then the x64 layout is installed by the caller.
    Never leaves a player without a startable game: nothing here removes the official files."""
    g, bak_dll, bak_exe = G("iw4x.dll"), F("backup/iw4x.dll"), F("backup/iw4x.exe")
    ours_x86 = dll_info(g)[1] and pe_machine(g) == "x86"
    if not (ours_x86 or os.path.isfile(bak_exe) or pe_machine(bak_dll) == "x86" or sha(G("iw4x.exe")) == V1_EXE):
        return False
    say("the 32-bit IW4x-32 is installed here - putting the official IW4x files back, then IW4x-32 x64 goes in")
    restore_v1_exe()
    if os.path.isfile(bak_exe) and not os.path.isfile(G("iw4x.exe")):
        shutil.copy2(bak_exe, G("iw4x.exe"))                 # a restore from backup/ only
    if ours_x86:
        if sha(bak_dll):
            tmp = G("iw4x.dll.iw4x32-off")
            shutil.copy2(bak_dll, tmp)
            os.replace(tmp, g)
        else:
            os.remove(g)                                     # ours out; the official launcher repairs IW4x
    x86 = F("backup-x86")
    for n in ("iw4x.dll", "iw4x.exe", "iw4x.exe.sha256"):
        p = F("backup/" + n)
        if not os.path.isfile(p) or (n == "iw4x.dll" and pe_machine(p) != "x86"):
            continue                                         # an official x64 iw4x.dll stays the vanilla backup
        os.makedirs(x86, exist_ok=True)
        os.replace(p, os.path.join(x86, n))
    if pe_machine(g) == "x86" and not dll_info(g)[1] and not os.path.isfile(os.path.join(x86, "iw4x.dll")):
        os.makedirs(x86, exist_ok=True)
        shutil.copy2(g, os.path.join(x86, "iw4x.dll"))       # the official 32-bit one: kept, the x64 slot is ours
    for n in LEGACY_X86:
        try:
            os.remove(os.path.join(KIT, *n.split("/")))
        except OSError:
            pass
    say("the official files are back (32-bit copies in files/backup-x86/)")
    return True


# ---- xi: IW4x's own installer - a game folder xi made (state.json record, .xi/, its own Proton) ----------------------
def xi_userdata_dirs():
    """the Electron userData folders xi's record (state.json) may be in - its app / product name, per platform"""
    h = os.environ.get("IW4X32_XI_HOME") or os.path.expanduser("~")
    if os.name == "nt":
        base = os.environ.get("APPDATA") or os.path.join(h, "AppData", "Roaming")
    else:
        base = os.environ.get("XDG_CONFIG_HOME") or os.path.join(h, ".config")
    return [os.path.join(base, n) for n in XI_NAMES]


def xi_state():
    """xi's record: {"version": 2, "installation": {"root": ..., "phase": "installed" | "installing"}} -> the
    installation block, or None. A record that is missing, corrupt or unreadable counts as none: it never blocks a
    start, the search simply goes on."""
    d = os.environ.get("IW4X32_XI_STATE")
    paths = [os.path.join(d, "state.json")] if d else [os.path.join(p, "state.json") for p in xi_userdata_dirs()]
    for p in paths:
        try:
            j = json.load(open(p))
        except (OSError, ValueError):
            continue
        if not isinstance(j, dict):
            continue
        i = j.get("installation")
        if isinstance(i, dict) and isinstance(i.get("root"), str) and i["root"]:
            return i
    return None


def xi_candidates():
    r"""the game folders to look at for xi, most likely first: the one xi's record names, then the default
    ~/Games/IW4x (Windows: %USERPROFILE%\Games\IW4x and <drive>:\Games\IW4x on the other drives). Only these -
    never a whole-drive scan."""
    out = []
    i = xi_state()
    if i:
        r = os.path.realpath(os.path.expanduser(i["root"]))
        if r not in out:
            out.append(r)
    d = os.path.realpath(os.path.join(os.environ.get("IW4X32_XI_HOME") or os.path.expanduser("~"), "Games", "IW4x"))
    if d not in out:
        out.append(d)
    if os.name == "nt":
        # Windows only: xi also defaults to <drive>:\Games\IW4x on the other drives. Only drive-letter drives
        # are looked at - never a whole-drive scan.
        for letter in "ABCDEFGHIJKLMNOPQRSTUVWXYZ":
            if os.path.isdir(letter + ":\\"):
                p = os.path.realpath(os.path.join(letter + ":\\", "Games", "IW4x"))
                if p not in out:
                    out.append(p)
    return out


def xi_folder():
    """xi's game folder, or None: a candidate counts only with .xi/ in it AND xi's iw4x.exe in it"""
    for r in xi_candidates():
        if os.path.isdir(os.path.join(r, XI_MARKER)) and os.path.isfile(os.path.join(r, X64_EXE)):
            return r
    return None


def xi_busy():
    """xi is changing the installation right now: its journal (.xi/commit.json) is there, xi itself runs, or its
    record says the installation is not finished (phase "installing")"""
    if os.environ.get("IW4X32_XI_RUNNING") == "1":
        return True
    i = xi_state()
    if i and i.get("phase") == "installing":
        return True
    for r in xi_candidates():
        if os.path.isfile(os.path.join(r, XI_MARKER, XI_COMMIT)):
            return True
    return False


def xi_startable():
    """an xi game folder IW4x-32 may put itself in, or why it may not (None = fine). xi updates IW4x itself - the
    old IW4x launcher never runs here - so a missing or older IW4x is the player's one step in xi, not ours."""
    r = xi_folder()
    if not r:
        return None
    if xi_busy():
        return ("xi is changing the installation (.xi/commit.json is there, xi is running, or its record says the "
                "installation is not finished) - IW4x-32 installs nothing while that goes on")
    if not os.path.isfile(G_(r, "iw4x.dll")):
        return ("xi has not put IW4x's own iw4x.dll here yet - open xi once, it updates IW4x, then start IW4x-32 "
                "again")
    y = dll_info(G_(r, "iw4x.dll"))[0]
    if y and vtuple(y) < vtuple(built_for()):
        return (f"your IW4x {y} is older than {built_for()} (IW4x-32 is built for it) - open xi once, it updates "
                "IW4x, then start IW4x-32 again")
    return None


def G_(root, name):
    """G() for a folder other than the current game (xi: before GAME is set)"""
    return os.path.join(root, name)


# ---- the official IW4x launcher: it installs and updates IW4x itself --------------------------------------------
def ensure_launcher():
    for name in ("iw4x-launcher", "iw4x-launcher.exe"):
        if os.path.exists(G(name)):
            return G(name)
    try:
        rel = json.loads(get(LAUNCHER_RELEASE))
        asset = next(a for a in rel["assets"] if a["name"].endswith("-x86_64-linux-glibc.tar.xz"))
        dl = Download("official IW4x launcher")
        data = get(asset["browser_download_url"], timeout=120, progress=dl)
        dl.finish(True)
    except Exception as e:
        live()
        say(f"the official IW4x launcher is not in the game folder and could not be downloaded ({type(e).__name__})")
        return None
    if "sha256:" + hashlib.sha256(data).hexdigest() != (asset.get("digest") or "").lower():
        say("download check failed for the IW4x launcher")
        return None
    with tarfile.open(fileobj=io.BytesIO(data), mode="r:xz") as tf:
        mem = next((m for m in tf.getmembers() if m.isfile() and os.path.basename(m.name) == "iw4x-launcher"), None)
        if not mem:
            say("the IW4x launcher download has no iw4x-launcher in it")
            return None
        body = tf.extractfile(mem).read()
    tmp = G("iw4x-launcher.iw4x32-new")
    open(tmp, "wb").write(body)
    os.chmod(tmp, 0o755)
    os.replace(tmp, G("iw4x-launcher"))
    say(f"downloaded the official IW4x launcher {rel.get('tag_name', '')}")
    return G("iw4x-launcher")


def remote_due():
    return time.time() - float(state().get("launcher_remote_at") or 0) > REMOTE_EVERY


def run_launcher(args, remote=True):
    """the official IW4x launcher; remote=False: --skip-remote (no GitHub, no file check). The official iw4x.dll goes
    back in first - its file check finds IW4x-32's and downloads the official one again otherwise. Never in an xi
    game folder: xi keeps and updates its own IW4x, the old launcher has no part there."""
    if GAME and xi_folder() == os.path.realpath(GAME):
        say("the official IW4x launcher never runs in an xi game folder - open xi once, it updates IW4x")
        return None
    launcher = ensure_launcher()
    if not launcher:
        return None
    put_official_dll()
    cmd = [launcher] + list(args) + ([] if remote else ["--skip-remote"])
    if launcher.endswith(".exe"):
        cmd = ["wine"] + cmd
    if remote:
        save_state(launcher_remote_at=time.time())
    return subprocess.run(cmd, cwd=GAME)


def install_official():
    say("the official IW4x launcher installs / updates IW4x (this can take a few minutes the first time) ...")
    return run_launcher(["--skip-launch"]) is not None


def put_official_dll():
    if dll_info(G("iw4x.dll"))[1] and sha(F("backup/iw4x.dll")):
        tmp = G("iw4x.dll.iw4x32-off")
        shutil.copy2(F("backup/iw4x.dll"), tmp)
        os.replace(tmp, G("iw4x.dll"))
        return True
    return False


def restore_official():
    """put the official IW4x iw4x.dll back - what vanilla IW4x and a vanilla server start from"""
    if put_official_dll():
        say("put the official IW4x iw4x.dll back")
    restore_v1_exe()


# ---- updates and repairs ------------------------------------------------------------------------------------------
def repair(m):
    """IW4x-32's x64 iw4x.dll belongs next to the pinned iw4x.exe whenever IW4x-32 starts: an old 32-bit IW4x-32 is
    migrated first; an unknown iw4x.exe changes nothing (UnknownExe); the official IW4x launcher (vanilla, its file
    check) puts the official one back - a new official one becomes the backup. An IW4x older than the one IW4x-32 is
    built for is updated first; a newer one stays (vanilla runs it, IW4x-32 runs its own build)."""
    migrate_x86()
    ensure_exe(m)                                        # an unknown iw4x.exe changes nothing from here on
    xi = bool(GAME and xi_folder() == os.path.realpath(GAME))
    if xi and not os.path.isfile(G("iw4x.dll")):
        raise UnknownExe("xi has not put IW4x's iw4x.dll here - open xi once, it updates IW4x, then start "
                         "IW4x-32 again")
    if not os.path.isfile(G("iw4x.dll")) and not sha(F("backup/iw4x.dll")):
        say("IW4x is not installed here - the official IW4x launcher installs it")
        install_official()
        if not os.path.isfile(G("iw4x.dll")):
            raise RuntimeError("IW4x is not installed in the game folder")
    ours = sha(F("iw4x.dll"))
    g = sha(G("iw4x.dll"))
    if g and g != ours and not dll_info(G("iw4x.dll"))[1]:
        if g == sha(F("backup/iw4x.dll")):
            say("the official IW4x iw4x.dll is back "
                + ("(xi restored it?)" if xi else "(IW4x launcher?)") + " - putting IW4x-32 back")
        elif pe_machine(G("iw4x.dll")) == "x86":
            say("the game folder has the old 32-bit IW4x iw4x.dll - kept in files/backup-x86/, IW4x-32 x64 goes in")
        else:
            say(f"the official IW4x launcher installed IW4x {iw4x_version() or '(unknown version)'}{bits(G('iw4x.dll'))}"
                " - kept as your vanilla IW4x")
            backup_dll()
    update_iw4x()
    if sha(G("iw4x.dll")) != ours:
        install_ours()


def update_iw4x():
    """y older than x: the official IW4x launcher updates IW4x (at most every 15 min - it asks GitHub). Never in an
    xi game folder: xi updates IW4x itself - the player opens xi once (xi_startable says so)."""
    x, y = built_for(), iw4x_version()
    if not y or vtuple(y) >= vtuple(x):
        return
    if GAME and xi_folder() == os.path.realpath(GAME):
        say(f"your IW4x {y} is older than {x} (IW4x-32 is built for it) - open xi once, it updates IW4x, then start "
            "IW4x-32 again")
        return
    if not remote_due():
        say(f"your IW4x {y} is older than {x} (IW4x-32 is built for it) - the IW4x launcher tried less than 15 min ago")
        return
    say(f"your IW4x {y} is older than {x} (IW4x-32 is built for it) - the official IW4x launcher updates it ...")
    r = run_launcher(["--skip-launch"])
    if r is not None and os.path.isfile(G("iw4x.dll")):
        backup_dll()
    if vtuple(iw4x_version()) < vtuple(x):
        say(f"the IW4x launcher did not update IW4x (exit {getattr(r, 'returncode', '-')}) - start again later to retry")


def kit_exec(p):
    """which kit files come back runnable: the scripts (and any shared object the kit ships) - the bit belongs to
    those files the way their bytes do, so it is decided here, from the path, for every file the manifest carries"""
    name = os.path.basename(p)
    return p.endswith((".sh", ".py")) or name.endswith(".so") or ".so." in name


def update_kit(m):
    """every file of the release whose SHA-256 differs: download all, check all, then swap them in"""
    skip = set(m.get("legacy") or []) - {"files/iw4x.dll"}   # "legacy" only keeps the 32-bit launchers off the x64 dll
    todo = []
    for i, (p, h) in enumerate(m["files"].items(), 1):
        live(f"   checking files  {bar(i / len(m['files']))}  {i} of {len(m['files'])}  "
             + os.path.basename(p)[:max(0, columns() - 62)])
        if p not in skip and sha(os.path.join(KIT, p)) != h:
            todo.append(p)
    live()
    todo.sort(key=lambda p: p == "README.txt")           # it says which version this is: last, so that a swap that
                                                         # breaks off half way is done again at the next start
    say(f"IW4x-32 {m['version']}: downloading {len(todo)} file(s) ...")
    os.makedirs(FILES, exist_ok=True)
    stage = tempfile.mkdtemp(prefix=".update-", dir=FILES)
    try:
        for i, p in enumerate(todo, 1):
            dl = Download(p, f"[{i:>{len(str(len(todo)))}}/{len(todo)}] ")
            data = get(m["base_url"] + urllib.parse.quote(p), timeout=120, progress=dl)
            good = hashlib.sha256(data).hexdigest() == m["files"][p]
            dl.finish(good, " - SHA-256 checked" if good else " - the wrong SHA-256")
            if not good:
                raise RuntimeError(f"download check failed for {p} - nothing was changed")
            dst = os.path.join(stage, p)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            open(dst, "wb").write(data)
        for i, p in enumerate(todo, 1):                  # all verified: swap in (rename = safe for a running script)
            dst = os.path.join(KIT, p)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            os.replace(os.path.join(stage, p), dst)
            os.chmod(dst, 0o755 if kit_exec(p) else 0o644)
            live(f"   installing      {bar(i / len(todo))}  {i} of {len(todo)}")
        live()
        if LIVE:
            print(f"   {paint(TICK, 'green')} installed {len(todo)} file(s)", flush=True)
    finally:
        live()
        shutil.rmtree(stage, ignore_errors=True)


def finish_x64_update(m):
    """the 32-bit IW4x-32 (v2.56 and older) updated itself to this launcher: it cannot start the x64 iw4x.dll, so
    latest.json has it leave that file alone ("legacy") and play its own once more. Here the x64 one follows."""
    if not os.path.isfile(F("iw4x.dll")) or pe_machine(F("iw4x.dll")) != "x86":
        return
    if game_running():
        raise UnknownExe("close the game first - IW4x-32 is moving to the 64-bit version")
    say("IW4x-32 is 64-bit now - getting the new version (this happens once) ...")
    try:
        m = m or get_manifest(timeout=30)
    except Exception as e:
        raise UnknownExe(f"the 64-bit IW4x-32 could not be downloaded ({type(e).__name__}) - check your internet "
                         "connection and start IW4x-32 again")
    update_kit(m)
    record_issued(m)


def ask_both():
    """GitHub, both at once: the newest official IW4x and the signed latest.json of IW4x-32 - each is what it found or
    the exception. Two rows with a spinner while it runs."""
    import threading
    found = {}

    def ask(name, what):
        try:
            found[name] = what()
        except Exception as e:
            found[name] = e
    todo = [threading.Thread(target=ask, args=a, daemon=True) for a in (("iw4x", latest_iw4x), ("ours", get_manifest))]
    for t in todo:
        t.start()
    if LIVE:
        print("\n")
        n = 0
        while True:
            print("\033[2A", end="")
            for key, name, have in (("iw4x", "IW4x", iw4x_version()), ("ours", "IW4x-32", installed_version())):
                box = TICK if key in found else SPIN[n % len(SPIN)]
                live(check_row(box, name, have, "asked GitHub" if key in found else "asking GitHub ...", "yellow") + "\n")
            if not any(t.is_alive() for t in todo):
                break
            n += 1
            time.sleep(0.08)
        print("\033[2A", end="")
    for t in todo:
        t.join()
    return found["iw4x"], found["ours"]


def iw4x_row(latest):
    """what the check says about the official IW4x: the official launcher is the one that updates it"""
    x, y = built_for(), iw4x_version()
    if y and vtuple(y) < vtuple(x):
        return check_row("!", "IW4x", y, f"old - the official launcher updates it to {x} or newer", "yellow")
    if not isinstance(latest, str):
        return check_row("-", "IW4x", y, "not checked (no internet?)", "yellow")
    if y and vtuple(y) >= vtuple(latest):
        return check_row(TICK, "IW4x", y, "up to date")
    return check_row("!", "IW4x", y, f"{latest} is out - playing vanilla IW4x updates it", "yellow")


def check_updates():
    """before the start menu (or before a --play): is there a new IW4x, a new IW4x-32? A new IW4x-32 is installed here,
    every changed file downloaded and checked. Returns why it could not be, None = fine."""
    O.checked = True
    have, m, note, failed = installed_version(), None, None, None
    before = os.environ.pop("IW4X32_UPDATED_FROM", "")   # the old launcher just updated and started this one
    banner()
    heading("CHECKING FOR UPDATES")
    if O.no_update and not before:
        print(check_row("-", "IW4x", iw4x_version(), "check skipped", "dim"))
        print(check_row("-", "IW4x-32", have, "check skipped", "dim"), flush=True)
        return None
    if before:
        try:
            latest = latest_iw4x()
        except Exception as e:
            latest = e
        print(iw4x_row(latest))
        print(check_row(TICK, "IW4x-32", have, f"updated just now ({before} {ARROW} {have})"), flush=True)
        return None
    latest, m = ask_both()
    if isinstance(m, Exception):
        e, m = m, None
        if isinstance(e, (Unsigned, Refused)):
            row = check_row(CROSS, "IW4x-32", have, "update refused", "red")
            note = f"update refused: {e} - starting IW4x-32 {have} as it is"
        else:
            row = check_row("-", "IW4x-32", have, "not checked (no internet?)", "yellow")
            note = f"no update check ({type(e).__name__}) - starting IW4x-32 {have}"
    elif kver(m["version"]) < kver(have):
        row = check_row(TICK, "IW4x-32", have, "newer than the release on GitHub")
        note = f"the release on GitHub ({m['version']}) is older than this IW4x-32 ({have}) - not downgrading"
    elif kver(m["version"]) == kver(have):
        row = check_row(TICK, "IW4x-32", have, "up to date")
    elif game_running():
        row = check_row("!", "IW4x-32", have, f"{m['version']} is out", "yellow")
        note, m = "the game is running - updating next time", None
    else:
        row = check_row("!", "IW4x-32", have, f"{m['version']} is out - updating now", "yellow")
    live()
    print(iw4x_row(latest))
    live()
    print(row, flush=True)
    if note:
        say(note)
    O.manifest = m
    if m and kver(m["version"]) > kver(have):
        me = sha(F("iw4x32.py"))
        print()
        try:
            update_kit(m)
            record_issued(m)                             # the replay floor moves with every install
            migrate_legacy()
            say(f"updated to IW4x-32 {m['version']} (built for IW4x {built_for()})")
        except Exception as e:
            failed = e
        if not failed and sha(F("iw4x32.py")) != me:
            restart_updated(have)
    return failed


def do_update():
    """a new IW4x-32 (unless the start menu looked already), then IW4x-32 is put (back) in"""
    # the update before the repair: a launcher whose own check is wrong (v2.57 - v2.60 looked for the wrong file) must
    # still be able to fetch the one that is right. A failed download changes nothing and is said after the repair.
    failed = None if O.checked else check_updates()
    finish_x64_update(O.manifest)
    repair(O.manifest)                                   # iw4x.dll in; an IW4x older than it is built for: updated
    if failed:
        raise failed


def restart_updated(before):
    """the update brought a new launcher: that one does the rest of this start, not the old one still in memory - the
    start menu too, when nothing was picked yet"""
    asked = any(a in ("--play", "--iw4x32", "--server") for a in sys.argv[1:])
    args = sys.argv[1:] + ([] if asked or not O.mode else ["--play" if O.mode == "iw4x32" else "--" + O.mode])
    os.environ["IW4X32_UPDATED_FROM"] = before
    sys.stdout.flush()
    os.execv(sys.executable, [sys.executable, F("iw4x32.py")] + args + ["--no-update"])


# ---- setup ----------------------------------------------------------------------------------------------------------
def steam_dirs():
    if os.environ.get("IW4X32_STEAM"):
        return [os.environ["IW4X32_STEAM"]]
    h = os.path.expanduser("~")
    return [d for d in (f"{h}/.steam/steam", f"{h}/.local/share/Steam", f"{h}/snap/steam/common/.local/share/Steam",
                        f"{h}/.var/app/com.valvesoftware.Steam/.local/share/Steam") if os.path.isdir(d)]


def steam_libraries():
    libs = []
    for d in steam_dirs():
        libs.append(d)
        try:
            vdf = open(os.path.join(d, "steamapps", "libraryfolders.vdf"), errors="replace").read()
            libs += [p.replace("\\\\", "\\") for p in re.findall(r'"(?:path|\d+)"\s+"([^"]+)"', vdf)]
        except OSError:
            pass
    out = []
    for p in libs:
        r = os.path.realpath(p)
        if r not in out:
            out.append(r)
    return out


def pick_game():
    """the game folder to set up: a Steam copy, an xi copy (xi's state.json record, then ~/Games/IW4x), or both.
    Both: the player chooses - the Steam copy is the default when nobody is asked. A saved choice (state.json's
    "game") is never asked again."""
    found = []
    for lib in steam_libraries():
        for d in sorted(glob.glob(os.path.join(glob.escape(lib), "steamapps", "common", MW2 + "*"))):
            r = os.path.realpath(d)
            if is_game(r) and r not in found:
                found.append(r)
    xi = xi_folder()
    saved = state().get("game")
    if saved in found + ([xi] if xi else []):
        say(f"using the game folder saved from last time: {saved}")
        return saved
    if xi:
        found.append(xi)
    if len(found) == 1:
        say(f"found Modern Warfare 2: {found[0]}")
        return found[0]
    if found:
        steam_set = set()
        for lib in steam_libraries():
            for d in glob.glob(os.path.join(glob.escape(lib), "steamapps", "common", MW2 + "*")):
                steam_set.add(os.path.realpath(d))
        print("Modern Warfare 2 is installed in more than one place:")
        for n, d in enumerate(found, 1):
            label = " (xi)" if d == xi else (" (Steam)" if d in steam_set else "")
            print(f"  [{n}] {d}{label}")
        a = (input("Which one? (Enter = the Steam copy) ") if interactive() else "").strip() or "1"
        pick = found[int(a) - 1] if a.isdigit() and 1 <= int(a) <= len(found) else None
        if pick and interactive():
            save_state(game=pick)                         # the choice is saved: never asked again
        return pick
    print("Modern Warfare 2 was not found in your Steam libraries.")
    print('  You need "Call of Duty: Modern Warfare 2" (2009) - the multiplayer part - from Steam.')
    if not interactive():
        return None
    a = input("Type your MW2 folder (the one with iw4mp.exe), S = open Steam to install MW2, Enter = stop: ").strip()
    if a.lower() == "s":
        subprocess.Popen(["xdg-open", "steam://install/10190"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        print("Install it in Steam, then run ./IW4x-32.sh again.")
        return None
    return os.path.expanduser(a.strip("'\"")) or None


def copy_kit(dest):
    """the kit into <game>/IW4x-32 (an existing backup/ and mode.txt there are kept)"""
    say(f"copying IW4x-32 to {dest}")
    os.makedirs(os.path.join(dest, "files"), exist_ok=True)
    for n in ("IW4x-32.bat", "IW4x-32.sh", "README.txt"):
        if os.path.isfile(os.path.join(KIT, n)):
            shutil.copy2(os.path.join(KIT, n), os.path.join(dest, n))
    for n in os.listdir(FILES):
        if n in ("backup", "backup-x86", "mode.txt", "state.json", "__pycache__") or n.startswith("."):
            continue
        s, t = os.path.join(FILES, n), os.path.join(dest, "files", n)
        if os.path.isdir(s):
            shutil.copytree(s, t, dirs_exist_ok=True)
        else:
            shutil.copy2(s, t)


def apps_dir():
    d = os.environ.get("IW4X32_DESKTOP_DIR")                       # kit_test.sh / --self-test keep it local
    if d:
        return d
    return os.path.join(os.environ.get("XDG_DATA_HOME") or os.path.expanduser("~/.local/share"), "applications")


def shortcut_entries():
    """one app-menu entry per thing to start - the same options the menu and the command line take"""
    return [("iw4x32.desktop", "IW4x-32", f"Modern Warfare 2 with up to {PLAYERS} players", ""),
            ("iw4x32-server.desktop", "IW4x-32 Server", f"Dedicated server for up to {PLAYERS} players (Wine)", " --server"),
            ("iw4x32-vanilla.desktop", "IW4x (vanilla)", "The official IW4x", " --vanilla")]


def exec_quote(p):
    """a path for a menu entry's Exec= line: its own quoting rules, not the shell's (double quotes only)"""
    return '"' + re.sub(r'(["`$])', r"\\\\\1", p.replace("\\", "\\" * 4)).replace("%", "%%") + '"'


def make_shortcuts():
    if os.environ.get("IW4X32_NO_SHORTCUTS") == "1":
        return
    sh = os.path.join(KIT, "IW4x-32.sh")
    try:
        os.makedirs(apps_dir(), exist_ok=True)
        keep = set()
        for f, name, comment, arg in shortcut_entries():
            keep.add(f)
            with open(os.path.join(apps_dir(), f), "w") as out:
                out.write(f"[Desktop Entry]\nType=Application\nVersion=1.0\nName={name}\nComment={comment}\n"
                          f"Exec=sh {exec_quote(sh)}{arg}\nPath={GAME}\nTerminal=true\nCategories=Game;\n")
        for f in DESKTOP:                                       # older kits' entries (the 32-bit native ones too)
            if f not in keep and os.path.exists(os.path.join(apps_dir(), f)):
                os.remove(os.path.join(apps_dir(), f))
        say("menu entries: " + ", ".join(n for _, n, _, _ in shortcut_entries())
            + " - in your applications menu (Games)")
    except OSError as e:
        say(f"could not make the menu entries ({e}) - start IW4x-32 with {sh}")


def remove_shortcuts():
    for f in DESKTOP:
        try:
            os.remove(os.path.join(apps_dir(), f))
        except OSError:
            pass


def install_here():
    """IW4x (official launcher) + IW4x-32 x64 into GAME, then the menu entries. An xi game folder: no official
    launcher at all - xi put IW4x there and updates it itself; IW4x-32 only puts its own dll in."""
    say(f"setting up IW4x-32 in {GAME}")
    if game_running():
        say("ERROR: the game is running - close it and try again")
        return False
    xi = bool(GAME and xi_folder() == os.path.realpath(GAME))
    if xi:
        why = xi_startable()
        if why:
            say(why)
            return False
    migrate_x86()
    ensure_exe(None)                                     # IW4x's 64-bit game; an unknown one: UnknownExe, nothing changed
    if not xi:
        # the official launcher only when there is no official IW4x here (it asks GitHub and checks every file)
        if not sha(official_dll()):
            install_official()
        if not sha(official_dll()):
            say("ERROR: IW4x could not be installed - is the internet working? Start IW4x-32 again to retry.")
            return False
    backup_dll()                                        # xi's folder: the official dll xi put there is the backup
    update_iw4x()
    if sha(G("iw4x.dll")) != sha(F("iw4x.dll")):
        install_ours()
    say(f"installed the IW4x-32 x64 iw4x.dll next to {X64_EXE}")
    make_shortcuts()
    say("IW4x-32 is installed.")
    return True


def do_setup():
    global KIT, FILES, GAME
    g = O.setup_path or pick_game()
    if not g:
        say("nothing was changed")
        return False
    if not is_game(g):
        say(f"ERROR: no iw4mp.exe in {g} - nothing was changed")
        return False
    g = os.path.realpath(g)
    GAME = g
    dest = os.path.join(g, "IW4x-32")
    if os.path.realpath(dest) != os.path.realpath(KIT):
        theirs, mine = installed_version(dest), installed_version()
        if os.path.isfile(os.path.join(dest, "files", "iw4x32.py")) and kver(theirs) >= kver(mine):
            # this game already has IW4x-32 (an update may have made it newer than this copy): start that one - a
            # setup from here would put this older copy over it, and the next update download it all again
            say(f"IW4x-32 {theirs} is already set up in {g} - starting that one (this copy, {KIT}, is not needed)")
            sys.stdout.flush()
            os.execv(sys.executable, [sys.executable, os.path.join(dest, "files", "iw4x32.py")] + sys.argv[1:])
        try:
            copy_kit(dest)
        except OSError as e:
            say(f"ERROR: could not copy to {dest} ({e}) - nothing else was changed")
            return False
        KIT, FILES = dest, os.path.join(dest, "files")
    GAME = g
    migrate_legacy()
    return install_here()


def migrate_legacy():
    """an IW4x-32 v2.0 folder: state into files/, the old scripts out (only when it really is one)"""
    if not any(os.path.exists(os.path.join(KIT, n)) for n in ("iw4x32_update.py", "play-linux.sh", "launcher-linux.sh",
                                                                "Play IW4x-32.bat")):
        return False
    for n in ("backup", "mode.txt"):
        old = os.path.join(KIT, n)
        if not os.path.exists(old):
            continue
        if os.path.exists(F(n)):
            shutil.rmtree(old) if os.path.isdir(old) else os.remove(old)
        else:
            os.replace(old, F(n))
    for n in LEGACY:
        try:
            os.remove(os.path.join(KIT, *n.split("/")))
        except OSError:
            pass
    for n in LEGACY_DIRS:
        shutil.rmtree(os.path.join(KIT, n), ignore_errors=True)
    try:
        os.rmdir(os.path.join(KIT, "server"))
    except OSError:
        pass
    say("tidied up the IW4x-32 folder - everything starts from IW4x-32.sh now")
    return True


# ---- what to start ----------------------------------------------------------------------------------------------------
def read_mode():
    try:
        w = open(F("mode.txt"), encoding="utf-8", errors="replace").read().split()
        return w[0] if w and w[0] in MODES[:4] else "iw4x32"
    except OSError:
        return "iw4x32"


# IW4x-32: the slot ladder (32 -> 64 -> 96 -> 128). PLAYERS stays the ceiling: a wider server than files/iw4x.dll
# was built for cannot be built by anything the kit does.
def slot_choices():
    return [n for n in SLOT_RUNGS if n <= PLAYERS] or [PLAYERS]


def clamp_slots(n):
    """the rung at or under n; more than this build takes is answered with the widest one, never with a server
    the dll cannot hold"""
    return max([r for r in slot_choices() if r <= n] or [HOST_SLOTS])


def read_slots():
    """files/slots.txt: the slot count the player hosted with last time (HOST_SLOTS when the kit says nothing)"""
    try:
        w = open(F("slots.txt"), encoding="utf-8", errors="replace").read().split()
        n = int(w[0]) if w else 0
    except (OSError, ValueError):
        return HOST_SLOTS
    return n if n in slot_choices() else HOST_SLOTS


def save_slots(n):
    if n in slot_choices():
        try:
            open(F("slots.txt"), "w").write(f"{n}\n")
        except OSError:
            pass


# IW4x-32: the renderer. The game's own config is the one place it is kept, so the start menu and the game's
# Options > IW4X-32 GRAPHICS page always show the same thing.
RENDERERS = [("d3d9", "Direct3D 9", {"r_backend": "d3d9"}),
             ("vulkan", "Vulkan", {"r_backend": "vulkan", "r_rtEffects": "0"}),
             ("vulkan-rt", "Vulkan + ray tracing", {"r_backend": "vulkan", "r_rtEffects": "7"})]


def game_setting(name, text):
    m = re.findall(rf'^\s*seta?\s+{name}\s+"?([^"\r\n]*)"?', text, re.M | re.I)
    return m[-1].strip() if m else ""


def read_renderer():
    """index into RENDERERS of what the game starts with"""
    if O.renderer is not None:
        return O.renderer
    try:
        t = open(G("players/iw4x_config.cfg"), encoding="latin-1", newline="").read()
    except OSError:
        t = ""
    a = O.game_args                                      # a shortcut's own +set wins over the config, in the game too
    t += "".join(f"\nseta {a[i + 1]} {a[i + 2]}" for i in range(len(a) - 2) if a[i].lower() in ("+set", "+seta"))
    if game_setting("r_backend", t).lower() != "vulkan":
        return 0
    return 2 if game_setting("r_rtEffects", t) not in ("", "0") else 1


def save_renderer(i):
    """into the game's config; without one yet (never started) it goes with this start and the game saves it"""
    O.renderer = i
    cfg = G("players/iw4x_config.cfg")
    if O.dry:
        return
    try:
        t = open(cfg, encoding="latin-1", newline="").read()
        for name, value in RENDERERS[i][2].items():
            t, n = re.subn(rf'^([ \t]*seta?[ \t]+{name}[ \t]+)[^\r\n]*', rf'\g<1>"{value}"', t, flags=re.M | re.I)
            if not n:
                t += ("" if not t or t.endswith("\n") else "\r\n") + f'seta {name} "{value}"\r\n'
        tmp = cfg + ".iw4x32"
        with open(tmp, "w", encoding="latin-1", newline="") as f:
            f.write(t)
        os.replace(tmp, cfg)
    except OSError:
        pass


def start_args():
    """the game's arguments: a renderer picked for this start first, and a shortcut's own +set of it gone"""
    if O.renderer is None:
        return O.game_args
    a, rest, i = O.game_args, [], 0
    while i < len(a):
        if a[i].lower() in ("+set", "+seta") and i + 2 < len(a) and a[i + 1].lower() in ("r_backend", "r_rteffects"):
            i += 3
            continue
        rest.append(a[i])
        i += 1
    return [x for name, value in RENDERERS[O.renderer][2].items() for x in ("+set", name, value)] + rest


def ask_slots(default):
    """how many players this server holds. --slots is the answer without a menu; a terminal is asked once and
    any answer off the ladder (or no answer) keeps the default - asking must never stop a server starting."""
    if O.slots:
        n = clamp_slots(O.slots)
        if n != O.slots:
            say(f"{O.slots} is not a slot count this kit hosts - taking {n}")
        save_slots(n)
        return n
    choices = slot_choices()
    if len(choices) == 1 or not interactive() or os.environ.get("IW4X32_NO_MENU") == "1":
        return default
    print(f"\n  how many players? {' / '.join(str(c) for c in choices)} - Enter keeps [{default}]: ", end="",
          flush=True)
    line = ""
    try:
        while True:
            c = read_key(10, "0123456789\r\n")
            if not c or c in ("\r", "\n"):
                break
            line += c
            print(line, end="", flush=True)
            if len(line) >= 3 or int(line) * 10 > PLAYERS:    # no rung can start with these digits
                break
    except Exception:                                    # no real terminal: the default
        pass
    print()
    n = clamp_slots(int(line)) if line.isdigit() else default
    save_slots(n)
    return n


@contextlib.contextmanager
def single_keys():
    """the terminal hands over every key press at once, unseen; back to normal afterwards"""
    import termios, tty
    fd = sys.stdin.fileno()
    old = termios.tcgetattr(fd)
    try:
        tty.setcbreak(fd, termios.TCSADRAIN)             # DRAIN: a key pressed meanwhile is kept
        yield
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old)


def read_key(timeout, keys="\r\n", patient=True):
    """one key press (no Enter needed), '' after timeout s; a key that is no choice waits 30 s more (patient) or is
    None"""
    with single_keys():
        end = time.time() + timeout
        while True:
            if not select.select([sys.stdin], [], [], max(0, end - time.time()))[0]:
                return ""
            c = os.read(sys.stdin.fileno(), 1).decode("latin-1")
            if keys is None or c.lower() in keys:
                return c.lower()
            if not patient:
                return None
            end = time.time() + 30


MENU = ["iw4x32", "vanilla", None, "fix", "uninstall"]   # [1] ... [5]; None: the renderer. Hosting: --server


def select_mode():
    """the start menu"""
    if os.environ.get("IW4X32_NO_MENU") == "1" or not interactive():
        return read_mode()
    if not O.checked and not O.dry:
        e = check_updates()
        if e:                                            # nothing was changed: play what is here
            say(f"the update did not work: {e}")
        y = iw4x_version()
        if y and vtuple(y) < vtuple(built_for()) and not O.no_update and pe_machine(G(X64_EXE)) == "x64" and not game_running():
            update_iw4x()
    elif O.dry:
        banner()
    if built_for() != iw4x_version():
        print(f"\n  {version_status()}")
    rend, mode, wait = read_renderer(), read_mode(), 5
    d = MENU.index(mode) + 1 if mode in MENU else 1      # a "server" picked in an older menu: play

    def row(n, name, text):
        return f"   [{paint(n, 'green')}] {name:<24} {paint(text, 'dim')}"

    def renderer_row():
        return f"   [{paint(3, 'green')}] Renderer: {paint(RENDERERS[rend][1], 'bold')}   {paint('(3 changes it)', 'dim')}"
    heading("PLAY")
    print(row(1, "Play IW4x-32", f"servers up to {PLAYERS} players, and normal ones"))
    print(row(2, "Play vanilla IW4x", "the official IW4x"))
    heading("OPTIONS")
    print(renderer_row())
    print(row(4, "Game crashed / stuck?", "closes what is left, so Steam can start it again"))
    print(row(5, "Uninstall IW4x-32", "puts the official files back"))
    print(f"\n  {paint(('game: ' + GAME)[:columns() - 4], 'dim')}\n", flush=True)
    end, c = time.time() + wait, ""
    if not LIVE:
        print(f"  Press 1-5 - or wait: [{d}] starts in {wait} s ", end="", flush=True)
    with single_keys() if LIVE else contextlib.nullcontext():
        while True:
            left = end - time.time()
            if left <= 0:
                break
            live(f"  Press 1-5 - or wait: [{d}] starts in {int(left) + 1:>2} s  {bar(left / wait, min(24, columns() - 48))}")
            try:
                c = read_key(0.1 if LIVE else left, "\r\n12345", patient=False)
            except Exception:                                # no real terminal: a line, then
                c = sys.stdin.readline().strip()[:1].lower() if select.select([sys.stdin], [], [], left)[0] else ""
            if c is None:                                    # a key that is no choice: somebody is reading
                wait = 30
                end = time.time() + wait
            elif c == "3":
                rend, wait = (rend + 1) % len(RENDERERS), 15  # time to look, and to press 3 again
                save_renderer(rend)
                end = time.time() + wait
                if LIVE:                                     # the row is six lines up: draw it again in place
                    print("\r\033[6A\033[2K" + renderer_row() + "\033[6B\r", end="", flush=True)
                else:
                    print("\n" + renderer_row())
            elif c:
                break
    live()
    mode = MENU[int(c) - 1] if c and c in "1245" else MENU[d - 1]
    print(f"  {paint('>', 'green')} [{MENU.index(mode) + 1}]\n", flush=True)
    if mode in MODES[:2]:
        try:
            open(F("mode.txt"), "w").write(mode + "\n")
        except OSError:
            pass
    return mode


# ---- start things -------------------------------------------------------------------------------------------------------
def run(cmd, **kw):
    print("  command: " + " ".join(shlex.quote(c) for c in cmd), flush=True)
    if O.dry or os.environ.get("IW4X32_NO_START") == "1":
        return 0
    return subprocess.call(cmd, **kw)


def steam_app():
    """(appid, compatdata folder) of this Steam library's MW2 multiplayer, ("10190", None) when there is none"""
    lib = GAME.split("/steamapps/common/")[0] + "/steamapps"
    for appid in ("10190", "10180"):
        if os.path.isdir(f"{lib}/compatdata/{appid}/pfx"):
            return appid, f"{lib}/compatdata/{appid}"
    return "10190", None


# ---- after a crash: what is left of the game keeps Steam saying "running" ---------------------------------------------
def is_game_exe(name):
    return name.lower().startswith(("iw4mp.exe", "iw4x.exe", "iw4x (mm)"))


def leftovers():
    """[(pid, name)] of this game's processes: the game, its crash reporter, wineserver, Proton's container and Steam's
    reaper - all carry MW2's AppId or Proton prefix (environment, or the reaper's command line), or run in this game
    folder. Never a dedicated server or anything in its Wine prefix (its wineserver and Wine's helpers do not say what
    they serve, and it dies with them), never Steam itself, never this launcher."""
    appid, compat = steam_app() if GAME and "/steamapps/common/" in GAME else (None, None)
    ids = {"10190", appid or "10190"}
    envs = {f"{k}={i}".encode() for k in ("SteamAppId", "SteamGameId") for i in ids}
    if compat:
        envs.add(f"STEAM_COMPAT_DATA_PATH={compat}".encode())
    if GAME and xi_folder() == os.path.realpath(GAME):    # an xi launch: xi's prefix, Steam's app-id environment
        envs.add(f"STEAM_COMPAT_DATA_PATH={os.path.join(GAME, XI_MARKER, 'prefix')}".encode())
    skip, p = set(), os.getpid()
    while p > 1 and p not in skip:                       # this launcher and what started it
        skip.add(p)
        try:
            p = int(open(f"/proc/{p}/stat").read().rsplit(")", 1)[1].split()[1])
        except (OSError, ValueError, IndexError):
            break
    game = os.path.realpath(GAME) if GAME else None
    out, hosted = [], set()
    for d in os.listdir("/proc"):
        if not d.isdigit() or int(d) in skip:
            continue
        try:
            if os.stat(f"/proc/{d}").st_uid != os.getuid():
                continue
            name = open(f"/proc/{d}/comm").read().strip()
            cmd = open(f"/proc/{d}/cmdline", "rb").read().replace(b"\0", b" ").decode(errors="replace")
            env = set(open(f"/proc/{d}/environ", "rb").read().split(b"\0"))
            here = game and os.path.realpath(f"/proc/{d}/cwd") == game
        except OSError:
            continue
        prefix = next((e for e in env if e.startswith(b"WINEPREFIX=")), b"")   # b"": ~/.wine
        if "-dedicated" in cmd:
            hosted.add(prefix)
        if not cmd or "-dedicated" in cmd or name in ("steam", "steamwebhelper"):
            continue
        if env & envs or re.search(r"\bAppId=(%s)\b" % "|".join(ids), cmd) or (here and name.lower().endswith((".exe", ".ex"))):
            out.append((int(d), name, prefix))
    helper = re.compile(r"wineserver|.*\.exe?$", re.I)
    return [(pid, name) for pid, name, prefix in out
            if prefix not in hosted or is_game_exe(name) or not helper.match(name)]


def kill_procs(procs):
    say("closing what is left of the game (" + ", ".join(sorted({n for _, n in procs})) + ") so Steam can start it again")
    for sig, wait in ((signal.SIGTERM, 4), (signal.SIGKILL, 2)):
        for pid, _ in procs:
            try:
                os.kill(pid, sig)
            except OSError:
                pass
        end = time.time() + wait
        while time.time() < end and any(os.path.exists(f"/proc/{pid}") for pid, _ in procs):
            time.sleep(0.2)
        procs = [(pid, n) for pid, n in procs if os.path.exists(f"/proc/{pid}")]
        if not procs:
            return True
    say("could not close: " + ", ".join(f"{n} (pid {pid})" for pid, n in procs))
    return False


def clear_leftovers():
    """before a start: leftovers of a crash are closed; a game that still runs (or hangs) only after a yes.
    False = it keeps running."""
    procs = leftovers()
    if not procs:
        return True
    if any(is_game_exe(n) for _, n in procs):
        if not interactive():
            say("the game is already running - not starting it twice (./IW4x-32.sh --fix closes it)")
            return False
        try:
            a = input("[IW4x-32] the game is still running - hung after a crash? Close it and start again? [Y/n] ")
        except EOFError:
            a = "n"
        if a.strip().lower().startswith("n"):
            return False
    return kill_procs(procs)


def do_fix():
    procs = leftovers()
    if not procs:
        say("nothing of the game is running - Steam can start it")
        return 0
    return 0 if kill_procs(procs) else 1


def play(start):
    """start(); when the game closes - a crash too - what is left of it is closed and [R] starts it again, so a crash
    never needs a Steam restart"""
    while True:
        if not clear_leftovers():
            return 0
        O.detached = False
        rc = start()
        if O.dry or os.environ.get("IW4X32_NO_START") == "1" or not interactive():
            return rc
        if O.detached:                                   # Steam / the IW4x launcher started it: wait for the game
            end = time.time() + 90
            while time.time() < end and not any(is_game_exe(n) for _, n in leftovers()):
                time.sleep(2)
        if any(is_game_exe(n) for _, n in leftovers()):
            say("the game is running - this window can stay open: when it closes or crashes, [R] starts it again")
            while any(is_game_exe(n) for _, n in leftovers()):
                time.sleep(2)
        time.sleep(2)                                    # crash reporter, wineserver, reaper: give them a moment
        procs = leftovers()
        if procs:
            kill_procs(procs)
        print("\n  IW4x closed.  [R] start it again  -  any other key, or wait 30 s: close this window ", end="", flush=True)
        try:
            c = read_key(30, None)
        except Exception:
            c = ""
        print()
        if c != "r":
            return 0                                     # seen and answered: no "Press Enter to close" on top


def xi_launch(vanilla=False):
    """xi's game folder: start xi's own iw4x.exe with xi's own Proton - the command and the environment xi itself
    uses (linux/proton/proton, runtime/_v2-entry-point --verb=waitforexitandrun, prefix .xi/prefix, Steam's app-id
    environment, UMU_ID). Wine only when xi has no Proton here. Never the official IW4x launcher, never Steam's
    Play / -applaunch."""
    args = start_args()
    if vanilla:
        args = list(O.game_args)                                     # vanilla: the player's own arguments, the renderer setting never goes to vanilla
    exe = G(X64_EXE)
    proton = os.path.join(GAME, "linux", "proton", "proton")
    entry = os.path.join(GAME, "linux", "runtime", "_v2-entry-point")
    prefix = os.path.join(GAME, XI_MARKER, "prefix")
    if not O.dry and not os.path.isfile(G("steam_appid.txt")):       # the game has to know its app id - xi writes this file on every start too
        open(G("steam_appid.txt"), "w", newline="").write(XI_APP_ID + "\r\n")
    if os.name != "nt" and os.path.isfile(proton) and os.path.isfile(entry):
        mounts = f"{os.path.join(GAME, 'linux', 'proton')}:{os.path.join(GAME, 'linux', 'runtime')}"
        env = dict(os.environ,
                   SteamAppId=XI_APP_ID, SteamGameId=XI_APP_ID,
                   STEAM_COMPAT_DATA_PATH=prefix,
                   STEAM_COMPAT_CLIENT_INSTALL_PATH="",
                   STEAM_COMPAT_INSTALL_PATH=GAME,
                   STEAM_COMPAT_TOOL_PATHS=mounts,
                   STEAM_COMPAT_MOUNTS=mounts,
                   UMU_ID=f"umu-{XI_APP_ID}",
                   PROTON_FORCE_LARGE_ADDRESS_AWARE="1")
        # nothing under .xi/ is written by the kit: xi makes the prefix itself when it launches (its launch.ts)
        if O.dry or os.environ.get("IW4X32_NO_START") == "1":      # the exact command and environment, for the tests
            keys = ("SteamAppId", "SteamGameId", "STEAM_COMPAT_DATA_PATH", "STEAM_COMPAT_CLIENT_INSTALL_PATH",
                    "STEAM_COMPAT_INSTALL_PATH", "STEAM_COMPAT_TOOL_PATHS", "STEAM_COMPAT_MOUNTS", "UMU_ID",
                    "PROTON_FORCE_LARGE_ADDRESS_AWARE")
            print("  env: " + " ".join(f"{k}={shlex.quote(env[k])}" for k in keys))
        say("starting " + ("vanilla IW4x" if vanilla else "IW4x-32") + " with xi's own Proton")
        return run([entry, "--verb=waitforexitandrun", "--", proton, "waitforexitandrun", exe] + args,
                   cwd=GAME, env=env)
    if not O.dry and os.environ.get("IW4X32_NO_START") != "1" and not shutil.which("wine"):
        say("ERROR: xi has no Proton here and wine is not installed (Debian/Ubuntu: sudo apt install wine)")
        return 1
    say("xi has no Proton here - starting with Wine"
        + (f" (prefix {os.environ['WINEPREFIX']})" if os.environ.get("WINEPREFIX") else ""))
    return run(["wine", exe] + args, cwd=GAME, env=dict(os.environ, SteamAppId=XI_APP_ID, SteamGameId=XI_APP_ID))


def start_game():
    """IW4x's iw4x.exe with IW4x-32's iw4x.dll next to it: with the game's own Proton in its own prefix, through the
    official launcher when Steam has not made those yet, or with Wine outside a Steam library. Never through Steam's
    Play / -applaunch: that starts Steam's iw4mp.exe, plain MW2. Without steam_appid.txt / SteamAppId Steam takes over
    and does the same. An xi game folder: xi's own iw4x.exe with xi's own Proton (xi_launch)."""
    args = start_args()
    if not os.path.isfile(G(X64_EXE)):
        say(f"ERROR: no {X64_EXE} in {GAME} - run ./IW4x-32.sh --setup")
        return 1
    if GAME and xi_folder() == os.path.realpath(GAME):
        return xi_launch()
    if not O.dry and not os.path.isfile(G("steam_appid.txt")):
        open(G("steam_appid.txt"), "w", newline="").write("10190\r\n")
    if "/steamapps/common/" not in GAME:                         # not a Steam library: plain Wine
        if not O.dry and os.environ.get("IW4X32_NO_START") != "1" and not shutil.which("wine"):
            say("ERROR: wine is not installed (Debian/Ubuntu: sudo apt install wine)")
            return 1
        say("starting IW4x-32 with Wine" + (f" (prefix {os.environ['WINEPREFIX']})" if os.environ.get("WINEPREFIX") else ""))
        return run(["wine", X64_EXE] + args, cwd=GAME, env=dict(os.environ, SteamAppId="10190", SteamGameId="10190"))
    appid, compat = steam_app()
    info = open(f"{compat}/config_info", errors="replace").read().splitlines() if compat and os.path.isfile(f"{compat}/config_info") else []
    proton = next((re.sub(r"/(files|dist)/share/fonts/?$", "", l) for l in info if re.search(r"/share/fonts/?$", l)), "")
    if not os.access(f"{proton}/proton", os.X_OK):
        launcher = None if O.direct else next((G(n) for n in ("iw4x-launcher",) if os.path.isfile(G(n))), None)
        if not launcher:
            say("Steam has not made MW2's Proton files yet: start 'Modern Warfare 2 - Multiplayer' once from Steam, "
                "close it, then start IW4x-32 again")
            return 1
        # --skip-remote: no file check, so IW4x-32's iw4x.dll stays in; the launcher finds a Proton and makes the prefix
        say("starting IW4x-32 with the official IW4x launcher (this game's own Proton is not set up yet)")
        O.detached = True
        extra = [x for a in args for x in ("--game-args", a)]
        return run([launcher, "--skip-remote", "--no-self-update", "--no-shortcuts", "--no-connect-protocol",
                    "--game-exe", X64_EXE] + extra, cwd=GAME)
    steam = steam_dirs()[0] if steam_dirs() else proton.split("/steamapps/common/")[0]
    say(f"starting IW4x-32 with {info[0] if info else 'Proton'} in the game's own prefix")
    env = dict(os.environ, STEAM_COMPAT_DATA_PATH=compat, STEAM_COMPAT_CLIENT_INSTALL_PATH=steam,
               SteamAppId=appid, SteamGameId=appid)
    return run([f"{proton}/proton", "run", G(X64_EXE)] + args, cwd=GAME, env=env)


def start_server(slots, cfg, label):
    if not os.path.isfile(G(X64_EXE)):
        say(f"ERROR: no {X64_EXE} in {GAME} - run ./IW4x-32.sh --setup")
        return 1
    if slots > 18 and sha(G("iw4x.dll")) != sha(F("iw4x.dll")):
        say("ERROR: IW4x-32 is not installed - run ./IW4x-32.sh --setup")
        return 1
    user = G("userraw")
    if not O.dry and not os.path.isfile(os.path.join(user, cfg)):
        os.makedirs(user, exist_ok=True)
        shutil.copy2(F(cfg), os.path.join(user, cfg))
        say(f"made userraw/{cfg} - set your server name and an rcon password there, then restart the server")
    sa = ["-dedicated", "-stdout", "+set", "net_port", O.port, "+exec", cfg, "+set", "sv_maxclients", str(slots),
          "+set", "party_maxplayers", str(slots), "+set", "party_enable", "0", "+map_rotate"]
    print(label)
    print(f"  game folder: {GAME}")
    print(f"  settings:    {os.path.join(user, cfg)}")
    print(f"  port:        {O.port} UDP - forward it on your router for players on the internet")
    print("  bots:        type  spawnBot 10  in the server console")
    if not O.dry and os.environ.get("IW4X32_NO_START") != "1" and not shutil.which("wine"):
        say("ERROR: wine is not installed (Debian/Ubuntu: sudo apt install wine)")
        return 1
    env = dict(os.environ, WINEPREFIX=os.environ.get("WINEPREFIX") or os.path.expanduser("~/.wine-iw4x32-server"),
               WINEDEBUG="-all")
    rc = run(["wine", X64_EXE] + sa, cwd=GAME, env=env)
    if not O.dry and os.environ.get("IW4X32_NO_START") != "1":
        say("the server stopped")
    return rc


def do_uninstall():
    if os.environ.get("IW4X32_YES") != "1":
        if not interactive():
            say("uninstall needs a yes: IW4X32_YES=1")
            return 1
        if not input("Uninstall IW4x-32 and put the official IW4x files back? [y/N] ").strip().lower().startswith("y"):
            say("nothing was changed")
            return 0
    if game_running():
        say("ERROR: close the game first")
        return 1
    if os.path.isfile(F("backup/iw4x.dll")):
        shutil.copy2(F("backup/iw4x.dll"), G("iw4x.dll"))      # a restore from backup/ only
        restore_v1_exe()
        say("the official IW4x files are back")
    else:
        say("no backup of the official iw4x.dll - the official IW4x launcher repairs it")
        if dll_info(G("iw4x.dll"))[1]:
            os.remove(G("iw4x.dll"))
        install_official()
    remove_shortcuts()
    say(f"IW4x-32 is uninstalled. You can delete the folder {KIT}")
    return 0


# ---- --self-test: this launcher's own logic, on a throwaway tree -----------------------------------------------------
def self_test():
    """python3 files/iw4x32.py --self-test - the launcher's own gates, run here: a fake Steam library, a fake game
    folder (Steam's own iw4mp.exe, never the pin), a fake official IW4x launcher that brings iw4x.exe (the pin) and a fake GitHub
    on localhost, always with IW4X32_NO_START=1, so no game, no Wine and no Proton is ever started and nothing outside
    the throwaway tree is touched. Every gate is also run against the bad case it exists to catch."""
    import http.server
    import threading
    t = tempfile.mkdtemp(prefix="iw4x32-selftest.")
    won = [0, 0]

    def gate(ok, what, out=""):
        print(("  ok   " if ok else "  FAIL ") + what, flush=True)
        won[0 if ok else 1] += 1
        if not ok and out:
            print("".join("       | " + l + "\n" for l in out.splitlines()[-15:]), end="")

    def rd(p):
        try:
            return open(p, "rb").read()
        except OSError:
            return None

    def fake_pe(machine, text):
        return (b"MZ" + b"\0" * 0x3a + (0x40).to_bytes(4, "little") + b"PE\0\0" + machine.to_bytes(2, "little")
                + b"\0" * 32 + text.encode())

    REV = built_for()                                     # the IW4x release our own dll is built for (its string)
    OFF = fake_pe(0x8664, f"OFFICIAL-DLL IW4x {REV}")     # what the fake official IW4x launcher installs (x64)
    EXE = fake_pe(0x8664, "IW4X-X64 pinned build")        # the stand-in IW4x iw4x.exe: its hash is the pin
    PIN = hashlib.sha256(EXE).hexdigest()
    kit = os.path.join(t, "kit")
    shutil.copytree(KIT, kit, ignore=shutil.ignore_patterns("__pycache__", "backup", "backup-x86", "mode.txt",
                                                            "state.json", "slots.txt"))
    for p in ("IW4x-32.sh", "files/iw4x32.py"):           # how git hands them out (100755)
        os.chmod(os.path.join(kit, p), 0o755)
    ours = os.path.join(kit, "files", "iw4x.dll")

    # ---- the kit itself: x64 only -----------------------------------------------------------------------------
    x86 = x86_files(KIT)
    planted = os.path.join(t, "planted")
    os.makedirs(os.path.join(planted, "files"))
    open(os.path.join(planted, "files", "old.dll"), "wb").write(fake_pe(0x14c, "32-bit"))
    open(os.path.join(planted, "files", "new.dll"), "wb").write(fake_pe(0x8664, "64-bit"))
    gate(not x86 and pe_machine(F("iw4x.dll")) == "x64" and x86_files(planted) == ["files/old.dll"],
         "x64: the kit carries no 32-bit PE file" + (f" (found: {', '.join(x86)})" if x86 else "")
         + f" - files/iw4x.dll is {pe_machine(F('iw4x.dll'))}; a planted 32-bit PE is found")

    steam, lib = os.path.join(t, "steam"), os.path.join(t, "lib")
    os.makedirs(os.path.join(steam, "steamapps"), exist_ok=True)
    open(os.path.join(steam, "steamapps", "libraryfolders.vdf"), "w").write(
        '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t}\n}\n' % lib)

    def fake_game(name, exe=None):
        g = os.path.join(lib, "steamapps", "common", name)
        os.makedirs(g, exist_ok=True)
        open(os.path.join(g, "iw4mp.exe"), "wb").write(b"STEAM'S OWN IW4MP")   # as Steam leaves it: never the pin
        if exe:
            open(os.path.join(g, "iw4x.exe"), "wb").write(exe)
        lch = os.path.join(g, "iw4x-launcher")
        open(lch, "w").write('#!/bin/sh\nprintf "%s\\n" "$*" >> "$PWD/launcher-args.txt"\n'
                             'cp "$FAKE_IW4X_DLL" "$PWD/iw4x.dll"\ncp "$FAKE_IW4X_EXE" "$PWD/iw4x.exe"\n')
        os.chmod(lch, 0o755)
        return g

    off_file = os.path.join(t, "official-iw4x.dll")
    open(off_file, "wb").write(OFF)
    exe_file = os.path.join(t, "official-iw4x.exe")
    open(exe_file, "wb").write(EXE)
    game = fake_game(MW2)

    # the fake GitHub: localhost only, its latest.json signed with a THROWAWAY key (the release key is never here)
    web = os.path.join(t, "web")
    os.makedirs(web, exist_ok=True)
    if not shutil.which("openssl"):
        print("self-test: no openssl to sign the fake releases - the update gates cannot run; no partial pass")
        return 1
    key = os.path.join(t, "test-key.pem")
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072", "-out", key],
                   check=True, capture_output=True)
    n_hex = subprocess.run(["openssl", "rsa", "-in", key, "-noout", "-modulus"], check=True,
                           capture_output=True, text=True).stdout.strip().split("=", 1)[1].lower()
    key2 = os.path.join(t, "test-key2.pem")             # the SECOND listed key: its signatures must be accepted too
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072", "-out", key2],
                   check=True, capture_output=True)
    n_hex2 = subprocess.run(["openssl", "rsa", "-in", key2, "-noout", "-modulus"], check=True,
                            capture_output=True, text=True).stdout.strip().split("=", 1)[1].lower()

    class Quiet(http.server.SimpleHTTPRequestHandler):
        def log_message(self, *a):
            pass
    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), lambda *a: Quiet(*a, directory=web))
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    url = f"http://127.0.0.1:{srv.server_address[1]}"

    def gen(d, version, wrong=None, **over):
        root = os.path.join(web, d)
        files = {}
        for dp, _, fns in os.walk(root):
            for fn in fns:
                q = os.path.relpath(os.path.join(dp, fn), root).replace(os.sep, "/")
                files[q] = hashlib.sha256(open(os.path.join(root, q), "rb").read()).hexdigest()
        if wrong:
            files[wrong] = "0" * 64
        j = {"version": version, "iw4x": REV, "official": {X64_EXE: PIN},
             "base_url": f"{url}/{d}/", "files": files, "legacy": []}
        j.update(over)
        return j

    def sign(data, k):
        sig = subprocess.run(["openssl", "dgst", "-sha256", "-sign", k], input=data, check=True,
                             capture_output=True).stdout
        open(os.path.join(web, "latest.json.sig"), "wb").write(base64.b64encode(sig))

    def publish(d, version, wrong=None, **over):
        j = gen(d, version, wrong)
        j.update(over)
        json.dump(j, open(os.path.join(web, "latest.json"), "w"))
        sign(open(os.path.join(web, "latest.json"), "rb").read(), key)

    def run_kit(*args, k=None, env=None, keys=None):
        e = dict(os.environ, IW4X32_GAME=game, IW4X32_STEAM=steam, IW4X32_UPDATE_URL=f"{url}/latest.json",
                 IW4X32_LAUNCHER_RELEASE_URL=f"{url}/none", IW4X32_NO_START="1", IW4X32_YES="1",
                 IW4X32_NO_MENU="1", IW4X32_TEST_RELEASE_KEY=",".join(keys if keys is not None else [f"{n_hex}:10001"]),
                 IW4X32_TEST_X64_EXE_SHA=PIN,
                 FAKE_IW4X_DLL=off_file, FAKE_IW4X_EXE=exe_file, XDG_DATA_HOME=os.path.join(t, "xdg"),
                 IW4X32_DESKTOP_DIR=os.path.join(t, "desktop"))
        e.update(env or {})
        r = subprocess.run([sys.executable, os.path.join(k or kit, "files", "iw4x32.py"), *args], env=e,
                           capture_output=True, text=True, input="", timeout=180)
        return r.stdout + r.stderr, r.returncode

    def tree(d):
        return {os.path.relpath(os.path.join(dp, f), d): sha(os.path.join(dp, f))
                for dp, _, fns in os.walk(d) for f in fns}

    publish_dir = os.path.join(web, "rel0")
    shutil.copytree(kit, publish_dir)
    publish("rel0", installed_version(kit))

    # ---- setup: the x64 iw4x.dll next to IW4x's iw4x.exe ------------------------------------------------------------
    out, rc = run_kit("--setup", game, "--play", env={"IW4X32_GAME": ""})
    gk = os.path.join(game, "IW4x-32")
    gate(rc == 0 and sha(os.path.join(game, "iw4x.dll")) == sha(ours) and pe_machine(os.path.join(game, "iw4x.dll")) == "x64"
         and rd(os.path.join(gk, "files", "backup", "iw4x.dll")) == OFF and "command:" in out
         and "--skip-launch" in open(os.path.join(game, "launcher-args.txt")).read(),
         "x64: the kit installs the x64 iw4x.dll next to IW4x's iw4x.exe", out)
    cmd = " ".join(l for l in out.splitlines() if "command:" in l)
    gate("iw4x.exe" in cmd and "iw4mp" not in cmd and "applaunch" not in cmd and "rungameid" not in cmd,
         "x64: what starts is IW4x's iw4x.exe, never Steam's plain MW2", out)
    gate(rd(os.path.join(game, "iw4x.exe")) == EXE and rd(os.path.join(game, "iw4mp.exe")) == b"STEAM'S OWN IW4MP",
         "x64: iw4x.exe comes from the official launcher, Steam's iw4mp.exe is untouched")
    kit = gk                                              # the installed copy from here on

    # ---- an unknown iw4x.exe: nothing changed, nothing of ours started ---------------------------------------------
    g2 = fake_game(MW2 + "-other", exe=fake_pe(0x8664, "IW4X-X64 some other build"))
    shutil.copy2(off_file, os.path.join(g2, "iw4x.dll"))
    before = tree(g2)
    out, rc = run_kit("--setup", g2, "--play", k=gk, env={"IW4X32_GAME": ""})
    # the same kit already in that folder (a new IW4x after the install): every start refuses, nothing changes
    shutil.rmtree(os.path.join(g2, "IW4x-32"), ignore_errors=True)
    shutil.copytree(gk, os.path.join(g2, "IW4x-32"), ignore=shutil.ignore_patterns("backup", "backup-x86"))
    before2 = tree(g2)
    out2, rc2 = run_kit("--play", k=os.path.join(g2, "IW4x-32"), env={"IW4X32_GAME": g2})
    gate(rc != 0 and rc2 != 0 and "unknown hash" in out and "unknown hash" in out2 and "command:" not in out + out2
         and not os.path.isdir(os.path.join(g2, "IW4x-32", "files", "backup"))
         and tree(g2) == before2 and {p: h for p, h in before2.items() if not p.startswith("IW4x-32")} == before
         and sha(os.path.join(g2, "iw4x.dll")) != sha(ours),
         "x64: an unknown iw4x.exe hash changes nothing and starts nothing of ours", out + out2)
    out, rc = run_kit("--play", k=gk)
    gate(rc == 0 and "command:" in out, "control: the pinned iw4x.exe still starts")

    # ---- an old 32-bit kit folder: official files back, then the x64 layout, and the game starts ------------------
    g3 = fake_game(MW2 + "-x86")
    shutil.copytree(gk, os.path.join(g3, "IW4x-32"), ignore=shutil.ignore_patterns("backup", "backup-x86", "state.json"))
    k3 = os.path.join(g3, "IW4x-32")
    old_ours = fake_pe(0x14c, "IW4x-32 r5510-244 iw4x32 32-bit")
    old_off = fake_pe(0x14c, "OFFICIAL-DLL IW4x r5510 32-bit")
    open(os.path.join(g3, "iw4x.dll"), "wb").write(old_ours)
    open(os.path.join(g3, "iw4x.exe"), "wb").write(fake_pe(0x14c, "OFFICIAL-EXE 32-bit"))
    os.makedirs(os.path.join(k3, "files", "backup"))
    open(os.path.join(k3, "files", "backup", "iw4x.dll"), "wb").write(old_off)
    open(os.path.join(k3, "files", "backup", "iw4x.exe"), "wb").write(b"OFFICIAL-EXE")
    open(os.path.join(k3, "files", "iw4x-native"), "wb").write(b"#!/bin/sh\n")
    out, rc = run_kit("--play", k=k3, env={"IW4X32_GAME": g3})
    gate(rc == 0 and "command:" in out and sha(os.path.join(g3, "iw4x.dll")) == sha(ours)
         and rd(os.path.join(k3, "files", "backup-x86", "iw4x.dll")) == old_off
         and rd(os.path.join(k3, "files", "backup-x86", "iw4x.exe")) == b"OFFICIAL-EXE"
         and rd(os.path.join(g3, "iw4x.exe")) == EXE
         and not os.path.exists(os.path.join(k3, "files", "iw4x-native"))
         and rd(os.path.join(k3, "files", "backup", "iw4x.dll")) == OFF,
         "x64: an old 32-bit kit folder is migrated and the game still starts", out)

    # ---- vanilla / repair --------------------------------------------------------------------------------------
    out, rc = run_kit("--vanilla", k=gk)
    gate(rd(os.path.join(game, "iw4x.dll")) == OFF, "vanilla: the official x64 dll is back", out)
    out, rc = run_kit("--play", k=gk)
    gate(sha(os.path.join(game, "iw4x.dll")) == sha(ours) and "putting IW4x-32 back" in out,
         "repair: IW4x-32 puts itself back after vanilla")

    # ---- self-update ---------------------------------------------------------------------------------------------
    rel = os.path.join(web, "rel99")
    shutil.copytree(gk, rel, ignore=shutil.ignore_patterns("backup", "backup-x86", "mode.txt", "state.json", "slots.txt"))
    readme = open(os.path.join(rel, "README.txt"), encoding="utf-8", errors="replace").read()
    open(os.path.join(rel, "README.txt"), "w", newline="").write(readme.replace(installed_version(gk), "v9.99-" + REV, 1))
    open(os.path.join(rel, "files", "CHANGES.txt"), "a", newline="").write("changed\r\n")
    open(os.path.join(rel, "IW4x-32.sh"), "a").write("# v9.99\n")
    os.chmod(os.path.join(gk, "IW4x-32.sh"), 0o644)       # an install that lost the script's exec bit
    publish("rel99", "v9.99-" + REV, wrong="files/CHANGES.txt")
    out, rc = run_kit("--play", k=gk)
    gate("download check failed" in out and installed_version(gk) != "v9.99-" + REV and "command:" in out,
         "update: a download with the wrong SHA-256 changes nothing and the game starts")
    publish("rel99", "v9.99-" + REV)
    out, rc = run_kit("--play", k=gk)
    gate("v9.99-" + REV in out and installed_version(gk) == "v9.99-" + REV and "command:" in out,
         "update: a signed release updates the kit")
    gate(os.access(os.path.join(gk, "IW4x-32.sh"), os.X_OK) and os.access(os.path.join(gk, "files", "iw4x32.py"), os.X_OK),
         "update: the scripts keep their exec bits too")
    gate(not os.access(os.path.join(gk, "files", "CHANGES.txt"), os.X_OK),
         "control: the exec-bit rule is not \"everything 755\" - a text file stays non-executable")
    out, rc = run_kit("--play", k=gk)
    gate("downloading" not in out and "command:" in out, "update: a second run downloads nothing")
    publish("rel0", "v1.0-" + REV)
    out, rc = run_kit("--play", k=gk)
    gate("not downgrading" in out and installed_version(gk) == "v9.99-" + REV and "downloading" not in out,
         "update: an older signed release is never installed (no downgrade)")
    publish("rel99", "v9.99-" + REV)
    os.remove(os.path.join(web, "latest.json.sig"))
    out, rc = run_kit("--play", k=gk)
    gate("update refused" in out and "command:" in out, "update: an unsigned release is refused and the game starts anyway")
    publish("rel99", "v9.100-" + REV)
    j = open(os.path.join(web, "latest.json"), "rb").read()
    open(os.path.join(web, "latest.json"), "wb").write(j.replace(b"v9.100", b"v9.101", 1))
    out, rc = run_kit("--play", k=gk)
    gate("not signed by the IW4x-32 release key" in out and installed_version(gk) == "v9.99-" + REV,
         "update: a manifest changed after signing is refused")

    # ---- the hardening (security review M2 + M3): every gate on a validly signed manifest that only the rule
    # under test breaks - so "signed but refused" cannot be an accidental signature failure. Releases here run
    # from v9.100 up; the trees under web/ are cut so their README line 1 matches the version they claim.
    def ver_tree(d, version, wrong=None):
        """a copy of rel99 under web/ whose README.txt line 1 says <version> (what update_kit lands the kit on)"""
        root = os.path.join(web, d)
        shutil.copytree(os.path.join(web, "rel99"), root)
        r = open(os.path.join(root, "README.txt"), encoding="utf-8", errors="replace").read()
        open(os.path.join(root, "README.txt"), "w", newline="").write(r.replace("v9.99-" + REV, version, 1))
        if wrong:
            open(os.path.join(root, "files", "CHANGES.txt"), "a", newline="").write("changed\r\n")
        return root

    def pub(j, sig_key=None, keys=None):
        """publish the given manifest signed by sig_key (throwaway key 1 default); keys = the listed keys"""
        json.dump(j, open(os.path.join(web, "latest.json"), "w"))
        sign(open(os.path.join(web, "latest.json"), "rb").read(), sig_key or key)
        return run_kit("--play", k=gk, keys=keys)

    def bad_manifest(mutate, version="v9.100-" + REV, sig_key=None, keys=None):
        j = gen("rel99", version)
        mutate(j)
        return pub(j, sig_key, keys)

    for name, mkey in (("a ../ path", "../escaped.txt"), ("an absolute path", "/tmp/iw4x32-escape.txt"),
                       ("a backslash path", "files\\iw4x.dll"), ("a drive-letter path", "C:\\evil.dll"),
                       ("a legacy entry outside the kit", None)):
        def plant(j, k=mkey):
            if k is None:
                j["legacy"] = ["../shim.py"]
            else:
                j["files"][k] = "0" * 64
        out, rc = bad_manifest(plant)
        gate("a path outside the kit" in out and "update refused" in out and "downloading" not in out
             and "command:" in out and installed_version(gk) == "v9.99-" + REV
             and not os.path.exists(os.path.join(os.path.dirname(gk), "escaped.txt")),
             f"update: a manifest path outside the kit is refused ({name})")
    out, rc = bad_manifest(lambda j: j.update(base_url="https://evil.example.com/iw4x-32/"))
    gate("foreign base_url" in out and "update refused" in out and "downloading" not in out
         and "command:" in out and installed_version(gk) == "v9.99-" + REV,
         "update: a manifest with a foreign base_url is refused")
    out, rc = bad_manifest(lambda j: j.update(base_url=j["base_url"].replace("http://127.0.0.1",
                                                                             "https://127.0.0.1", 1)))
    gate("foreign base_url" in out and "update refused" in out and "command:" in out,
         "update: a manifest whose base_url is not the pinned host is refused (the https pin is enforced)")
    past = datetime.now(timezone.utc) - timedelta(days=1)
    out, rc = bad_manifest(lambda j: j.update(expires=past.isoformat()))
    gate("the update information is out of date" in out and "update refused" in out
         and "downloading" not in out and "command:" in out and installed_version(gk) == "v9.99-" + REV,
         "update: an expired manifest is refused and the game starts")
    # releases v9.101 .. v9.105 all install: the expiry, replay-floor and key-list rules must NOT refuse them
    ver_tree("rel101", "v9.101-" + REV)
    out, rc = pub(gen("rel101", "v9.101-" + REV, expires=(datetime.now(timezone.utc) + timedelta(days=45)).isoformat()))
    gate("update refused" not in out and installed_version(gk) == "v9.101-" + REV and "command:" in out,
         "update: a manifest with expires in the future installs (control: the expiry gate is not always-refuse)")
    floor = datetime.now(timezone.utc) - timedelta(days=30)
    ver_tree("rel102", "v9.102-" + REV)
    out, rc = pub(gen("rel102", "v9.102-" + REV, issued=(floor + timedelta(days=5)).isoformat()))
    gate("update refused" not in out and installed_version(gk) == "v9.102-" + REV,
         "control: the first issued is accepted")
    out, rc = bad_manifest(lambda j: j.update(issued=floor.isoformat()), version="v9.103-" + REV)
    gate("before what this IW4x-32 last installed" in out and "update refused" in out
         and "downloading" not in out and "command:" in out and installed_version(gk) == "v9.102-" + REV,
         "update: a manifest older than the installed kit's issued is refused")
    # the key list: a signature from the SECOND listed key is accepted; one from a key nobody listed is not
    ver_tree("rel104", "v9.104-" + REV)
    out, rc = pub(gen("rel104", "v9.104-" + REV), sig_key=key2, keys=[f"{n_hex}:10001", f"{n_hex2}:10001"])
    gate("update refused" not in out and installed_version(gk) == "v9.104-" + REV and "command:" in out,
         "update: a manifest signed by the second listed key is accepted")
    key3 = os.path.join(t, "test-key3.pem")             # a third throwaway key that is NOT on the list
    subprocess.run(["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:3072", "-out", key3],
                   check=True, capture_output=True)
    out, rc = pub(gen("rel104", "v9.105-" + REV), sig_key=key3, keys=[f"{n_hex}:10001", f"{n_hex2}:10001"])
    gate("not signed by the IW4x-32 release key" in out and installed_version(gk) == "v9.104-" + REV
         and "command:" in out,
         "update: a manifest signed by an unlisted key is refused (control: the key list is enforced)")

    # ---- uninstall ---------------------------------------------------------------------------------------------
    out, rc = run_kit("--uninstall", k=gk)
    gate(rc == 0 and rd(os.path.join(game, "iw4x.dll")) == OFF, "uninstall: the official x64 dll is back", out)

    # ---- an update that breaks off half way: the version marker is not in yet, so the next start does it again --------
    ver_tree("rel106", "v9.106-" + REV, wrong=True)
    stuck, kept = os.path.join(gk, "files", "CHANGES.txt"), os.path.join(t, "changes-kept.txt")
    os.replace(stuck, kept)
    os.makedirs(os.path.join(stuck, "in-the-way"))        # a folder of that name: this one file cannot be swapped in
    out, rc = pub(gen("rel106", "v9.106-" + REV))
    half = installed_version(gk)
    shutil.rmtree(stuck)
    os.replace(kept, stuck)
    out2, rc = pub(gen("rel106", "v9.106-" + REV))
    gate(half == "v9.104-" + REV and installed_version(gk) == "v9.106-" + REV and rd(stuck).endswith(b"changed\r\n"),
         "update: one that breaks off half way does not count as installed, the next start finishes it",
         f"after the broken one: {half}\n" + out + out2)

    # ---- closing what a crash left behind: never a server hosted on this PC, nor Wine's helpers it needs -------------
    global GAME
    old, GAME, procs = GAME, game, {}
    def stand_in(who, name, prefix, script="read x"):     # a shell under another name, waiting for its input to end
        exe = os.path.join(t, "ps-" + who, name)
        os.makedirs(os.path.dirname(exe))
        shutil.copy2(os.path.realpath("/bin/sh"), exe)
        procs[who] = subprocess.Popen([exe, "-c", script], stdin=subprocess.PIPE,
                                      env={"WINEPREFIX": os.path.join(t, prefix), "SteamAppId": "10190"})
    try:
        stand_in("wineserver of the game", "wineserver", "pfx-game")
        stand_in("wineserver of the server", "wineserver", "pfx-server")
        stand_in("helper of the server", "services.exe", "pfx-server")
        stand_in("server", "iw4x.exe", "pfx-server", "read x; : -dedicated")
        time.sleep(0.3)
        seen = {pid for pid, _ in leftovers()}
        hit = sorted(w for w, p in procs.items() if p.pid in seen)
        gate(hit == ["wineserver of the game"],
             "leftovers: the game's own wineserver is closed, a hosted server and its Wine helpers are not", str(hit))
    finally:
        GAME = old
        for p in procs.values():
            p.kill()
            p.wait()

    print(f"\nself-test: {won[0]} passed, {won[1]} failed  (tree: {t})")
    srv.shutdown()
    if won[1] == 0:
        shutil.rmtree(t, ignore_errors=True)
    return 0 if won[1] == 0 else 1


def main():
    global GAME
    parse(sys.argv[1:])
    if not os.path.isfile(F("iw4x.dll")):
        # only IW4x-32.sh was downloaded (or the zip was not fully extracted): get the rest of the release
        say("getting IW4x-32 from GitHub ...")
        update_kit(get_manifest(timeout=30))
    migrated = migrate_legacy()
    GAME = os.environ.get("IW4X32_GAME") or (os.path.dirname(KIT) if is_game(os.path.dirname(KIT)) else None)
    if not GAME:
        x = xi_folder()                               # xi's game folder (its state.json record, then ~/Games/IW4x)
        if x:
            GAME = x
            say(f"IW4x-32 found the xi game folder: {GAME}")
    if O.setup or not GAME:
        if not do_setup():
            return 1
        if O.setup and not O.mode:
            return 0
    elif not os.path.isfile(F("backup/iw4x.dll")) and sha(G("iw4x.dll")) != sha(F("iw4x.dll")):
        if not install_here():                    # the kit is in the game folder but was never installed
            return 1
    elif migrated:
        make_shortcuts()
    if O.mode == "fix":
        return do_fix()
    mode = O.mode or select_mode()
    while mode == "fix":                                 # [4] in the menu: clean up, then the menu again
        do_fix()
        mode = select_mode()
    O.mode = mode
    if mode == "vanilla":
        restore_official()
        if O.dry or os.environ.get("IW4X32_NO_START") == "1":
            say("starting vanilla IW4x " + (iw4x_version() or ""))
            return 0

        if GAME and xi_folder() == os.path.realpath(GAME):
            def vanilla():                            # xi folder: the official dll is back (restore_official above),
                say(f"starting vanilla IW4x {iw4x_version() or ''} - xi's own iw4x.exe, started directly"
                    " (never through the official IW4x launcher)")
                return xi_launch(vanilla=True)
            return play(vanilla)

        def vanilla():
            remote = remote_due()
            say(f"starting vanilla IW4x {iw4x_version() or ''} (the official IW4x launcher"
                + (" updates it first) ..." if remote else ", no online check - it checked less than 15 min ago) ..."))
            t0 = time.time()
            r = run_launcher([], remote)
            O.detached = time.time() - t0 < 20          # it started the game and did not wait for it
            return 0 if r is not None else 1
        return play(vanilla)
    if mode == "vanilla-server":
        if not O.dry:
            restore_official()
        return start_server(18, "server_vanilla.cfg", "IW4x server - vanilla, 18 players")
    if mode == "uninstall":
        return do_uninstall()
    if not O.dry:
        do_update()
    else:
        check_exe(None)
    if mode == "server":
        slots = ask_slots(read_slots())
        say("everybody who joins needs IW4x-32 v3.7 or newer")
        return start_server(slots, "server_iw4x32.cfg", f"IW4x-32 server - {slots} players")
    say(version_status())
    return play(start_game)


if __name__ == "__main__":
    try:
        rc = main()
    except KeyboardInterrupt:
        rc = 130
    except UnknownExe as e:
        say(f"ERROR: {e}")
        rc = 1
    except Exception as e:
        say(f"ERROR: {e}")
        rc = 1
        if GAME and O.mode in (None, "iw4x32") and sha(G(X64_EXE)) == X64_EXE_SHA:
            say("starting the game anyway")
            try:
                rc = start_game()
            except Exception:
                pass
    if O.warned and interactive():
        time.sleep(5)                                   # let a warning be read before a terminal window closes
    if rc and interactive():
        wait_close()
    sys.exit(rc)
