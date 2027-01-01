#!/usr/bin/env bash
# kit_test.sh - run the kit's launchers (files/iw4x32.py, and files/iw4x32.ps1 under pwsh) against a fake Steam
# library, a fake game folder, a fake official IW4x launcher and a local "GitHub" - no network, no real game,
# nothing installed anywhere outside the test tree. x64 only: the fake game is a folder as Steam leaves it, with
# Steam's own iw4mp.exe; the pinned file is the iw4x.exe the fake official launcher installs. The pin comes from
# IW4X32_TEST_X64_EXE_SHA (honoured only for a http://127.0.0.1: update URL) and the fake manifest's "official" block. Both launchers go through the same cases:
#   setup from an extracted zip: finds MW2 in Steam, copies the kit to <game>/IW4x-32, the official launcher installs
#   IW4x, the official dll is backed up, our x64 iw4x.dll goes in next to IW4x's iw4x.exe, and that is what starts;
#   a second start changes nothing; the IW4x launcher putting the official dll back is repaired; an unknown
#   iw4x.exe hash changes nothing and starts nothing of ours; an old 32-bit kit folder is migrated (official files
#   back, 32-bit copies to files/backup-x86/) and the game still starts; the kit carries no 32-bit PE file;
#   server (port, the kit's PLAYERS slots - what files/iw4x.dll is built for - userraw cfg, never wider than the
#   dll); vanilla puts the official dll back; a new release updates the kit (legacy shims skipped), a second run
#   downloads nothing, an older one is refused (no downgrade); a download with a wrong SHA-256 changes nothing and
#   the game still starts; latest.json unsigned or changed after signing is refused; the hardening (security review
#   M2 + M3): a signed manifest whose files/legacy path leaves the kit folder is refused, a foreign (non-GitHub or
#   non-https) base_url is refused, an "expires" in the past is refused and the game starts, a manifest issued
#   before what the kit last installed is refused, and a release signed by the SECOND listed release key is
#   accepted; an older copy of the kit hands
#   over to the newer one in the game folder; versions (built-for x from our dll, your IW4x y from the official
#   one): a newer y stays, an older y is updated by the official launcher (at most every 15 min); the official
#   launcher gets the official dll and --skip-remote when it checked online recently; a v2.0 folder is migrated
#   through its old entry point (iw4x32_update.py / .ps1); uninstall; --fix closes a crashed game's leftovers (py);
#   only the launcher script downloaded (bootstrap); xi: IW4x's own installer - a game folder xi made is found
#   through xi's state.json record (and the default folders), listed beside a Steam copy, never touched by the
#   old IW4x launcher, started with xi's own Proton (py) / directly (ps1), repaired and uninstalled like any
#   other, and nothing under its .xi/ is written (KIT_XI block at the end of each launcher's cases).
# Usage: bash iw4x32/tools/kit_test.sh [py|ps1]...      (default: both; test tree left under .scratch/)
set -uo pipefail
KIT_SRC=${KIT_SRC:-iw4x32/release}
IMPLS=("$@"); [ ${#IMPLS[@]} = 0 ] && IMPLS=(py ps1)
mkdir -p .scratch
T=$(mktemp -d "$PWD/.scratch/kit-test.XXXX")
PASS=0; FAIL=0
ok() { PASS=$((PASS + 1)); echo "  ok   $*"; }
bad() { FAIL=$((FAIL + 1)); echo "  FAIL $*"; }
has() { grep -qF -- "$2" "$1" && ok "$3" || { bad "$3 (no '$2' in output)"; sed 's/^/       | /' "$1" | tail -15; }; }
hasnt() { grep -qF -- "$2" "$1" && { bad "$3 ('$2' in output)"; sed 's/^/       | /' "$1" | tail -15; } || ok "$3"; }
same() { [ "$(cat "$1" 2>/dev/null | sha256sum)" = "$(cat "$2" 2>/dev/null | sha256sum)" ] && ok "$3" || bad "$3"; }
sha() { printf %s "$1" | sha256sum | cut -d' ' -f1; }
# x = the IW4x release our dll is built for (its strings say "IW4x-32 rNNNN-N"); the fake official dll says the same
X=$(grep -aoE 'IW4x-32 r[0-9]{4,}-[0-9]+|IW4x \(?r[0-9]{4,}' "$KIT_SRC/files/iw4x.dll" | head -1 | grep -oE 'r[0-9]+' | head -1)
[ -n "$X" ] || { echo "no IW4x version in $KIT_SRC/files/iw4x.dll"; exit 1; }
OFF="OFFICIAL-DLL IW4x $X"; export FAKE_OFF=$OFF
# fake_pe <file> <machine-hex> <text>: a stand-in PE file pe_machine() can read (0x8664 = x64, 0x14c = x86)
fake_pe() { python3 - "$1" "$2" "$3" <<'EOF'
import sys
mach = int(sys.argv[2], 16)
body = (b"MZ" + b"\0" * 0x3a + (0x40).to_bytes(4, "little") + b"PE\0\0" + mach.to_bytes(2, "little")
        + b"\0" * 32 + sys.argv[3].encode())
open(sys.argv[1], "wb").write(body)
EOF
}
# the PE machine of a file, from its COFF header: what "the kit carries no 32-bit PE file" is checked with
pe_machine() { python3 - "$1" <<'EOF'
import struct, sys
try:
    d = open(sys.argv[1], "rb").read(0x1000)
    off = struct.unpack_from("<I", d, 0x3c)[0]
    print(hex(struct.unpack_from("<H", d, off + 4)[0]) if d[:2] == b"MZ" and d[off:off + 4] == b"PE\0\0" else "-")
except Exception:
    print("-")
EOF
}

# ---- the local "GitHub" -------------------------------------------------------------------------------------------
# every launcher gets its own release folder ($T/<impl>/web): the scenarios rewrite the releases they serve
# (7u6 copies the installed README back over rel99, mk_ver rebuilds dirs), and one section must not leave the
# other one a rel99 whose README no longer says v9.9 - the whole ps1 update chain keys off that file.
python3 -u -m http.server 0 --bind 127.0.0.1 --directory "$T" > "$T/http.log" 2>&1 &
HTTP=$!; trap 'kill $HTTP 2>/dev/null' EXIT
for _ in $(seq 50); do PORT=$(grep -o 'port [0-9]*' "$T/http.log" | cut -d' ' -f2); [ -n "$PORT" ] && break; sleep 0.1; done
BASE=http://127.0.0.1:$PORT
# the launchers take an update only from a latest.json signed with a release key: two throwaway keys here - one
# listed and the key of a release that must be refused; both are handed to the launchers as IW4X32_TEST_RELEASE_KEY
# (comma separated, honoured only for a localhost update URL - this fake GitHub). Everything below signs with
# key 1 unless said otherwise.
KEY=$T/release-test.pem
KEY2=$T/release-test2.pem
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$KEY" 2>/dev/null
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$KEY2" 2>/dev/null
MOD1="$(openssl rsa -in "$KEY" -noout -modulus 2>/dev/null | cut -d= -f2 | tr 'A-F' 'a-f'):10001"
MOD2="$(openssl rsa -in "$KEY2" -noout -modulus 2>/dev/null | cut -d= -f2 | tr 'A-F' 'a-f'):10001"
export IW4X32_TEST_RELEASE_KEY="$MOD1"
sign() {       # sign [file] [key]: writes <file>.sig (base64, RSA-3072 PKCS#1 v1.5 SHA-256), throwaway key 1 default
    local f=${1:-$WEB/latest.json} k=${2:-$KEY}
    openssl dgst -sha256 -sign "$k" "$f" | base64 -w0 > "$f.sig"
}
manifest() {   # manifest <dir under web> <version> [file-with-wrong-hash]: writes $WEB/latest.json (+ its .sig)
    python3 - "$WEB" "$1" "$2" "${3:-}" "$URL" <<'EOF'
import hashlib, json, os, sys
web, d, ver, wrong, url = sys.argv[1:]
root = os.path.join(web, d)
files = {}
for dp, dn, fn in os.walk(root):
    for n in fn:
        p = os.path.relpath(os.path.join(dp, n), root).replace(os.sep, "/")
        files[p] = hashlib.sha256(open(os.path.join(dp, n), "rb").read()).hexdigest()
if wrong:
    files[wrong] = "0" * 64
off = {"iw4x.exe": os.environ["FAKE_PIN"]}      # x64: the manifest pins IW4x's x64 iw4x.exe it is made for
json.dump({"version": ver, "iw4x": os.environ["FAKE_OFF"].split()[-1], "official": off, "base_url": f"{url}/{d}/", "files": files,
           "legacy": ["iw4x32_update.ps1", "iw4x32_update.py", "files/iw4x.dll"]}, open(os.path.join(web, "latest.json"), "w"))
EOF
    sign
}

# menu_keys <kit> <out> <keys> [args]: the start menu in a real terminal (a pty), those keys pressed one by one
menu_keys() {
    local k=$1 out=$2 keys=$3; shift 3
    if [ "$IMPL" = py ]; then set -- python3 "$k/files/iw4x32.py" "$@"; else set -- "$PWSH" -NoProfile -File "$k/files/iw4x32.ps1" "$@"; fi
    MENU_KEYS=$keys TERM=xterm IW4X32_GAME="$GAME" IW4X32_NO_MENU=0 IW4X32_NO_START=1 python3 - "$out" "$@" <<'EOF'
import fcntl, os, pty, re, select, struct, sys, termios, time
out, cmd, keys = sys.argv[1], sys.argv[2:], list(os.environ["MENU_KEYS"])
pid, fd = pty.fork()
if pid == 0:
    fcntl.ioctl(0, termios.TIOCSWINSZ, struct.pack("HHHH", 40, 100, 0, 0))    # a real window's size: bars and all
    os.execvp(cmd[0], cmd)
buf, seen, end = b"", 0, time.time() + 60
while time.time() < end:
    if select.select([fd], [], [], 0.2)[0]:
        try:
            d = os.read(fd, 65536)
        except OSError:
            break
        if not d:
            break
        buf += d
        if b"\x1b[6n" in d:
            os.write(fd, b"\x1b[1;1R")             # pwsh asks the terminal where its cursor is
    asked = len(re.findall(rb"\] Renderer: ", re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b"", buf)))   # the menu, and each renderer change
    if keys and asked > seen:
        seen = asked
        time.sleep(0.5)
        os.write(fd, keys.pop(0).encode())
    if b"Press Enter to close" in buf:
        os.write(fd, b"\r")
try:
    os.kill(pid, 9)
except OSError:
    pass
t = re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]|\x1b[=>]", b"", buf).replace(b"\r", b"")
open(out, "wb").write(t)
EOF
}

# ---- the kit as a player extracts it --------------------------------------------------------------------------------
KIT0=$T/kit0
cp -a "$KIT_SRC" "$KIT0"
find "$KIT0" -name __pycache__ -prune -exec rm -rf {} +

fake_game() {   # fake_game <dir>: a Steam MW2 folder as Steam leaves it (no IW4x yet) + the official IW4x launcher
    # Steam's own iw4mp.exe is NOT the pinned file: IW4x's iw4x.exe is, and only the official launcher brings it
    mkdir -p "$1"; printf 'STEAM-OWN-IW4MP' > "$1/iw4mp.exe"
    cat > "$1/iw4x-launcher" <<'EOF'
#!/bin/sh
printf '%s | dll: %s\n' "$*" "$(head -c 40 "$PWD/iw4x.dll" 2>/dev/null | tr -d '\0')" >> "$PWD/launcher-args.txt"
[ -n "$FAKE_OFFLINE" ] && exit 1
printf '%s' "${FAKE_IW4X_DLL:-$FAKE_OFF}" > "$PWD/iw4x.dll"
cp "$FAKE_EXE" "$PWD/iw4x.exe"
EOF
    chmod +x "$1/iw4x-launcher"
}
fake_pe "$T/iw4x-x64.exe" 8664 "IW4x's own x64 game"; fake_pe "$T/iw4x-other.exe" 8664 "another x64 game"
export FAKE_EXE=$T/iw4x-x64.exe
PIN=$(sha256sum "$FAKE_EXE" | cut -d' ' -f1); export FAKE_PIN=$PIN IW4X32_TEST_X64_EXE_SHA=$PIN

for IMPL in "${IMPLS[@]}"; do
    echo "== $IMPL"
    PWSH=$(command -v pwsh || ls "$HOME/.local/bin/pwsh" /opt/microsoft/powershell/7/pwsh 2>/dev/null | head -1)
    if [ "$IMPL" = ps1 ] && [ -z "$PWSH" ]; then bad "pwsh is not installed - the .ps1 was not tested"; continue; fi
    R=$T/$IMPL; mkdir -p "$R"
    WEB=$R/web; mkdir -p "$WEB/iw4x"; URL=$BASE/$IMPL/web    # this launcher's own fake GitHub (see above)
    # release v2.0 = this kit; release v9.9-rX (the new version format) = this kit with a new README line 1 and a changed CHANGES.txt
    cp -a "$KIT0" "$WEB/rel20"
    cp -a "$KIT0" "$WEB/rel99"
    sed -i "1s/v[0-9.]*\(-r[0-9]*\)\?/v9.9-$X/" "$WEB/rel99/README.txt"; printf 'new\r\n' >> "$WEB/rel99/files/CHANGES.txt"
    STEAM=$R/steam; LIB=$R/lib; GAME="$LIB/steamapps/common/Call of Duty Modern Warfare 2"
    mkdir -p "$STEAM/steamapps"
    printf '"libraryfolders"\n{\n\t"0"\n\t{\n\t\t"path"\t\t"%s"\n\t\t"apps"\n\t\t{\n\t\t\t"10190"\t\t"123"\n\t\t}\n\t}\n}\n' "$LIB" \
        > "$STEAM/steamapps/libraryfolders.vdf"
    fake_game "$GAME"
    # the game's Proton prefix and the Proton that made it (what Steam leaves after MW2 ran once)
    mkdir -p "$LIB/steamapps/compatdata/10190/pfx" "$LIB/steamapps/common/Proton 9.0/files/share/fonts"
    printf '#!/bin/sh\n' > "$LIB/steamapps/common/Proton 9.0/proton"; chmod +x "$LIB/steamapps/common/Proton 9.0/proton"
    printf 'Proton 9.0\n%s\n' "$LIB/steamapps/common/Proton 9.0/files/share/fonts/" > "$LIB/steamapps/compatdata/10190/config_info"
    cp -a "$KIT0" "$R/download"; rm -f "$R/download/iw4x32_update.ps1" "$R/download/iw4x32_update.py"
    export IW4X32_STEAM=$STEAM IW4X32_UPDATE_URL=$URL/latest.json \
        IW4X32_LAUNCHER_RELEASE_URL=$URL/none IW4X32_NO_START=1 XDG_DATA_HOME=$R/xdg
    unset IW4X32_YES FAKE_IW4X_DLL
    run() {   # run <kit dir> <output file> args...      (KEYS=<comma list> overrides the listed release keys)
        local k=$1 o=$2; shift 2
        if [ "$IMPL" = py ]; then
            if [ -n "${KEYS:-}" ]; then IW4X32_TEST_RELEASE_KEY="$KEYS" python3 "$k/files/iw4x32.py" "$@" </dev/null >"$o" 2>&1
            else python3 "$k/files/iw4x32.py" "$@" </dev/null >"$o" 2>&1; fi
        elif [ -n "${KEYS:-}" ]; then IW4X32_TEST_RELEASE_KEY="$KEYS" "$PWSH" -NoProfile -NonInteractive -File "$k/files/iw4x32.ps1" "$@" </dev/null >"$o" 2>&1
        else "$PWSH" -NoProfile -NonInteractive -File "$k/files/iw4x32.ps1" "$@" </dev/null >"$o" 2>&1; fi
    }
    manifest rel20 v2.0

    # 1. setup from the extracted zip
    run "$R/download" "$R/1.out"
    K="$GAME/IW4x-32"
    [ -f "$K/files/iw4x32.$IMPL" ] && ok "setup copied the kit into the game folder" || bad "setup did not copy the kit"
    same "$GAME/iw4x.dll" "$KIT0/files/iw4x.dll" "x64: the kit installs the x64 iw4x.dll next to IW4x's iw4x.exe"
    [ "$(pe_machine "$KIT0/files/iw4x.dll")" = 0x8664 ] && ok "setup: the installed dll is an x64 PE (0x8664)" \
        || bad "setup: the kit's iw4x.dll is not x64 ($(pe_machine "$KIT0/files/iw4x.dll"))"
    same "$GAME/iw4x.exe" "$FAKE_EXE" "setup: iw4x.exe is the one the official launcher brought"
    [ "$(cat "$GAME/iw4mp.exe")" = STEAM-OWN-IW4MP ] && ok "setup: Steam's iw4mp.exe is left exactly as it is" || bad "setup touched iw4mp.exe"
    grep "command:" "$R/1.out" | grep -q "iw4x.exe" && ok "setup: what starts is IW4x's iw4x.exe" || bad "setup: iw4x.exe is not what starts"
    grep "command:" "$R/1.out" | grep -qE "iw4mp|applaunch|rungameid" && bad "setup starts Steam's plain MW2" || ok "setup: Steam's plain MW2 is not started"
    [ "$(cat "$K/files/backup/iw4x.dll" 2>/dev/null)" = "$OFF" ] && ok "the official dll is backed up in files/backup" || bad "no backup of the official dll"
    grep -q -- --skip-launch "$GAME/launcher-args.txt" 2>/dev/null && ok "the official launcher installed IW4x (--skip-launch)" || bad "the official launcher was not run"
    has "$R/1.out" "command:" "setup goes on to start the game"
    has "$R/1.out" "built for IW4x $X, your IW4x is $X - they match" "setup: built-for and installed IW4x versions shown"
    if [ "$IMPL" = py ]; then [ -f "$R/xdg/applications/iw4x32.desktop" ] && ok "menu entry made" || bad "no menu entry"; fi

    # 2. a second start changes nothing
    rm -f "$GAME/launcher-args.txt"
    run "$K" "$R/2.out" --play
    [ ! -f "$GAME/launcher-args.txt" ] && ok "second start: the official launcher is not run" || bad "second start ran the launcher"
    hasnt "$R/2.out" "downloading" "second start downloads nothing"
    has "$R/2.out" "command:" "second start starts the game"

    # 2b. the renderer: --renderer for one start; the start menu's [3] (pressed here in a real terminal) writes the
    # game's own config, changes nothing else in it, and wins over a shortcut's own +set
    run "$K" "$R/2b.out" --play --renderer vulkan-rt +connect 1.2.3.4
    has "$R/2b.out" "+set r_backend vulkan +set r_rtEffects 7 +connect 1.2.3.4" "renderer: --renderer vulkan-rt reaches the game, first"
    run "$K" "$R/2c.out" --play +set r_backend vulkan
    has "$R/2c.out" "+set r_backend vulkan" "renderer: a shortcut's own +set is passed on"
    mkdir -p "$GAME/players"
    printf 'seta name "Caf\351"\r\nseta r_backend "d3d9"\r\nseta r_rtEffects "3"\r\nseta r_mode "1920x1080"' > "$GAME/players/iw4x_config.cfg"
    menu_keys "$K" "$R/2d.out" 31 +set r_backend d3d9 +set cg_blood 1
    has "$R/2d.out" "[3] Renderer: Direct3D 9" "renderer: the menu shows what the game's config says"
    has "$R/2d.out" "[3] Renderer: Vulkan " "renderer: 3 goes to Vulkan"
    has "$R/2d.out" "+set r_backend vulkan +set r_rtEffects 0 +set cg_blood 1" "renderer: the choice wins over the shortcut's, the rest stays"
    printf 'seta name "Caf\351"\r\nseta r_backend "vulkan"\r\nseta r_rtEffects "0"\r\nseta r_mode "1920x1080"' > "$R/2d.want"
    same "$GAME/players/iw4x_config.cfg" "$R/2d.want" "renderer: only its two lines of the game's config changed"
    menu_keys "$K" "$R/2e.out" 31
    has "$R/2e.out" "[3] Renderer: Vulkan + ray tracing" "renderer: the next 3 adds ray tracing"
    menu_keys "$K" "$R/2f.out" 31
    grep -q 'r_backend "d3d9"' "$GAME/players/iw4x_config.cfg" && ok "renderer: and back to Direct3D 9" || bad "renderer: not back to Direct3D 9"
    menu_keys "$K" "$R/2g.out" 1
    grep "command:" "$R/2g.out" | grep -q r_backend && bad "renderer: passed though nobody changed it" || ok "renderer: not touched when nobody presses 3"
    rm -rf "$GAME/players"
    # the top of the menu: both versions checked before anything is picked; hosting is not in the menu any more
    has "$R/2g.out" "[-] IW4x      $X" "menu: IW4x is checked at the top (this GitHub does not know it: said)"
    has "$R/2g.out" "] IW4x-32   " "menu: IW4x-32 is checked at the top"
    hasnt "$R/2g.out" "Host" "menu: no hosting in it"
    mkdir -p "$WEB/iw4x/tag/$X" "$WEB/iw4x/tag/r9999"
    IW4X32_IW4X_LATEST_URL="$URL/iw4x/tag/$X" menu_keys "$K" "$R/2h.out" 1
    has "$R/2h.out" "] IW4x      $X        up to date" "menu: IW4x up to date"
    awk '/up to date/ && !u {u=NR} /Play IW4x-32/ && !p {p=NR} END {exit !(u && p && u < p)}' "$R/2h.out" && ok "menu: the check comes before the choices" || bad "menu: checked after the choices"
    IW4X32_IW4X_LATEST_URL="$URL/iw4x/tag/r9999" menu_keys "$K" "$R/2i.out" 1
    has "$R/2i.out" "r9999 is out" "menu: a newer IW4x is said"
    has "$R/2i.out" "command:" "menu: and the game still starts"

    # 3. the IW4x launcher's file check put the official dll back
    printf '%s' "$OFF" > "$GAME/iw4x.dll"
    run "$K" "$R/3.out" --play
    same "$GAME/iw4x.dll" "$KIT0/files/iw4x.dll" "repair: IW4x-32 is put back"

    # 4. an IW4x-32 server (files/iw4x32.py PLAYERS slots) on another port
    run "$K" "$R/4.out" --server 28961
    [ -f "$GAME/userraw/server_iw4x32.cfg" ] && ok "server: userraw/server_iw4x32.cfg made" || bad "server: no userraw cfg"
    has "$R/4.out" "net_port 28961" "server: the port is passed on"
    P=$(sed -n 's/^PLAYERS = \([0-9]*\).*/\1/p' "$KIT0/files/iw4x32.py")
    Q=$(sed -n 's/^\$Players = \([0-9]*\).*/\1/p' "$KIT0/files/iw4x32.ps1")
    [ -n "$P" ] && [ "$P" = "$Q" ] && ok "host: both launchers host $P players" || bad "host: iw4x32.py PLAYERS=$P but iw4x32.ps1 Players=$Q"
    # IW4x-32 x64: the DLL's tables have room for up to its PLAYERS (Game::MAX_CLIENTS) and are laid
    # out for the server's own slot count - the kit hosts 32 and must never offer more than the dll holds.
    D=$(grep -m1 -oE 'PLAYERS = [0-9]+' "$(dirname "$KIT_SRC")/../src/Game/IW4x32X64Engine.hpp" 2>/dev/null | grep -oE '[0-9]+')
    [ -z "$D" ] || [ "$P" -le "$D" ] && ok "host: PLAYERS = $P fits the DLL's tables ($D)" || bad "host: PLAYERS=$P but the x64 engine tables hold only $D"
    H=$(sed -n 's/^HOST_SLOTS = \([0-9]*\).*/\1/p' "$KIT0/files/iw4x32.py")
    HQ=$(sed -n 's/^\$HostSlots = \([0-9]*\).*/\1/p' "$KIT0/files/iw4x32.ps1")
    [ -n "$H" ] && [ "$H" = "$HQ" ] && ok "host: both launchers start with $H slots" || bad "host: iw4x32.py HOST_SLOTS=$H but iw4x32.ps1 HostSlots=$HQ"
    has "$R/4.out" "sv_maxclients $H" "server: $H slots when nothing was chosen"
    has "$R/4.out" "party_maxplayers $H" "server: party_maxplayers follows the slots"
    has "$R/4.out" "IW4x-32 server - $H players" "server: the label says $H players"
    has "$R/4.out" "needs IW4x-32 v3.7 or newer" "server: says which version friends need"
    grep -qE "slots 32, 64, 96 or $P" "$KIT0/README.txt" && ok "host: the README says how to host $P" || bad "host: the README does not say how to host $P"
    # IW4x-32: hosting takes a slot count, a rung of the ladder (32 -> 64 -> 96 -> 128), and remembers it. Nothing
    # the kit's own iw4x.dll cannot hold ever reaches sv_maxclients: on the x64 line the ladder's ceiling is PLAYERS.
    for N in 64 96 128; do
        run "$K" "$R/4b$N.out" --server 28962 --slots $N
        has "$R/4b$N.out" "sv_maxclients $N" "host --slots $N: $N slots"
        has "$R/4b$N.out" "party_maxplayers $N" "host --slots $N: party_maxplayers follows"
        has "$R/4b$N.out" "needs IW4x-32 v3.7 or newer" "host --slots $N: says which version friends need"
        [ "$(cat "$K/files/slots.txt" 2>/dev/null | tr -d '[:space:]')" = "$N" ] && ok "host: files/slots.txt remembers $N" \
            || bad "host: files/slots.txt says '$(cat "$K/files/slots.txt" 2>/dev/null)', wanted $N"
    done
    run "$K" "$R/4b100.out" --server 28962 --slots 100
    has "$R/4b100.out" "sv_maxclients 96" "host --slots 100: the rung below"
    run "$K" "$R/4c.out" --server 28963
    has "$R/4c.out" "sv_maxclients 96" "host with no answer: the remembered slots"
    run "$K" "$R/4d.out" --server 28964 --slots 999
    has "$R/4d.out" "sv_maxclients $P" "host --slots 999: never wider than the dll's $P"
    has "$R/4d.out" "IW4x-32 server - $P players" "host --slots 999: the label says $P players too"
    printf '77\n' > "$K/files/slots.txt"
    run "$K" "$R/4e.out" --server 28965
    has "$R/4e.out" "sv_maxclients $H" "host: a remembered number off the ladder goes back to $H"
    rm -f "$K/files/slots.txt"

    # 5. vanilla puts the official dll back, IW4x-32 puts itself back
    run "$K" "$R/5.out" --vanilla
    [ "$(cat "$GAME/iw4x.dll")" = "$OFF" ] && ok "vanilla: the official dll is back" || bad "vanilla: official dll not restored"
    run "$K" "$R/5b.out" --play
    same "$GAME/iw4x.dll" "$KIT0/files/iw4x.dll" "after vanilla, IW4x-32 puts itself back"
    # vanilla for real (the fake launcher): it gets the official dll, and no online check right after setup's
    rm -f "$GAME/launcher-args.txt"
    IW4X32_NO_START= run "$K" "$R/5c.out" --vanilla
    grep -qF "dll: $OFF" "$GAME/launcher-args.txt" 2>/dev/null && ok "vanilla: the official launcher sees the official dll" || bad "vanilla: launcher got IW4x-32's dll"
    grep -q -- "--skip-remote" "$GAME/launcher-args.txt" 2>/dev/null && ok "vanilla: --skip-remote within 15 min of the last online check" || bad "vanilla: online check again"
    rm -f "$K/files/state.json" "$GAME/launcher-args.txt"
    IW4X32_NO_START= run "$K" "$R/5d.out" --vanilla
    grep -q -- "--skip-remote" "$GAME/launcher-args.txt" 2>/dev/null && bad "vanilla: --skip-remote with no recent check" || ok "vanilla: online check when none was recent"
    run "$K" "$R/5e.out" --play

    # 5w. Steam updates its own iw4mp.exe: nothing to do with us, the game still starts
    printf 'STEAM-NEW-IW4MP' > "$GAME/iw4mp.exe"
    run "$K" "$R/5w.out" --play
    has "$R/5w.out" "command:" "a Steam update of iw4mp.exe changes nothing for IW4x-32"
    printf 'STEAM-OWN-IW4MP' > "$GAME/iw4mp.exe"
    # 5w2. IW4x's 64-bit game is not there and cannot be fetched (GitHub's hourly limit, no internet): said plainly
    G5=$R/game5; fake_game "$G5"; cp -a "$KIT0"/. "$G5/IW4x-32"
    FAKE_OFFLINE=1 run "$G5/IW4x-32" "$R/5w2.out" --play; rcw=$?
    [ "$rcw" != 0 ] && ok "no iw4x.exe: the start exits with an error" || bad "no iw4x.exe: exited 0"
    has "$R/5w2.out" "start IW4x-32 again" "no iw4x.exe: the player is told to try again later"
    hasnt "$R/5w2.out" "command:" "no iw4x.exe: nothing is started"
    run "$G5/IW4x-32" "$R/5w3.out" --play
    has "$R/5w3.out" "command:" "no iw4x.exe: the next start with internet gets it and starts"

    # 5x. an unknown iw4x.exe hash (a new IW4x): nothing is changed and nothing of ours starts
    G1=$R/game1; fake_game "$G1"; cp "$T/iw4x-other.exe" "$G1/iw4x.exe"   # a new IW4x: an iw4x.exe we do not know
    cp -a "$KIT0"/. "$G1/IW4x-32"
    printf '%s' "$OFF" > "$G1/iw4x.dll"
    B1=$(cat "$G1/iw4x.dll"); B2=$(sha256sum < "$G1/iw4x.exe")
    run "$G1/IW4x-32" "$R/5x.out" --play; rcx=$?
    [ "$rcx" != 0 ] && ok "unknown hash: the start exits with an error" || bad "unknown hash: exited 0"
    has "$R/5x.out" "unknown hash" "x64: an unknown iw4x.exe hash changes nothing and starts nothing of ours"
    hasnt "$R/5x.out" "command:" "unknown hash: nothing of ours is started"
    [ "$B1" = "$(cat "$G1/iw4x.dll")" ] && [ "$B2" = "$(sha256sum < "$G1/iw4x.exe")" ] \
        && ok "unknown hash: the game folder is exactly as it was" || bad "unknown hash: a file changed"
    run "$G1/IW4x-32" "$R/5x2.out" --server 28970
    hasnt "$R/5x2.out" "command:" "unknown hash: a server is not started either"
    [ ! -e "$G1/userraw/server_iw4x32.cfg" ] && ok "unknown hash: no server cfg is written" || bad "unknown hash wrote userraw cfg"
    cp "$FAKE_EXE" "$G1/iw4x.exe"             # the pin comes back: everything works again
    run "$G1/IW4x-32" "$R/5x3.out" --play
    has "$R/5x3.out" "command:" "control: it starts again once iw4x.exe is the pinned one"

    # 5y. an old 32-bit kit folder: the official files go back and the game still starts
    G3=$R/game3; fake_game "$G3"
    fake_pe "$G3/iw4x.dll" 14c "32-bit official IW4x dll"
    fake_pe "$G3/iw4x.exe" 14c "32-bit official IW4x exe"
    mkdir -p "$G3/IW4x-32/files/backup"
    cp -a "$KIT0"/. "$G3/IW4x-32/"
    fake_pe "$G3/IW4x-32/files/backup/iw4x.dll" 14c "32-bit official dll backup"
    fake_pe "$G3/IW4x-32/files/backup/iw4x.exe" 14c "32-bit official exe backup"
    run "$G3/IW4x-32" "$R/5y.out" --play; rcy=$?
    [ "$rcy" = 0 ] && has "$R/5y.out" "command:" "x64: an old 32-bit kit folder is migrated and the game still starts" \
        || { bad "old 32-bit kit: the game did not start (exit $rcy)"; sed 's/^/       | /' "$R/5y.out" | tail -15; }
    same "$G3/iw4x.dll" "$KIT0/files/iw4x.dll" "migration: the x64 iw4x.dll is installed"
    [ "$(pe_machine "$G3/iw4x.dll")" = 0x8664 ] && ok "migration: what went into the game folder is x64" || bad "migration: game dll is not x64"
    [ "$(pe_machine "$G3/IW4x-32/files/backup-x86/iw4x.dll")" = 0x14c ] \
        && ok "migration: the official 32-bit dll is kept in files/backup-x86" || bad "migration: no backup-x86 copy of the 32-bit dll"
    same "$G3/iw4x.exe" "$FAKE_EXE" "migration: the official launcher brought IW4x's 64-bit iw4x.exe"
    run "$G3/IW4x-32" "$R/5y2.out" --play
    same "$G3/iw4x.dll" "$KIT0/files/iw4x.dll" "migration: the next start changes nothing more"

    # 5z. a v2.56 (32-bit) launcher updated the kit to this one: every file but the x64 iw4x.dll ("legacy" in
    #     latest.json) - the next start fetches it and moves to x64; offline it changes nothing and starts nothing
    G4=$R/game4; fake_game "$G4"; mkdir -p "$G4/IW4x-32/files/backup"
    cp -a "$KIT0"/. "$G4/IW4x-32/"
    fake_pe "$G4/IW4x-32/files/iw4x.dll" 14c "IW4x-32 r5510-90 iw4x32"; cp "$G4/IW4x-32/files/iw4x.dll" "$G4/iw4x.dll"
    fake_pe "$G4/iw4x.exe" 14c "32-bit official IW4x exe"; cp "$G4/iw4x.exe" "$G4/IW4x-32/files/backup/iw4x.exe"; cp "$G4/iw4x.exe" "$R/old32.exe"
    fake_pe "$G4/IW4x-32/files/backup/iw4x.dll" 14c "32-bit official dll backup"
    IW4X32_UPDATE_URL=$URL/none.json run "$G4/IW4x-32" "$R/5z0.out" --play
    has "$R/5z0.out" "could not be downloaded" "from v2.56, offline: says what to do"
    hasnt "$R/5z0.out" "command:" "from v2.56, offline: starts nothing that cannot run"
    same "$G4/iw4x.dll" "$G4/IW4x-32/files/iw4x.dll" "from v2.56, offline: nothing was changed"
    run "$G4/IW4x-32" "$R/5z.out" --play
    has "$R/5z.out" "command:" "from v2.56: the next start moves to x64 and starts the game"
    same "$G4/iw4x.dll" "$KIT0/files/iw4x.dll" "from v2.56: the x64 iw4x.dll is in the game folder"
    same "$G4/IW4x-32/files/backup-x86/iw4x.exe" "$R/old32.exe" "from v2.56: the official 32-bit files are kept"
    run "$G4/IW4x-32" "$R/5z2.out" --play
    hasnt "$R/5z2.out" "getting the new version" "from v2.56: that happens once"

    # 6-. a new release, met by the start menu: installed before anything is picked, and the menu then shows it
    manifest rel99 "v9.9-$X"
    rm -rf "$R/keep"; cp -a "$K" "$R/keep"
    menu_keys "$K" "$R/6m.out" 1
    has "$R/6m.out" "v9.9-$X is out - updating now" "menu update: a new IW4x-32 is found at the top"
    has "$R/6m.out" "SHA-256 checked" "menu update: every file is shown"
    has "$R/6m.out" "installed " "menu update: installed"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "menu update: the kit is v9.9" || bad "menu update: README is not v9.9"
    [ "$(grep -c 'Play vanilla IW4x' "$R/6m.out")" = 1 ] && ok "menu update: one menu, after it" || bad "menu update: the menu was shown $(grep -c 'Play vanilla IW4x' "$R/6m.out") times"
    has "$R/6m.out" "command:" "menu update: the picked game starts"
    rm -rf "$K"; mv "$R/keep" "$K"

    # 6. a new release
    run "$K" "$R/6.out" --play
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "update: the kit is now v9.9" || bad "update: README is not v9.9"
    same "$K/files/CHANGES.txt" "$WEB/rel99/files/CHANGES.txt" "update: changed file downloaded"
    [ ! -e "$K/iw4x32_update.py" ] && [ ! -e "$K/iw4x32_update.ps1" ] && ok "update: the v2.0 shims are not downloaded" || bad "update downloaded the legacy shims"
    has "$R/6.out" "command:" "update: the game starts"
    run "$K" "$R/6b.out" --play
    hasnt "$R/6b.out" "downloading" "after the update nothing is downloaded again"

    # 6c. an OLDER signed release is never installed (no downgrade)
    cp -a "$WEB/rel99" "$WEB/rel98"; sed -i "1s/v9\.9-/v9.8-/" "$WEB/rel98/README.txt"
    manifest rel98 "v9.8-$X"
    run "$K" "$R/6c.out" --play
    has "$R/6c.out" "not downgrading" "update: an older signed release is refused"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "downgrade: nothing was changed" || bad "downgrade: the kit changed"
    has "$R/6c.out" "command:" "downgrade: the game still starts"

    # 7. a download that does not match latest.json changes nothing
    cp -a "$WEB/rel99" "$WEB/rel910"; sed -i '1s/v9.9-/v9.10-/' "$WEB/rel910/README.txt"
    manifest rel910 "v9.10-$X" files/CHANGES.txt
    run "$K" "$R/7.out" --play
    has "$R/7.out" "download check failed" "bad hash: refused"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "bad hash: nothing was changed" || bad "bad hash: the kit changed"
    has "$R/7.out" "command:" "bad hash: the game still starts"
    # 7s. owner 2026-10-25: an update whose latest.json is not signed by the release key changes nothing
    manifest rel910 "v9.10-$X"
    rm -f "$WEB/latest.json.sig"
    run "$K" "$R/7s.out" --play
    has "$R/7s.out" "update refused" "unsigned: refused"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "unsigned: nothing was changed" || bad "unsigned: the kit changed"
    has "$R/7s.out" "command:" "unsigned: the game still starts"
    manifest rel910 "v9.10-$X"
    python3 -c "import sys; p=sys.argv[1]; b=open(p,'rb').read(); open(p,'wb').write(b.replace(b'v9.10', b'v9.11', 1))" "$WEB/latest.json"
    run "$K" "$R/7t.out" --play
    has "$R/7t.out" "not signed by the IW4x-32 release key" "tampered after signing: refused"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "tampered: nothing was changed" || bad "tampered: the kit changed"

    # 7u. the hardening (security review M2 + M3): every case on a validly signed manifest - only the rule under
    # test is broken, so "refused" cannot be an accidental signature failure. The planted path also exists for
    # real: base_url ".../esc/" + "../escaped.txt" is what the fake GitHub would serve, so an implementation
    # that skips the path check writes OUTSIDE the kit folder and fails the check.
    mkdir -p "$WEB/esc"; printf 'escaped' > "$WEB/esc/escaped.txt"
    plant() {   # plant <python statements on j>: rewrite $WEB/latest.json (re-sign afterwards, then run)
        python3 -c "import json,sys; p=sys.argv[1]; j=json.load(open(p)); exec(sys.argv[2]); json.dump(j, open(p, 'w'))" \
            "$WEB/latest.json" "$1"
    }
    mk_ver() {   # mk_ver <dst under web> <version>: a copy of rel99 whose README line 1 says <version>
        rm -rf "$WEB/$1x"; cp -a "$WEB/rel99" "$WEB/$1x"; rm -rf "$WEB/$1"; mv "$WEB/$1x" "$WEB/$1"
        sed -i "1s/v[0-9.]*\(-r[0-9]*\)\?/$2/" "$WEB/$1/README.txt"
    }
    iso() { python3 -c "import datetime; print((datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(days=$1)).isoformat())"; }
    for name in "a ../ path:../escaped.txt" "an absolute path:/etc/iw4x32-escape.txt" \
                "a backslash path:files\\\\iw4x.dll" "a drive-letter path:C:\\\\evil.dll"; do
        label=${name%%:*}; badp=${name#*:}
        manifest rel99 "v9.10-$X"
        plant "j['files']['$badp'] = '0' * 64"
        sign
        run "$K" "$R/7u.out" --play
        has "$R/7u.out" "a path outside the kit" "update: a manifest path outside the kit is refused ($label)"
        has "$R/7u.out" "update refused" "path escape ($label): said refused"
        head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "path escape ($label): nothing was changed" || bad "path escape ($label): the kit changed"
        has "$R/7u.out" "command:" "path escape ($label): the game still starts"
        [ ! -e "$R/escaped.txt" ] && [ ! -e "$GAME/escaped.txt" ] \
            && ok "path escape ($label): nothing was written outside the kit folder" || bad "path escape ($label): a file landed outside the kit"
    done
    manifest rel99 "v9.10-$X"
    plant "j['legacy'] = ['../shim.py']"
    sign
    run "$K" "$R/7u2.out" --play
    has "$R/7u2.out" "a path outside the kit" "update: a manifest path outside the kit is refused (a legacy entry)"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "path escape (legacy): nothing was changed" || bad "path escape (legacy): the kit changed"
    manifest rel99 "v9.10-$X"
    plant "j['base_url'] = 'https://evil.example.com/iw4x-32/'"
    sign
    run "$K" "$R/7u3.out" --play
    has "$R/7u3.out" "foreign base_url" "update: a manifest with a foreign base_url is refused"
    has "$R/7u3.out" "command:" "foreign base_url: the game still starts"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "foreign base_url: nothing was changed" || bad "foreign base_url: the kit changed"
    manifest rel99 "v9.10-$X"
    plant "j['base_url'] = 'https://127.0.0.1:$PORT/rel99/'"    # this host, the wrong scheme: the pin is https GitHub
    sign
    run "$K" "$R/7u4.out" --play
    has "$R/7u4.out" "foreign base_url" "update: a manifest whose base_url is not the pinned host is refused"
    # an expired manifest is never used for an update (past dates from python: a shell date's "+00:00" would
    # end up inside the launcher's URL); one issued before the last install neither.
    manifest rel99 "v9.10-$X"
    plant "j['expires'] = __import__('datetime').datetime.now(__import__('datetime').timezone.utc).replace(tzinfo=None).isoformat() + 'Z'"
    sign
    run "$K" "$R/7u5.out" --play
    has "$R/7u5.out" "the update information is out of date" "update: an expired manifest is refused and the game starts"
    has "$R/7u5.out" "command:" "expired: the game starts"
    head -1 "$K/README.txt" | grep -q "v9.9-$X " && ok "expired: nothing was changed" || bad "expired: the kit changed"
    # the replay floor: a release with "issued" installs and records it; an older-issued one is refused; a
    # same-or-newer "issued" installs - the floor gate is not always-refuse.
    mk_ver rel101 "v9.10-$X"
    manifest rel101 "v9.10-$X"
    plant "j['issued'] = '$(iso 0)'"
    sign
    run "$K" "$R/7u6.out" --play
    head -1 "$K/README.txt" | grep -q "v9.10-$X " && ok "issued: a signed release with issued/expires installs" || { bad "issued: v9.10 did not install"; sed 's/^/       | /' "$R/7u6.out" | tail -15; }
    cp -a "$K/README.txt" "$WEB/rel99/README.txt"      # rel99 says v9.9: K is now v9.10 - keep it what K holds
    mk_ver rel102 "v9.11-$X"
    manifest rel102 "v9.11-$X"
    plant "j['issued'] = '$(iso -30)'"
    sign
    run "$K" "$R/7u7.out" --play
    has "$R/7u7.out" "before what this IW4x-32 last installed" "update: a manifest older than the installed kit's issued is refused"
    has "$R/7u7.out" "command:" "issued floor: the game still starts"
    head -1 "$K/README.txt" | grep -q "v9.10-$X " && ok "issued floor: nothing was changed" || bad "issued floor: the kit changed"
    mk_ver rel103 "v9.11-$X"
    manifest rel103 "v9.11-$X"
    plant "j['issued'] = '$(iso 1)'; j['expires'] = '$(iso 46)'"
    sign
    run "$K" "$R/7u8.out" --play
    head -1 "$K/README.txt" | grep -q "v9.11-$X " && ok "update: a same-or-newer issued installs (control: the floor is not always-refuse)" || { bad "issued floor: v9.11 did not install"; sed 's/^/       | /' "$R/7u8.out" | tail -15; }
    # the release key list: signed by the SECOND listed key = accepted; signed by a key nobody listed = refused
    openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:3072 -out "$T/other-key.pem" 2>/dev/null
    mk_ver rel104 "v9.12-$X"
    manifest rel104 "v9.12-$X"
    sign "$WEB/latest.json" "$KEY2"
    KEYS="$MOD1,$MOD2" run "$K" "$R/7u9.out" --play
    head -1 "$K/README.txt" | grep -q "v9.12-$X " && ok "update: a manifest signed by the second listed key is accepted" || { bad "second key: v9.12 did not install"; sed 's/^/       | /' "$R/7u9.out" | tail -15; }
    manifest rel104 "v9.13-$X"
    sign "$WEB/latest.json" "$T/other-key.pem"
    KEYS="$MOD1,$MOD2" run "$K" "$R/7u10.out" --play
    has "$R/7u10.out" "not signed by the IW4x-32 release key" "update: a manifest signed by an unlisted key is refused (control: the key list is enforced)"
    head -1 "$K/README.txt" | grep -q "v9.12-$X " && ok "unlisted key: nothing was changed" || bad "unlisted key: the kit changed"
    # rel99 says v9.9 again: point the fake GitHub at what K holds now (v9.12), so the cases after 7u see
    # "no update needed". The rel99 dir itself stays as it is (its v9.9 README belongs to the 7t tamper gate).
    mk_ver rel105 "v9.12-$X"
    manifest rel105 "v9.12-$X"

    # 7b. an older copy of the kit (the extracted v2.0 zip) hands over to the installed kit in the game folder
    rm -f "$GAME/launcher-args.txt"
    run "$R/download" "$R/7b.out" --play
    has "$R/7b.out" "already set up" "older copy: hands over to the installed IW4x-32"
    hasnt "$R/7b.out" "copying IW4x-32" "older copy: not copied over the newer one"
    head -1 "$K/README.txt" | grep -q "v9.12-$X " && ok "older copy: the game folder keeps v9.12" || bad "older copy: downgraded the kit"
    [ ! -f "$GAME/launcher-args.txt" ] && ok "older copy: the official launcher is not run" || bad "older copy ran the official launcher"
    has "$R/7b.out" "command:" "older copy: the game starts"

    # 8. versions: the official launcher (vanilla) installed a NEWER IW4x: it stays, IW4x-32 runs its own build
    printf 'OFFICIAL-DLL IW4x r9999' > "$GAME/iw4x.dll"; rm -f "$GAME/launcher-args.txt"
    run "$K" "$R/8.out" --play
    has "$R/8.out" "your IW4x is r9999 (newer) - vanilla IW4x runs r9999, IW4x-32 runs its own $X build" "newer IW4x: both versions said"
    [ "$(cat "$K/files/backup/iw4x.dll")" = "OFFICIAL-DLL IW4x r9999" ] && ok "newer IW4x: it is the backup (vanilla runs it)" || bad "newer IW4x: not backed up"
    same "$GAME/iw4x.dll" "$KIT0/files/iw4x.dll" "newer IW4x: IW4x-32 is in"
    [ ! -f "$GAME/launcher-args.txt" ] && ok "newer IW4x: the official launcher is not run" || bad "newer IW4x: launcher run"
    has "$R/8.out" "command:" "newer IW4x: the game starts"
    # an OLDER IW4x: the official launcher updates it (it brings $X), once per 15 min
    printf 'OFFICIAL-DLL IW4x r1000' > "$GAME/iw4x.dll"; rm -f "$K/files/state.json"
    run "$K" "$R/8b.out" --play
    grep -q -- --skip-launch "$GAME/launcher-args.txt" 2>/dev/null && ok "older IW4x: the official launcher updates it" || bad "older IW4x: not updated"
    [ "$(cat "$K/files/backup/iw4x.dll")" = "$OFF" ] && ok "older IW4x: the updated one is the backup" || bad "older IW4x: backup not updated"
    has "$R/8b.out" "they match" "older IW4x: versions match after the update"
    printf 'OFFICIAL-DLL IW4x r1000' > "$GAME/iw4x.dll"; rm -f "$GAME/launcher-args.txt"
    run "$K" "$R/8c.out" --play
    [ ! -f "$GAME/launcher-args.txt" ] && ok "older IW4x again: no second launcher run within 15 min" || bad "older IW4x: launcher run twice in 15 min"
    has "$R/8c.out" "command:" "older IW4x again: the game starts"
    printf '%s' "$OFF" > "$GAME/iw4x.dll"; run "$K" "$R/8d.out" --play

    # 9. a v2.0 folder started through its old entry point
    mv "$K/files/backup" "$K/backup"; printf 'old' > "$K/Play IW4x-32.bat"; mkdir -p "$K/server"; printf 'x' > "$K/server/server_iw4x32.cfg"
    mkdir -p "$K/source"; printf '{}' > "$K/source/manifest.json"; printf '{}' > "$K/latest.json"   # v1.x leftovers
    cp "$KIT0/iw4x32_update.py" "$KIT0/iw4x32_update.ps1" "$K/"
    if [ "$IMPL" = py ]; then IW4X32_GAME="$GAME" python3 "$K/iw4x32_update.py" --play </dev/null >"$R/9.out" 2>&1; rc=$?
        [ $rc = 20 ] && ok "v2.0 shim exits 20 (the old play-linux.sh stops)" || bad "v2.0 shim exit $rc"
    else "$PWSH" -NoProfile -NonInteractive -File "$K/iw4x32_update.ps1" --play </dev/null >"$R/9.out" 2>&1; fi
    [ ! -e "$K/Play IW4x-32.bat" ] && [ ! -e "$K/server" ] && [ ! -e "$K/iw4x32_update.py" ] && ok "migration: the old scripts are gone" || bad "migration: old files left"
    [ -f "$K/files/backup/iw4x.dll" ] && [ ! -e "$K/backup" ] && ok "migration: backup/ moved into files/" || bad "migration: backup not moved"
    [ ! -e "$K/source" ] && [ ! -e "$K/latest.json" ] && ok "migration: v1.x leftovers gone" || bad "migration: v1.x leftovers left"
    has "$R/9.out" "command:" "migration: the game starts"

    # 10. uninstall
    IW4X32_YES=1 run "$K" "$R/10.out" --uninstall
    [ "$(cat "$GAME/iw4x.dll")" = "$OFF" ] && ok "uninstall: the official dll is back" || bad "uninstall: dll not restored"
    if [ "$IMPL" = py ]; then [ ! -f "$R/xdg/applications/iw4x32.desktop" ] && ok "uninstall: menu entry removed" || bad "uninstall: menu entry left"; fi

    # 10b. a crashed game's leftovers (SteamAppId=10190 in their environment) are closed; a server never (py)
    if [ "$IMPL" = py ]; then
        if grep -lzs '^SteamAppId=10190$' /proc/[0-9]*/environ >/dev/null 2>&1; then
            echo "  skip --fix test: a real MW2 process runs on this machine"
        else
            env SteamAppId=10190 sleep 300 & LEFT=$!
            env SteamAppId=10190 python3 -c 'import time; time.sleep(300)' -dedicated & SRV=$!
            sleep 0.5
            IW4X32_GAME="$GAME" python3 "$K/files/iw4x32.py" --fix </dev/null >"$R/10b.out" 2>&1
            sleep 0.3
            kill -0 $LEFT 2>/dev/null && bad "--fix: a leftover game process is still there" || ok "--fix: leftover closed"
            kill -0 $SRV 2>/dev/null && ok "--fix: a dedicated server is left alone" || bad "--fix killed a server"
            kill $LEFT $SRV 2>/dev/null; wait $LEFT $SRV 2>/dev/null
            IW4X32_GAME="$GAME" python3 "$K/files/iw4x32.py" --fix </dev/null >"$R/10c.out" 2>&1
            has "$R/10c.out" "nothing of the game is running" "--fix: nothing left says so"
        fi
    fi

    # 11. only the launcher downloaded: it fetches the release itself
    G2=$R/game2; fake_game "$G2"
    if [ "$IMPL" = py ]; then mkdir -p "$R/boot"; cp "$KIT0/IW4x-32.sh" "$R/boot/"
        sh "$R/boot/IW4x-32.sh" --setup "$G2" </dev/null >"$R/11.out" 2>&1
    else mkdir -p "$R/boot/IW4x-32/files"; cp "$KIT0/files/iw4x32.ps1" "$R/boot/IW4x-32/files/"
        run "$R/boot/IW4x-32" "$R/11.out" --setup "$G2"; fi
    [ -f "$G2/IW4x-32/files/iw4x.dll" ] && [ -f "$G2/IW4x-32/README.txt" ] && ok "bootstrap: the whole release was fetched and set up" || bad "bootstrap: kit missing"
    same "$G2/IW4x-32/files/iw4x.dll" "$KIT0/files/iw4x.dll" "bootstrap: IW4x-32 is installed"

    # ---- xi: IW4x's own installer - a game folder xi made (its state.json record, .xi/, its own Proton) --------------
    # xi keeps IW4x in a folder of its own and a record of it in state.json inside its Electron userData. The test
    # hooks stand in for both: IW4X32_XI_STATE (a dir whose state.json is xi's record) and IW4X32_XI_HOME (the home
    # the default-folder candidates use). No real xi, no real userData, nothing outside this tree. Every case has
    # the counterpart that must fail: the same run with the one thing under test broken or absent.
    XI_CASE=0; XI_FAIL=0
    xok() { XI_CASE=$((XI_CASE + 1)); ok "$*"; }
    xbad() { XI_CASE=$((XI_CASE + 1)); bad "$*"; }
    XIR=$R/xi-root; XIHOME=$R/xi-home; XIST=$R/xi-state; XDK=$R/xi-ded
    mkdir -p "$XIR/.xi" "$XIHOME/Games" "$XIST" "$XDK/.xi"
    cp "$FAKE_EXE" "$XIR/iw4x.exe"                    # xi installs the official IW4x: its x64 iw4x.exe is the pin
    printf '%s' "$OFF" > "$XIR/iw4x.dll"              # the official dll xi put there
    mkdir -p "$XIR/linux/proton" "$XIR/linux/runtime"
    printf '#!/bin/sh\n' > "$XIR/linux/proton/proton"; chmod +x "$XIR/linux/proton/proton"
    printf '#!/bin/sh\n' > "$XIR/linux/runtime/_v2-entry-point"; chmod +x "$XIR/linux/runtime/_v2-entry-point"
    cp "$XIR/iw4x.exe" "$XDK/iw4x.exe"                # a second xi folder: no Proton (Wine fallback)
    printf '%s' "$OFF" > "$XDK/iw4x.dll"              # the official dll xi put there
    printf 'STEAM-OWN-IW4MP' > "$XDK/iw4mp.exe"       # a game folder as Steam leaves it (is_game looks for this)
    xi_state() {   # xi_state <root> <phase>: xi's record for <root>, as xi's state.json writes it
        printf '{"version": 2, "installation": {"root": "%s", "target": "iw4x", "depots": [], "phase": "%s", "retry_at_ms": null, "installed": null, "shortcuts": []}}\n' "$1" "$2" > "$XIST/state.json"
    }
    xi_tree() { (cd "$XIR/.xi" 2>/dev/null && find . | sort | while IFS= read -r f; do if [ -f "$f" ]; then sha256sum "$f"; else echo "d $f"; fi; done); }
    XI="IW4X32_XI_STATE=$XIST IW4X32_XI_HOME=$XIHOME"
    xrun() { export IW4X32_XI_STATE="$XIST" IW4X32_XI_HOME="$XIHOME"; "$@"; }   # run is a function: env cannot call it

    # X1. xi's game folder, found through its record: set up (no official launcher), repaired, started with xi's
    #     own Proton (py) / directly (ps1); .xi/ untouched throughout
    xi_state "$XIR" installed
    T0=$(xi_tree)
    xrun run "$R/download" "$R/x1.out" --setup "$XIR"
    [ -f "$XIR/IW4x-32/files/iw4x32.$IMPL" ] && xok "xi: setup copied the kit into xi's game folder" || xbad "xi: kit not copied into the xi folder"
    same "$XIR/iw4x.dll" "$KIT0/files/iw4x.dll" "xi: our x64 iw4x.dll is next to xi's iw4x.exe" || xbad "xi: dll not installed"
    has "$R/x1.out" "installed the IW4x-32 x64 iw4x.dll next to iw4x.exe" "xi: setup says what it installed" || xbad "xi: setup said nothing"
    hasnt "$R/x1.out" "official IW4x launcher" "xi: the official launcher is never mentioned as running" || xbad "xi: official launcher mentioned"
    [ ! -f "$XIR/launcher-args.txt" ] && xok "xi: the old IW4x launcher never ran" || xbad "xi: the old launcher ran"
    same "$XIR/IW4x-32/files/backup/iw4x.dll" <(printf '%s' "$OFF") "xi: the official dll xi put there is the backup" || xbad "xi: no backup of xi's official dll"
    xrun run "$XIR/IW4x-32" "$R/x1b.out" --play
    has "$R/x1b.out" "command:" "xi: --play starts xi's own iw4x.exe" || xbad "xi: nothing started"
    grep "command:" "$R/x1b.out" | grep -q "$XIR/iw4x.exe" && xok "xi: what starts is xi's iw4x.exe" || xbad "xi: not xi's iw4x.exe that starts"
    if [ "$IMPL" = py ]; then
        grep "command:" "$R/x1b.out" | grep -qE "_v2-entry-point --verb=waitforexitandrun -- .*proton waitforexitandrun" \
            && xok "xi: started through xi's Proton (_v2-entry-point --verb=waitforexitandrun -- proton waitforexitandrun)" \
            || xbad "xi: not started through xi's Proton"
        grep "command:" "$R/x1b.out" | grep -qF "$XIR/linux/proton/proton" && xok "xi: xi's own proton is the one used" || xbad "xi: not xi's proton"
        grep "env:" "$R/x1b.out" | grep -qF "STEAM_COMPAT_DATA_PATH=$XIR/.xi/prefix" && xok "xi: prefix is xi's .xi/prefix" || xbad "xi: wrong prefix"
        grep "env:" "$R/x1b.out" | grep -qF "STEAM_COMPAT_INSTALL_PATH=$XIR" && xok "xi: install path is xi's folder" || xbad "xi: wrong install path"
        grep "env:" "$R/x1b.out" | grep -qF "STEAM_COMPAT_TOOL_PATHS=$XIR/linux/proton:$XIR/linux/runtime" \
            && grep "env:" "$R/x1b.out" | grep -qF "STEAM_COMPAT_MOUNTS=$XIR/linux/proton:$XIR/linux/runtime" \
            && xok "xi: tool paths and mounts are xi's proton and runtime" || xbad "xi: wrong tool paths/mounts"
        grep "env:" "$R/x1b.out" | grep -qF "UMU_ID=umu-10190" && xok "xi: UMU_ID=umu-10190" || xbad "xi: wrong UMU_ID"
        grep "env:" "$R/x1b.out" | grep -qF "SteamAppId=10190" && grep "env:" "$R/x1b.out" | grep -qF "SteamGameId=10190" \
            && xok "xi: Steam's app-id environment is set" || xbad "xi: missing Steam app-id environment"
        grep "env:" "$R/x1b.out" | grep -qF "STEAM_COMPAT_CLIENT_INSTALL_PATH=''" && xok "xi: client install path is empty" || xbad "xi: client install path not empty"
    else
        grep "command:" "$R/x1b.out" | grep -qF "$XIR/iw4x.exe" && xok "xi: started directly (Windows: no Proton involved)" || xbad "xi: not started directly"
    fi
    T1=$(xi_tree)
    [ "$T0" = "$T1" ] && xok "xi: nothing under .xi/ was written (tree hash before/after)" || xbad "xi: .xi/ changed"

    # X2. xi beside a Steam copy: both listed and labelled; nobody is asked, so the Steam copy is the default
    xi_state "$XIR" installed
    xrun run "$R/download" "$R/x2.out" --setup
    has "$R/x2.out" "more than one place" "xi: both copies are listed" || xbad "xi: both copies not listed"
    grep -qF " ($XIR" "$R/x2.out" 2>/dev/null; grep -q "(xi)" "$R/x2.out" && xok "xi: the xi copy is labelled (xi)" || xbad "xi: xi copy not labelled"
    grep -q "(Steam)" "$R/x2.out" && xok "xi: the Steam copy is labelled (Steam)" || xbad "xi: Steam copy not labelled"
    grep -qF "setting up IW4x-32 in $GAME" "$R/x2.out" && xok "xi: nobody asked, the Steam copy is the default" || xbad "xi: not the Steam copy by default"
    # the counterpart: with xi's record gone, only the Steam copy is there - no question, no xi label
    rm -f "$XIST/state.json"
    xrun run "$R/download" "$R/x2b.out" --setup
    hasnt "$R/x2b.out" "more than one place" "xi: no record, no xi copy: one place, no question" || xbad "xi: question without xi"
    hasnt "$R/x2b.out" "(xi)" "xi: no record: no xi label" || xbad "xi: xi label without xi"
    xi_state "$XIR" installed

    # X3. a saved choice is never asked again: it names the xi copy, and the next setup goes straight there
    printf '{"game": "%s"}\n' "$XIR" > "$XIR/IW4x-32/files/state.json"
    xrun run "$XIR/IW4x-32" "$R/x3.out" --setup
    has "$R/x3.out" "saved from last time" "xi: the saved choice is honoured" || xbad "xi: saved choice ignored"
    grep -qF "setting up IW4x-32 in $XIR" "$R/x3.out" && xok "xi: the saved xi copy is what gets set up" || xbad "xi: saved choice not used"
    hasnt "$R/x3.out" "more than one place" "xi: a saved choice is not asked again" || xbad "xi: asked again with a saved choice"
    rm -f "$XIR/IW4x-32/files/state.json"

    # X4. xi's record says the installation is not finished (phase "installing"): said, nothing installed, nothing started
    xi_state "$XIR" installing
    printf '%s' "$OFF" > "$XIR/iw4x.dll"            # as xi leaves it: the official dll, no IW4x-32 yet
    rm -rf "$XIR/IW4x-32"
    B=$(sha256sum < "$XIR/iw4x.dll")
    xrun run "$R/download" "$R/x4.out" --setup "$XIR"; rc=$?
    [ "$rc" != 0 ] && xok "xi: phase installing: the setup exits with an error" || xbad "xi: installing phase exited 0"
    has "$R/x4.out" "xi is changing the installation" "xi: phase installing is said" || xbad "xi: installing phase not said"
    hasnt "$R/x4.out" "command:" "xi: phase installing: nothing is started" || xbad "xi: installing phase started something"
    [ "$(sha256sum < "$XIR/iw4x.dll")" = "$B" ] && xok "xi: phase installing: IW4x-32 is not installed (the official dll is what xi left)" || xbad "xi: installing phase installed something"
    [ "$B" = "$(sha256sum < "$XIR/iw4x.dll")" ] && xok "xi: phase installing: the game folder is exactly as it was" || xbad "xi: installing phase changed a file"
    # the counterpart: phase installed again, the setup goes through
    xi_state "$XIR" installed
    xrun run "$R/download" "$R/x4b.out" --setup "$XIR"
    has "$R/x4b.out" "installed the IW4x-32 x64 iw4x.dll" "xi: control: phase installed sets up fine" || xbad "xi: control setup failed"

    # X5. a broken / unreadable state.json never blocks a start: the Steam path is what it always was
    printf '{"version": 2, "installation": {"root": "%s", "phase": ' "$XIR" > "$XIST/state.json"   # truncated: not valid JSON
    xrun run "$K" "$R/x5.out" --play
    has "$R/x5.out" "command:" "xi: broken state.json: the Steam game still starts" || xbad "xi: broken state.json blocked a start"
    hasnt "$R/x5.out" "xi game folder" "xi: broken state.json: no xi folder found from it" || xbad "xi: broken record found a folder"
    # and a corrupt record beside a real xi folder: the folder is still found through the default candidates
    rm -rf "$XIHOME/Games/IW4x"; cp -a "$XIR" "$XIHOME/Games/IW4x"; rm -rf "$XIHOME/Games/IW4x/IW4x-32"
    xrun run "$R/download" "$R/x5b.out" --setup
    has "$R/x5b.out" "found the xi game folder: $XIHOME/Games/IW4x" "xi: broken record: the default folder is found instead" || xbad "xi: default folder not found"
    rm -rf "$XIHOME/Games/IW4x"

    # X6. xi is changing the installation (.xi/commit.json is there): said, nothing installed, .xi/ untouched
    xi_state "$XIR" installed
    printf '{"commit": "abc"}\n' > "$XIR/.xi/commit.json"
    T0=$(xi_tree)
    B=$(sha256sum < "$XIR/iw4x.dll")
    xrun run "$R/download" "$R/x6.out" --setup "$XIR"; rc=$?
    [ "$rc" != 0 ] && xok "xi: commit.json: the setup exits with an error" || xbad "xi: commit.json exited 0"
    has "$R/x6.out" "xi is changing the installation" "xi: commit.json is said" || xbad "xi: commit.json not said"
    hasnt "$R/x6.out" "command:" "xi: commit.json: nothing is started" || xbad "xi: commit.json started something"
    [ "$B" = "$(sha256sum < "$XIR/iw4x.dll")" ] && xok "xi: commit.json: the game folder is exactly as it was" || xbad "xi: commit.json changed a file"
    [ "$T0" = "$(xi_tree)" ] && xok "xi: commit.json: .xi/ untouched" || xbad "xi: commit.json: .xi/ changed"
    rm -f "$XIR/.xi/commit.json"
    # the counterpart: no journal, the setup goes through; and xi running (IW4X32_XI_RUNNING) is the same guard
    xrun run "$R/download" "$R/x6b.out" --setup "$XIR"
    has "$R/x6b.out" "installed the IW4x-32 x64 iw4x.dll" "xi: control: no journal, setup fine" || xbad "xi: control setup failed"
    printf '{"commit": "abc"}\n' > "$XIR/.xi/commit.json"
    export IW4X32_XI_RUNNING=1
    xrun run "$XIR/IW4x-32" "$R/x6c.out" --play; rc=$?
    unset IW4X32_XI_RUNNING
    [ "$rc" != 0 ] && xok "xi: xi running: the start exits with an error" || xbad "xi: running xi exited 0"
    has "$R/x6c.out" "xi is changing the installation" "xi: xi running is said" || xbad "xi: running xi not said"
    hasnt "$R/x6c.out" "command:" "xi: xi running: nothing is started" || xbad "xi: running xi started something"
    rm -f "$XIR/.xi/commit.json"

    # X7. xi has not put IW4x's own dll here (or an older one): "open xi once", nothing changed, nothing started
    printf 'XI-OLD-DLL IW4x r1000' > "$XIR/iw4x.dll"
    B=$(sha256sum < "$XIR/iw4x.dll"); E=$(sha256sum < "$XIR/iw4x.exe")
    xrun run "$XIR/IW4x-32" "$R/x7.out" --play; rc=$?
    [ "$rc" != 0 ] && xok "xi: older IW4x: the start exits with an error" || xbad "xi: older IW4x exited 0"
    has "$R/x7.out" "open xi once, it updates IW4x, then start IW4x-32 again" "xi: older IW4x: the player is told to open xi once" || xbad "xi: older IW4x not said"
    hasnt "$R/x7.out" "command:" "xi: older IW4x: nothing is started" || xbad "xi: older IW4x started something"
    [ "$B" = "$(sha256sum < "$XIR/iw4x.dll")" ] && [ "$E" = "$(sha256sum < "$XIR/iw4x.exe")" ] \
        && xok "xi: older IW4x: the game folder is exactly as it was" || xbad "xi: older IW4x changed a file"
    rm -f "$XIR/iw4x.dll"
    xrun run "$XIR/IW4x-32" "$R/x7b.out" --play; rc=$?
    [ "$rc" != 0 ] && xok "xi: no dll at all: the start exits with an error" || xbad "xi: missing dll exited 0"
    has "$R/x7b.out" "xi has not put IW4x's own iw4x.dll here yet" "xi: no dll: said the same way" || xbad "xi: missing dll not said"
    hasnt "$R/x7b.out" "command:" "xi: no dll: nothing is started" || xbad "xi: no dll started something"
    # the counterpart: the official dll back at the built-for version, the start goes through
    printf '%s' "$OFF" > "$XIR/iw4x.dll"
    xrun run "$XIR/IW4x-32" "$R/x7c.out" --play
    has "$R/x7c.out" "command:" "xi: control: current IW4x starts fine" || xbad "xi: control start failed"

    # X8. xi restored the official dll (its file check): repaired to IW4x-32, .xi/ untouched; vanilla puts it back
    printf '%s' "$OFF" > "$XIR/iw4x.dll"
    T0=$(xi_tree)
    xrun run "$XIR/IW4x-32" "$R/x8.out" --play
    same "$XIR/iw4x.dll" "$KIT0/files/iw4x.dll" "xi: the official dll xi restored is repaired to IW4x-32" || xbad "xi: repair failed"
    [ "$T0" = "$(xi_tree)" ] && xok "xi: repair: .xi/ untouched" || xbad "xi: repair touched .xi/"
    ( unset IW4X32_NO_START; xrun run "$XIR/IW4x-32" "$R/x8b.out" --vanilla )
    [ "$(cat "$XIR/iw4x.dll")" = "$OFF" ] && xok "xi: vanilla: the official dll is back" || xbad "xi: vanilla dll not restored"
    has "$R/x8b.out" "xi's own iw4x.exe, started directly" "xi: vanilla starts xi's iw4x.exe directly" || xbad "xi: vanilla not direct"
    hasnt "$R/x8b.out" "official IW4x launcher updates" "xi: vanilla: the official launcher never runs" || xbad "xi: vanilla ran the launcher"
    [ ! -f "$XIR/launcher-args.txt" ] && xok "xi: vanilla: the old launcher never ran" || xbad "xi: vanilla ran the old launcher"
    if [ "$IMPL" = py ]; then
        grep "command:" "$R/x8b.out" | grep -qE "_v2-entry-point.*waitforexitandrun" && xok "xi: vanilla: still xi's Proton" || xbad "xi: vanilla not Proton"
    fi
    xrun run "$XIR/IW4x-32" "$R/x8c.out" --play
    same "$XIR/iw4x.dll" "$KIT0/files/iw4x.dll" "xi: after vanilla, IW4x-32 puts itself back" || xbad "xi: put-back failed"

    # X9. uninstall in an xi folder: the official dll is back, xi's iw4x.exe stays, .xi/ untouched
    printf '%s' "$OFF" > "$XIR/iw4x.dll"   # (repair above already restored; make sure the backup is xi's official)
    T0=$(xi_tree)
    export IW4X32_YES=1
    xrun run "$XIR/IW4x-32" "$R/x9.out" --uninstall
    unset IW4X32_YES
    [ "$(cat "$XIR/iw4x.dll")" = "$OFF" ] && xok "xi: uninstall: the official dll is back" || xbad "xi: uninstall dll not restored"
    same "$XIR/iw4x.exe" "$FAKE_EXE" "xi: uninstall: xi's iw4x.exe is left exactly as it is" || xbad "xi: uninstall touched iw4x.exe"
    [ "$T0" = "$(xi_tree)" ] && xok "xi: uninstall: .xi/ untouched" || xbad "xi: uninstall touched .xi/"
    has "$R/x9.out" "official IW4x files are back" "xi: uninstall says so" || xbad "xi: uninstall said nothing"
    # set up again for the cases after
    xrun run "$R/download" "$R/x9b.out" --setup "$XIR"

    # X10. an unknown xi iw4x.exe hash: nothing changed, nothing started (same gate as a Steam folder)
    cp "$T/iw4x-other.exe" "$XIR/iw4x.exe"
    B=$(sha256sum < "$XIR/iw4x.dll")
    xrun run "$XIR/IW4x-32" "$R/x10.out" --play; rc=$?
    [ "$rc" != 0 ] && xok "xi: unknown iw4x.exe hash: the start exits with an error" || xbad "xi: unknown hash exited 0"
    has "$R/x10.out" "unknown hash" "xi: unknown hash changes nothing and starts nothing of ours" || xbad "xi: unknown hash not refused"
    hasnt "$R/x10.out" "command:" "xi: unknown hash: nothing is started" || xbad "xi: unknown hash started something"
    [ "$B" = "$(sha256sum < "$XIR/iw4x.dll")" ] && xok "xi: unknown hash: the dll is exactly as it was" || xbad "xi: unknown hash changed the dll"
    cp "$FAKE_EXE" "$XIR/iw4x.exe"             # the pin comes back: everything works again
    xrun run "$XIR/IW4x-32" "$R/x10b.out" --play
    has "$R/x10b.out" "command:" "xi: control: it starts again once iw4x.exe is the pinned one" || xbad "xi: control after pin failed"

    # X11. a second xi folder with no Proton: Wine only when xi has no Proton here (py); the folder is found either way
    xi_state "$XDK" installed
    xrun run "$R/download" "$R/x11.out" --setup "$XDK"
    has "$R/x11.out" "installed the IW4x-32 x64 iw4x.dll" "xi: a folder without Proton still sets up (after xi put its dll)" || xbad "xi: no-Proton setup failed"
    if [ "$IMPL" = py ]; then
        xrun run "$XDK/IW4x-32" "$R/x11b.out" --play
        if command -v wine >/dev/null 2>&1; then
            has "$R/x11b.out" "starting with Wine" "xi: no Proton here: says Wine" || xbad "xi: no-Proton not said"
            grep "command:" "$R/x11b.out" | grep -qE "^  command: wine " && xok "xi: no Proton here: starts with Wine" || xbad "xi: no-Proton not Wine"
            grep "command:" "$R/x11b.out" | grep -qF "$XDK/iw4x.exe" && xok "xi: no Proton: it is xi's iw4x.exe that Wine starts" || xbad "xi: wrong exe for Wine"
        else
            has "$R/x11b.out" "wine is not installed" "xi: no Proton and no wine: said, nothing started" || xbad "xi: no-wine not said"
        fi
    fi
    # the counterpart: with xi's Proton there, it is Proton that starts - never Wine
    xi_state "$XIR" installed
    xrun run "$XIR/IW4x-32" "$R/x11c.out" --play
    hasnt "$R/x11c.out" "command: wine" "xi: with Proton there, Wine is not used" || xbad "xi: Wine used with Proton present"
    # and a folder xi's record names but with no iw4x.exe is not a valid xi folder: not found, Steam path unchanged
    rm -f "$XDK/iw4x.exe"
    xi_state "$XDK" installed
    xrun run "$R/download" "$R/x11d.out" --setup
    hasnt "$R/x11d.out" "xi game folder" "xi: record without iw4x.exe: not an xi folder, not found" || xbad "xi: invalid folder found"
    hasnt "$R/x11d.out" "more than one place" "xi: invalid xi record: only the Steam copy, no question" || xbad "xi: question with invalid record"
    has "$R/x11d.out" "found Modern Warfare 2: $GAME" "xi: the Steam copy is what is found" || xbad "xi: Steam copy not found"
    rm -f "$XIST/state.json"

    # X12. --fix closes the leftovers of an xi Proton launch: xi's prefix in their environment is what gives them
    #     away (no SteamAppId on them); a server never (py)
    if [ "$IMPL" = py ]; then
        xi_state "$XIR" installed
        if grep -lzs "^STEAM_COMPAT_DATA_PATH=$XIR/.xi/prefix$" /proc/[0-9]*/environ >/dev/null 2>&1; then
            echo "  skip xi --fix test: a real xi Proton process runs on this machine"
        else
            env STEAM_COMPAT_DATA_PATH="$XIR/.xi/prefix" sleep 300 & XLEFT=$!
            sleep 0.5
            ( export IW4X32_GAME="$XIR"; unset IW4X32_NO_START; xrun run "$XIR/IW4x-32" "$R/x12.out" --fix )
            sleep 0.3
            kill -0 $XLEFT 2>/dev/null && xbad "--fix: an xi Proton leftover is still there" || xok "--fix: xi Proton leftover closed"
            kill $XLEFT 2>/dev/null; wait $XLEFT 2>/dev/null
            xrun run "$XIR/IW4x-32" "$R/x12b.out" --fix
            has "$R/x12b.out" "nothing of the game is running" "--fix: nothing left says so" || xbad "--fix: nothing-left not said"
        fi
        rm -f "$XIST/state.json"
    fi
    echo "KIT_XI;impl=$IMPL;cases=$XI_CASE;failed=$XI_FAIL"
    unset IW4X32_XI_STATE IW4X32_XI_HOME   # the xi hooks stop at this block: the other impl's cases start clean
done

# the kit itself, both launchers included: no 32-bit PE anywhere in the tree (backup/ is player data, never shipped)
X86=$(python3 - "$KIT_SRC" <<'EOF'
import os, struct, sys
def mach(p):
    try:
        d = open(p, "rb").read(0x1000)
        off = struct.unpack_from("<I", d, 0x3c)[0]
        return 0x14c if d[:2] == b"MZ" and d[off:off + 4] == b"PE\0\0" and struct.unpack_from("<H", d, off + 4)[0] == 0x14c else 0
    except Exception:
        return 0
out = []
for dp, dn, fn in os.walk(sys.argv[1]):
    dn[:] = [s for s in dn if s not in ("backup", "backup-x86", "__pycache__")]
    for n in fn:
        if mach(os.path.join(dp, n)):
            out.append(os.path.relpath(os.path.join(dp, n), sys.argv[1]))
print(" ".join(sorted(out)))
EOF
)
[ -z "$X86" ] && ok "x64: the kit carries no 32-bit PE file" || bad "x64: the kit carries a 32-bit PE file: $X86"
echo
echo "kit_test: $PASS passed, $FAIL failed   (tree: $T)"
[ "$FAIL" = 0 ]
