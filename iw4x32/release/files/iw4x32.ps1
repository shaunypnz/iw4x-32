# IW4x-32 for Windows - setup, start menu, auto-update, play, host a server, uninstall: all of it is this file.
# IW4x-32.bat (double-click) runs it. Linux: iw4x32.py next to it does the same steps.
#
#   IW4x-32.bat                          first time: sets everything up; then the start menu
#   IW4x-32.bat --play                   IW4x-32 (IW4x-32 servers, and normal IW4x ones)
#   IW4x-32.bat --vanilla                vanilla IW4x (the official IW4x launcher updates and starts it)
#   IW4x-32.bat --server [port]          IW4x-32 dedicated server (port 28960)
#   IW4x-32.bat --vanilla-server [port]  normal 18-player IW4x server
#   IW4x-32.bat --setup [game folder]    do the setup again, e.g. for another game folder
#   IW4x-32.bat --uninstall              put the official IW4x files back, remove the shortcuts
#   IW4x-32.bat --fix                    the game crashed / hangs and Steam will not start it: close what is left
#   --no-update  skip the update check     --dry  only print what would be started
#   --slots N    host this many players (up to what files\iw4x.dll is built for)
#   anything else goes to the game, e.g.   +connect 1.2.3.4:28960
#
# x64 only. IW4x-32 is one file, files\iw4x.dll. The game that loads it is IW4x's own 64-bit iw4x.exe, which the
# OFFICIAL IW4x launcher puts next to Steam's iw4mp.exe (Steam's own iw4mp.exe never loads an iw4x.dll: it is plain
# MW2, and it is never touched, checked or started here). Installing IW4x-32 = our x64 iw4x.dll next to iw4x.exe. Only
# the iw4x.exe whose SHA-256 is pinned below ($X64_EXE_SHA, or the pin in a signed latest.json) is accepted. None, a
# 32-bit one or an older IW4x: the official launcher updates IW4x first. Any other one: nothing in the
# game folder is changed and nothing of IW4x-32 is started. A game folder that still has the old 32-bit IW4x-32 gets
# its official files back (from files\backup\; the 32-bit copies are kept in files\backup-x86\), then the x64 layout.
#
# Setup (the first start does it by itself): finds MW2 (the folder this IW4x-32 folder is in, then every Steam
# library), copies IW4x-32 to <game>\IW4x-32 (when that game already has this IW4x-32 or a newer one, that one is
# started instead), lets the OFFICIAL IW4x launcher install IW4x when there is none (IW4x-32 never downloads IW4x's
# own files), backs up the official iw4x.dll, installs files\iw4x.dll next to iw4x.exe and makes the shortcuts.
# Versions: IW4x-32's iw4x.dll is built for one IW4x release (x, e.g. r5278); your official IW4x is y. Both are read
# from the dlls themselves. x = y: all good. Otherwise vanilla IW4x runs y and IW4x-32 runs its own x build; a y
# older than x is updated with the official launcher first.
# Every start: checks GitHub for a new IW4x and a new IW4x-32 - before the start menu, which shows both (5 s, no
# network = just start). IW4x itself is only ever updated by the official launcher. IW4x-32 is installed only from a latest.json
# signed by a key on the release key list, with every file's SHA-256 checked (all checked before any is swapped in;
# never an older release). A signed manifest is still refused when a files/legacy path leaves the kit folder, its
# base_url is not this repo on GitHub (https), its "expires" is in the past, or its "issued" predates the last
# install. The official IW4x launcher only
# runs when it is needed (it checks GitHub, which allows 60 requests an hour): to install or update IW4x, or for
# vanilla IW4x - at most every 15 minutes with its online check, in between with --skip-remote.
# A crash: a hung game or its crash reporter keeps Steam saying MW2 is running. Before every start they are
# closed (a game that still runs only after a yes); [4] in the menu / --fix does it on its own.
# xi: IW4x's own installer keeps IW4x in a folder of its own (default %USERPROFILE%\Games\IW4x) and a record of it
# in state.json inside its Electron userData. IW4x-32 works with such a folder like any other: it puts its iw4x.dll
# next to xi's iw4x.exe and starts it directly. The old IW4x launcher never runs in an xi folder and nothing under
# its .xi\ is written - xi updates IW4x itself, when the player opens xi.
# Test hooks: IW4X32_GAME, IW4X32_STEAM, IW4X32_UPDATE_URL, IW4X32_LAUNCHER_RELEASE_URL,
# IW4X32_NO_START=1 (print the command, start nothing), IW4X32_NO_SHORTCUTS=1, IW4X32_YES=1 (uninstall without asking),
# IW4X32_XI_STATE=<dir> (a dir whose state.json stands in for xi's record), IW4X32_XI_HOME=<dir> (home for xi's
# default-folder candidates), IW4X32_XI_RUNNING=1 (xi counts as running).
# IW4X32_TEST_RELEASE_KEY / IW4X32_TEST_X64_EXE_SHA are honoured only with an http://127.0.0.1: update URL (kit_test.sh).
$ErrorActionPreference = 'Stop'
$Repo = 'shaunypnz/iw4x-32'
# IW4x-32: the player count files\iw4x.dll is built for (Game::MAX_CLIENTS) - what 'host' runs
$Players = 128
$HostSlots = 32                         # IW4x-32: what a host gets who does not choose
$SlotRungs = @(32, 64, 96, 128)         # IW4x-32: what "host" may be asked for; $Players is the ceiling
$OFFICIAL_VER = 'r5562'
# the x64 layout: IW4x's own 64-bit iw4x.exe (from the official launcher, iw4x-rawfiles) loads the iw4x.dll next to
# it. Pinned: the build the DLL's engine addresses are for (a signed latest.json's "official" block may name a newer
# one). Up to v2.60 this said iw4mp.exe - Steam's file, which no player has with this hash: nothing ever started.
$X64_EXE = 'iw4x.exe'
$X64_EXE_SHA = '76218b4965cb91de4577883effd77086dc6a51a7317e77275301a10b7b39bfde'
$V1_EXE = '2609c2687dd2ffb3f32c7687ed04f57b38ef6879c14b1c546faf8bfd8f35ea6b'   # iw4x.exe of an IW4x-32 v1.x install
# IW4x-32: xi - IW4x's own installer. It installs IW4x into a folder of its own (default %USERPROFILE%\Games\IW4x)
# and keeps a record of it in state.json inside its Electron userData (%APPDATA%\<name>). An xi game folder is a
# game folder like any other for IW4x-32: our iw4x.dll goes next to xi's iw4x.exe. The old IW4x launcher never runs
# in it, nothing under its .xi\ is written, and xi updates IW4x itself - when the player opens xi.
$XiMarker = '.xi'
$XiNames = @('Xi', 'xi', 'IW4x', 'iw4x')     # the userData folder names xi's record may be under (app / product name)
$XiCommit = 'commit.json'                   # xi's journal: there while xi is changing the installation
$XiAppId = '10190'
# the IW4x-32 release keys (RSA-3072 moduli, exponent 65537): an update is taken only from a latest.json signed
# with one of them (latest.json.sig next to it) - a release that is not signed by the owner's key never reaches
# this PC. A list so a key rotation can ship the new key with a release while the old one still signs a published
# one; today's key is the only entry. IW4x-32: $ReleaseKeyNs, not one key.
$ReleaseKeyNs = (
    'b3d1e635d2cbb05774f8f9e016a111bd6f3fc2ef1d2c0010d63003ffb503b5a43bfa5e104a3b039135bb9ca8cf15a18d' +
    '0375798e2c246c884c9319c9328463600382e8eab31886ff59f1d2e0ec8eeaad642cf0f46b625b36bc4571c05f050180' +
    'f0ba99310892eb4e4bb6d5e6770b6be91d69be07bfefd598381a6a8cf9e84a5be9f94bfdbbb4dbd55f9bc8ea485630b7' +
    'de40db5b53df40efb3970f57f2fec67ec4be2a346306a1ef02f0b4db4a22babe70ac14271c152c37a2414c148d821a37' +
    'd96d2bba03dcab4e79bd976b664b3875c38ecaa29bd0d173f73a86e2937722e4635cbccac33821da93158ced0069d431' +
    'ee291697ccaee886f5afa8cf967e4f7efba9b65e25d9cad1bf377053a8f94ab9a5c1a3850307c6544bf50a5cedfab8a4' +
    'a1195926d8e13813457d590db39cca1599c622054b8fd99d576bcda8c36a31ff21970d43464923913da2082c37b669f8' +
    '483862b64fc68354e4883543c3e40757284a2912d92502fa2db1384eb192b925039a14a9ff3742537b7e94a333a307fb')
$ReleaseKeyE = '10001'
# IW4x-32: the only hosts a manifest may download kit files from - this repo, on GitHub, over https. A manifest
# that names anything else (even one signed by a listed key) is refused: the signature alone cannot point the
# downloads at somebody else's server.
$BaseUrlHosts = @("https://raw.githubusercontent.com/$Repo/", "https://github.com/$Repo/")
$Manifest = if ($env:IW4X32_UPDATE_URL) { $env:IW4X32_UPDATE_URL } else { "https://github.com/$Repo/releases/latest/download/latest.json" }
$TestHost = $Manifest.StartsWith('http://127.0.0.1:')   # kit_test.sh's fake GitHub on localhost only
if ($TestHost -and "$env:IW4X32_TEST_RELEASE_KEY") {
    # kit_test.sh's throwaway key(s), comma separated "modulus:exponent", honoured only for this fake GitHub
    $ks = @("$env:IW4X32_TEST_RELEASE_KEY" -split ',')
    $ReleaseKeyNs = @($ks | ForEach-Object { (($_ -split ':')[0]).Trim() } | Where-Object { $_ })
    $es = @($ks | ForEach-Object { $p = ($_ -split ':'); if ($p.Count -gt 1) { $p[1].Trim() } } | Where-Object { $_ })
    if ($es.Count) { $ReleaseKeyE = $es[0] }                       # every listed key keeps the same exponent
    if (-not $ReleaseKeyNs.Count) { $ReleaseKeyNs = @('0') }        # never an empty list: no key, no update
}
if ($TestHost -and "$env:IW4X32_TEST_X64_EXE_SHA" -match '^[0-9a-f]{64}$') { $X64_EXE_SHA = $env:IW4X32_TEST_X64_EXE_SHA }
$LauncherRelease = if ($env:IW4X32_LAUNCHER_RELEASE_URL) { $env:IW4X32_LAUNCHER_RELEASE_URL } else { 'https://api.github.com/repos/iw4x/launcher/releases/latest' }
# where GitHub sends "latest" names the newest official IW4x (.../releases/tag/r5562); no API call, no hourly limit
$Iw4xLatest = if ($env:IW4X32_IW4X_LATEST_URL) { $env:IW4X32_IW4X_LATEST_URL } elseif ($TestHost) { '' } else { 'https://github.com/iw4x/iw4x-client/releases/latest' }
$MW2 = 'Call of Duty Modern Warfare 2'
$Files = Split-Path -Parent $MyInvocation.MyCommand.Path      # <kit>\files: the program, backup\ and mode.txt
$Kit = Split-Path -Parent $Files                              # the IW4x-32 folder
$Game = $null
$RemoteEvery = 15 * 60         # s between the official launcher's online checks (GitHub: 60 requests an hour)
$Argv = @($args)
# what IW4x-32 v1.x, v2.0 and the v2.1 test builds had in the IW4x-32 folder; everything is IW4x-32.bat + files\ now
$Legacy = @('AI_CREDITS.txt', 'CHANGES.txt', 'SHA256SUMS.txt', 'IW4x-32 Launcher.bat', 'IW4x-32 Setup.bat',
    'Install IW4x-32.bat', 'Play IW4x-32 (IW4x launcher, no file check).bat', 'Play IW4x-32 (no update).bat',
    'Play IW4x-32.bat', 'Start IW4x-32 Server.bat', 'Uninstall IW4x-32.bat', 'install-linux.sh', 'iw4x32_update.ps1',
    'iw4x32_update.py', 'launcher-linux.sh', 'play-linux.sh', 'setup-linux.sh', 'start-server-linux.sh',
    'uninstall-linux.sh', 'server/server_iw4x32.cfg', 'server/server_vanilla.cfg',
    'latest.json', 'files/iw4x.exe')                                         # the last two: v1.x kits
$LegacyDirs = @('source')                                                    # v1.x: the patch manifests
$LegacyX86 = @('files/iw4x-native', 'files/lib/libdxvk_d3d9.so.0', 'files/runtime.txt')   # the 32-bit kits' native run

$Mode = $null; $Port = '28960'; $Dry = $false; $NoUpdate = ($env:IW4X32_NO_UPDATE -eq '1'); $Setup = $false
$SetupPath = $null; $GameArgs = @(); $Warned = $false; $Renderer = $null; $Slots = $null   # IW4x-32: --slots (files/slots.txt is the standing choice)
for ($i = 0; $i -lt $args.Count; $i++) {
    $a = "$($args[$i])"
    if ($a -eq '--play' -or $a -eq '--iw4x32') { $Mode = 'iw4x32' }
    elseif ($a -eq '--vanilla') { $Mode = 'vanilla' }
    elseif ($a -eq '--server') { $Mode = 'server' }
    elseif ($a -eq '--vanilla-server') { $Mode = 'vanilla-server' }
    elseif ($a -eq '--uninstall') { $Mode = 'uninstall' }
    elseif ($a -eq '--fix') { $Mode = 'fix' }
    elseif ($a -eq '--setup') {
        $Setup = $true
        if ($i + 1 -lt $args.Count -and "$($args[$i + 1])" -notmatch '^[-+]') { $i++; $SetupPath = "$($args[$i])" }
    }
    elseif ($a -eq '--no-update') { $NoUpdate = $true }
    elseif ($a -eq '--renderer' -and $i + 1 -lt $args.Count -and "$($args[$i + 1])" -in 'd3d9', 'vulkan', 'vulkan-rt') {
        $i++; $Renderer = [array]::IndexOf(@('d3d9', 'vulkan', 'vulkan-rt'), "$($args[$i])")
    }
    elseif ($a -eq '--slots' -and $i + 1 -lt $args.Count -and "$($args[$i + 1])" -match '^\d+$') {
        $i++; $Slots = [int]$args[$i]        # IW4x-32: host this many players (Ask-Slots keeps it on the ladder)
    }
    elseif ($a -eq '--dry' -or $a -eq '--dry-run') { $Dry = $true }
    elseif ($a -eq '--migrate') { }                      # an IW4x-32 v2.0 script forwarded here (iw4x32_update.ps1)
    elseif ($a -match '^\d+$' -and ($Mode -eq 'server' -or $Mode -eq 'vanilla-server')) { $Port = $a }
    else { $GameArgs += $a }
}

# ---- the look: colours, a box and live bars in a console; plain lines in a log or a pipe ------------------------------
# the characters are named by number: Windows PowerShell 5 reads this file as ANSI
$Live = $false; $Cols = 80
try { if (-not [Console]::IsOutputRedirected) { $Cols = [Console]::WindowWidth; $Live = $Cols -ge 72 } } catch { }
if ($Cols -lt 40) { $Cols = 80 }                        # a terminal that does not say how wide it is
$BoxChars = if ($Live) { [char[]](0x250C, 0x2510, 0x2514, 0x2518, 0x2500, 0x2502) } else { [char[]]'++++-|' }
$Full = if ($Live) { [string][char]0x2588 } else { '#' }
$Empty = if ($Live) { [string][char]0x2591 } else { '-' }
$Tick = 'x'
$checked = $false; $FoundManifest = $null               # the update check of this start is done; what it found
function Put($text, $colour = 'Gray') { Write-Host -NoNewline $text -ForegroundColor $colour }
function Say($m) { Put '[IW4x-32] ' 'Cyan'; Write-Host "$m" }
function Warn($m) { $script:Warned = $true; Write-Host "[IW4x-32] WARNING: $m" -ForegroundColor Yellow }
function Size($n) { if ($n -ge 1048576) { '{0:0.0} MB' -f ($n / 1048576) } else { "$([Math]::Max(1, [Math]::Round($n / 1024))) KB" } }
function Clear-Live { if ($Live) { Write-Host -NoNewline ("`r" + (' ' * ($Cols - 1)) + "`r") } }
function Show-Live($before, $part, $after, $width = 24) {
    # the console's current line, drawn again: text, a bar, text (nothing outside a console)
    if (-not $Live) { return }
    $n = [int][Math]::Floor([Math]::Min(1.0, [Math]::Max(0.0, $part)) * $width + 0.5)
    $room = [Math]::Max(0, $Cols - 1 - $before.Length - $width - 2)
    $after = "$after"; if ($after.Length -gt $room) { $after = $after.Substring(0, $room) }
    Put "`r$before"; Put ($Full * $n) 'Green'; Put ($Empty * ($width - $n)) 'DarkGray'; Put ('  ' + $after.PadRight($room))
}
function Show-Banner {
    # the box on top: what this is and which version
    $w = [Math]::Min(74, $Cols - 4); $h = [string]$BoxChars[4] * $w
    Write-Host ''
    Write-Host "  $($BoxChars[0])$h$($BoxChars[1])" -ForegroundColor Cyan
    foreach ($l in @(@('I W 4 x - 3 2', "$(Installed-Version)  64-bit", 'White'), @("Modern Warfare 2 - up to $Players players", '', 'DarkGray'))) {
        Put "  $($BoxChars[5])  " 'Cyan'; Put $l[0] $l[2]
        Put (' ' * [Math]::Max(1, $w - 4 - $l[0].Length - $l[1].Length)); Put $l[1] 'Green'
        Write-Host "  $($BoxChars[5])" -ForegroundColor Cyan
    }
    Write-Host "  $($BoxChars[2])$h$($BoxChars[3])" -ForegroundColor Cyan
}
function Show-Heading($t) { Write-Host ''; Write-Host "  $t" -ForegroundColor Cyan }
function Show-Check($box, $name, $version, $text, $colour = 'Green') {
    # [x] name  version  what the check found
    if (-not $version) { $version = '-' }
    Put '   ['; Put $box $colour; Put ('] ' + $name.PadRight(9) + ' ' + "$version".PadRight(12) + ' '); Write-Host $text -ForegroundColor $colour
}
function P($dir, $name) { Join-Path $dir ($name -replace '[\\/]', [IO.Path]::DirectorySeparatorChar) }
function F($name) { P $script:Files $name }
function G($name) { P $script:Game $name }
function Sha($p) { if ($p -and (Test-Path -LiteralPath $p -PathType Leaf)) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() } else { $null } }
function ShaBytes($b) { -join ([Security.Cryptography.SHA256]::Create().ComputeHash($b) | ForEach-Object { $_.ToString('x2') }) }
function Get-Bytes($url, $timeoutSec = 5, $label = '') {   # $label: a live bar with that name. 5 s: a version check must never hold up a game start
    $req = [Net.HttpWebRequest]::Create($url)
    $req.UserAgent = 'iw4x32-updater'; $req.Timeout = $timeoutSec * 1000; $req.ReadWriteTimeout = $timeoutSec * 1000
    $req.Headers.Add('Cache-Control', 'no-cache')
    $resp = $req.GetResponse()
    try {
        $ms = New-Object IO.MemoryStream
        if (-not $label) { $resp.GetResponseStream().CopyTo($ms); return , $ms.ToArray() }
        $in = $resp.GetResponseStream(); $buf = New-Object byte[] 65536; $total = $resp.ContentLength
        $clock = [Diagnostics.Stopwatch]::StartNew(); $drawn = -1000
        $name = if ($label.Length -gt 34) { $label.Substring(0, 31) + '...' } else { $label.PadRight(34) }
        while (($n = $in.Read($buf, 0, $buf.Length)) -gt 0) {
            $ms.Write($buf, 0, $n)
            if ($Live -and $total -gt 0 -and ($clock.ElapsedMilliseconds - $drawn -ge 80 -or $ms.Length -eq $total)) {
                $drawn = $clock.ElapsedMilliseconds
                $speed = Size ($ms.Length / [Math]::Max(0.05, $clock.Elapsed.TotalSeconds))
                Show-Live "   $name " ($ms.Length / $total) ('{0,3}%  {1}  {2}/s' -f [int][Math]::Floor(100 * $ms.Length / $total), (Size $total), $speed) 16
            }
        }
        if ($total -gt 0 -and $ms.Length -ne $total) { throw "the download stopped after $(Size $ms.Length) of $(Size $total)" }
        return , $ms.ToArray()
    } finally { if ($label) { Clear-Live }; $resp.Close() }
}
function Start-AskIw4x {
    # the newest official IW4x, asked while the IW4x-32 check runs: GitHub's answer comes with End-AskIw4x
    if (-not $Iw4xLatest) { return $null }
    try {
        $req = [Net.HttpWebRequest]::Create($Iw4xLatest); $req.Method = 'HEAD'; $req.UserAgent = 'iw4x32-updater'
        return @($req, $req.BeginGetResponse($null, $null))
    } catch { return $null }
}
function End-AskIw4x($ask) {
    # "r5562"; $null = could not be found out
    if (-not $ask) { return $null }
    try {
        if (-not $ask[1].AsyncWaitHandle.WaitOne(5000)) { $ask[0].Abort(); return $null }
        $resp = $ask[0].EndGetResponse($ask[1])
        try { $m = [regex]::Match("$($resp.ResponseUri)", '/tag/(r\d+)/?$') } finally { $resp.Close() }
        if ($m.Success) { return $m.Groups[1].Value }
    } catch { }
    return $null
}
function HexBytes($h) { if ($h.Length % 2) { $h = '0' + $h }; [byte[]](0..($h.Length / 2 - 1) | ForEach-Object { [Convert]::ToByte($h.Substring($_ * 2, 2), 16) }) }
function Safe-KitPath($p) {
    # a file path from latest.json's "files"/"legacy": relative, forward slashes, no drive letter or ':', no
    # backslash, no empty / "." / ".." segment, and it resolves inside the kit folder - $p when it is one, else
    # $null. One bad path refuses the whole update (nothing is written), same as a bad SHA-256.
    if (-not $p -or $p -isnot [string] -or $p.Contains(':') -or $p.Contains('\') -or $p.StartsWith('/')) { return $null }
    foreach ($seg in ($p -split '/')) { if ($seg -eq '' -or $seg -eq '.' -or $seg -eq '..') { return $null } }
    $root = [IO.Path]::GetFullPath($script:Kit).TrimEnd([IO.Path]::DirectorySeparatorChar)
    $dst = [IO.Path]::GetFullPath((Join-Path $root (($p -split '/') -join [IO.Path]::DirectorySeparatorChar)))
    if ($dst -eq $root -or $dst.StartsWith($root + [IO.Path]::DirectorySeparatorChar)) { return $p }
    return $null
}
function Parse-Time($v) {
    # a latest.json issued/expires as a UTC DateTime ($null when missing or unreadable); a naive time is UTC.
    # PS 7's ConvertFrom-Json hands ISO-8601 values over as DateTime objects, so take those as they are;
    # a string is parsed invariantly (a culture parse of ToString() drops the Z and shifts the time by the
    # UTC offset - an expired manifest would read as valid). PS 5.1 gets strings and this path.
    if ($v -is [DateTime]) {
        if ($v.Kind -eq 'Utc') { return $v }
        if ($v.Kind -eq 'Local') { return $v.ToUniversalTime() }
        return [DateTime]::SpecifyKind($v, [DateTimeKind]::Utc)
    }
    if ($v -is [DateTimeOffset]) { return $v.UtcDateTime }
    $s = "$v".Trim()
    if (-not $s) { return $null }
    $dt = [DateTime]::MinValue
    $ci = [System.Globalization.CultureInfo]::InvariantCulture
    if (-not [DateTime]::TryParse($s, $ci, [System.Globalization.DateTimeStyles]::RoundtripKind, [ref]$dt)) { return $null }
    if ($dt.Kind -eq 'Local') { return $dt.ToUniversalTime() }
    return [DateTime]::SpecifyKind($dt, [DateTimeKind]::Utc)
}
function Base-UrlOk($b) {
    # a manifest's download host: this repo on GitHub over https ($BaseUrlHosts) - and in the localhost test
    # mode (kit_test.sh) only that same fake GitHub, the manifest's own host and port
    if ($b -and "$b".StartsWith($BaseUrlHosts, [StringComparison]::Ordinal)) { return $true }
    if ($TestHost) {
        $origin = ('http://' + ([Uri]$Manifest).Authority + '/')
        return [bool]("$b".StartsWith($origin, [StringComparison]::Ordinal))
    }
    return $false
}
function Test-Manifest($m) {
    # everything an update may only do when it holds - throw REFUSED otherwise. The signature is verified before
    # this runs; this is what a valid signature does NOT buy a manifest (security review M2 + M3):
    # every "files"/"legacy" path stays inside the kit folder, base_url is this repo on GitHub over https, an
    # expired release is not installed, and a manifest older than what this kit last installed is never used.
    if (-not $m) { throw 'REFUSED: latest.json is not a manifest object' }
    if (-not (Base-UrlOk $m.base_url)) {
        if ("$($m.base_url)".StartsWith('http://127.0.0.1:')) {
            throw "REFUSED: latest.json downloads from another localhost ($("$($m.base_url)".Substring(0, [Math]::Min(60, "$($m.base_url)".Length)))...) - that is not GitHub" }
        $s = "$($m.base_url)"; if ($s.Length -gt 60) { $s = $s.Substring(0, 60) + '...' }
        throw "REFUSED: latest.json downloads from a foreign base_url ($s) - only $($BaseUrlHosts -join ' and ') are allowed"
    }
    $props = @($m.files.PSObject.Properties)
    if (-not $m.files -or -not $props.Count) { throw 'REFUSED: latest.json has no "files"' }
    $names = @($props | ForEach-Object { $_.Name }) + @($m.legacy | Where-Object { "$_" })
    foreach ($p in $names) {
        if (-not (Safe-KitPath "$p")) {
            $s = "$p"; if ($s.Length -gt 60) { $s = $s.Substring(0, 60) + '...' }
            throw "REFUSED: latest.json names a path outside the kit folder ($s) - nothing was changed"
        }
    }
    if ($m.PSObject.Properties.Name -contains 'expires') {
        $x = Parse-Time $m.expires
        if ($x -and [DateTime]::UtcNow -ge $x) { throw 'REFUSED: the update information is out of date' }   # an old manifest must never install files
    }
    if ($m.PSObject.Properties.Name -contains 'issued') {
        $t = Parse-Time $m.issued
        $recf = P $script:Kit 'issued.txt'
        $rec = if (Test-Path -LiteralPath $recf) { Parse-Time ((Get-Content -LiteralPath $recf -Raw).Trim()) } else { $null }
        if ($t -and $rec -and $t -lt $rec) {
            throw "REFUSED: the release on GitHub was published $("$($m.issued)".Substring(0, 10)), before what this IW4x-32 last installed $("$rec".Substring(0, 10)) - not downgrading"
        }
    }
    return $m
}
function Record-Issued($m) {
    # remember the signed manifest's "issued" next to the version marker (README.txt, one level above files\):
    # a manifest published BEFORE this install is never accepted afterwards, whatever it claims its version is
    if ($m.PSObject.Properties.Name -notcontains 'issued') { return }
    $t = Parse-Time $m.issued
    if (-not $t) { return }
    try { Set-Content -LiteralPath (P $script:Kit 'issued.txt') -Value $t.ToString('o') -Encoding ASCII } catch { }
}
function Get-Manifest($timeoutSec = 5) {
    # latest.json - only when latest.json.sig proves one of the release keys signed exactly these bytes (RSA
    # PKCS#1 v1.5 SHA-256, the release pipeline's own check) AND Test-Manifest holds (confined paths, pinned
    # host, not expired, no rollback below what this kit last installed)
    $data = Get-Bytes $Manifest $timeoutSec
    try { $sig = [Convert]::FromBase64String([Text.Encoding]::ASCII.GetString((Get-Bytes ($Manifest + '.sig') $timeoutSec)).Trim()) }
    catch { throw "UNSIGNED: no signature for latest.json" }
    $ok = $false
    foreach ($kn in $ReleaseKeyNs) {
        $p = New-Object Security.Cryptography.RSAParameters
        $p.Modulus = HexBytes $kn; $p.Exponent = HexBytes $ReleaseKeyE
        $rsa = [Security.Cryptography.RSA]::Create()
        try {
            $rsa.ImportParameters($p)
            if ($rsa.VerifyData($data, $sig, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)) { $ok = $true; break }
        } catch { }
        finally { $rsa.Dispose() }
    }
    if (-not $ok) { throw "UNSIGNED: latest.json is not signed by the IW4x-32 release key" }
    Test-Manifest (([Text.Encoding]::UTF8.GetString($data) | ConvertFrom-Json))
}
function Get-Json($url, $timeoutSec = 5) { [Text.Encoding]::UTF8.GetString((Get-Bytes $url $timeoutSec)) | ConvertFrom-Json }
function VNum($v) { (([regex]::Matches("$v", '\d+') | ForEach-Object { '{0:D6}' -f [int]$_.Value }) -join '.') }
function KVer($v) {
    # an IW4x-32 version's order: vMAJOR.MINOR only - the -rNNNN (v2.6-r5278) names the IW4x it is built for
    $m = [regex]::Match("$v", '^v(\d+)\.(\d+)')
    if ($m.Success) { '{0:D6}.{1:D6}' -f [int]$m.Groups[1].Value, [int]$m.Groups[2].Value } else { '000000.000000' }
}
function Interactive { -not [Console]::IsInputRedirected }
function Wait-Close { if (Interactive) { Read-Host 'Press Enter to close' | Out-Null } }
function Is-Game($d) {
    if (-not $d -or -not (Test-Path -LiteralPath $d -PathType Container)) { return $false }
    foreach ($e in 'iw4mp.exe', 'iw4x.exe', 'iw2mp.exe') { if (Test-Path -LiteralPath (Join-Path $d $e)) { return $true } }
    return $false
}
function Installed-Version($dir) {
    $f = P $(if ($dir) { $dir } else { $Kit }) 'README.txt'
    if (Test-Path -LiteralPath $f) { $m = [regex]::Match((Get-Content -LiteralPath $f -TotalCount 1), 'IW4x-32 (v[\d.]+(?:-r\d+)?)'); if ($m.Success) { return $m.Groups[1].Value } }
    return 'v0'
}
function Game-Running {
    @(Get-Process -Name iw4mp, iw4x -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Game, [StringComparison]::OrdinalIgnoreCase) }).Count -gt 0
}
function Get-State {
    # files\state.json: when the official launcher last checked online
    try { return (Get-Content -LiteralPath (F 'state.json') -Raw | ConvertFrom-Json) } catch { return $null }
}
function Save-RemoteCheck {
    try { $s = Get-State; $h = @{}; if ($s) { foreach ($pr in $s.PSObject.Properties) { $h[$pr.Name] = $pr.Value } }
        $h['launcher_remote_at'] = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
        Set-Content -LiteralPath (F 'state.json') -Value ($h | ConvertTo-Json) -Encoding ASCII } catch { }
}
function Remote-Due {
    $s = Get-State
    $at = if ($s -and $s.launcher_remote_at) { [double]$s.launcher_remote_at } else { 0 }
    return ([DateTimeOffset]::UtcNow.ToUnixTimeSeconds() - $at) -gt $RemoteEvery
}
function Save-GameChoice($g) {
    # files\state.json: the game folder the player picked when MW2 is in more than one place - never asked again
    try { $h = @{}; $s = Get-State; if ($s) { foreach ($pr in $s.PSObject.Properties) { $h[$pr.Name] = $pr.Value } }
        $h['game'] = "$g"
        Set-Content -LiteralPath (F 'state.json') -Value ($h | ConvertTo-Json) -Encoding ASCII } catch { }
}
$DllCache = @{}
function Dll-Info($p) {
    # (the IW4x release an iw4x.dll is, whether it is IW4x-32's): both are in its strings ("IW4x-32 r5510-244" /
    # "IW4x r5278", "iw4x32"). IW4x-32 2026-12-11: our dlls name themselves ("IW4x-32 r<rev>-<build>"); official
    # ones and our older builds say "IW4x r<rev>" - read either, the release (r<rev>) is what x and y are
    if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { return @($null, $false) }
    $fi = Get-Item -LiteralPath $p
    $key = "$p|$($fi.Length)|$($fi.LastWriteTimeUtc.Ticks)"
    if (-not $DllCache.ContainsKey($key)) {
        $t = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($p))
        $m = [regex]::Match($t, 'IW4x-32 (r\d{4,})-\d+|IW4x \(?(r\d{4,})')
        $v = $null; if ($m.Success) { $v = if ($m.Groups[1].Success) { $m.Groups[1].Value } else { $m.Groups[2].Value } }
        $DllCache[$key] = @($v, [regex]::IsMatch($t, '(?i)iw4x32'))
    }
    return $DllCache[$key]
}
function Pe-Machine($p) {
    # 'x86' / 'x64' from a PE file's COFF header (0x14c / 0x8664), $null for anything else. IW4x-32 is x64 only: a
    # 32-bit PE is never installed by this kit.
    if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { return $null }
    try {
        $fs = [IO.File]::OpenRead($p)
        try {
            $h = New-Object byte[] 64; if ($fs.Read($h, 0, 64) -lt 64 -or $h[0] -ne 0x4D -or $h[1] -ne 0x5A) { return $null }
            $off = [BitConverter]::ToInt32($h, 0x3c); if ($off -lt 0 -or $off -gt ($fs.Length - 6)) { return $null }
            [void]$fs.Seek($off, 'Begin'); $pe = New-Object byte[] 6; if ($fs.Read($pe, 0, 6) -lt 6) { return $null }
        } finally { $fs.Dispose() }
    } catch { return $null }
    if ($pe[0] -ne 0x50 -or $pe[1] -ne 0x45 -or $pe[2] -ne 0 -or $pe[3] -ne 0) { return $null }
    switch ([BitConverter]::ToUInt16($pe, 4)) { 0x14c { return 'x86' } 0x8664 { return 'x64' } default { return $null } }
}
function Bits($p) { switch (Pe-Machine $p) { 'x64' { ' (64-bit)' } 'x86' { ' (32-bit)' } default { '' } } }
function Built-For { $v = (Dll-Info (F 'iw4x.dll'))[0]; if ($v) { $v } else { $OFFICIAL_VER } }   # x
function Official-Dll { if ((Dll-Info (G 'iw4x.dll'))[1]) { F 'backup/iw4x.dll' } else { G 'iw4x.dll' } }
function Iw4x-Version { (Dll-Info (Official-Dll))[0] }   # y: the official IW4x release in the game folder ($null = unknown)
function Version-Status {
    $x = Built-For; $y = Iw4x-Version
    if (-not $y) { return "IW4x-32 is built for IW4x $x - the version of your IW4x is unknown" }
    if ($y -eq $x) { return "IW4x-32 is built for IW4x $x, your IW4x is $y - they match" }
    $rel = if ((VNum $y) -gt (VNum $x)) { 'newer' } else { 'older' }
    return "IW4x-32 is built for IW4x $x, your IW4x is $y ($rel) - vanilla IW4x runs $y, IW4x-32 runs its own $x build"
}
function Backup-Dll {
    # the official iw4x.dll in the game folder becomes the backup - never an IW4x-32 one (e.g. an older release's),
    # never a 32-bit one (the old 32-bit IW4x's: it is kept in files\backup-x86\)
    $g = G 'iw4x.dll'
    if (-not (Test-Path -LiteralPath $g -PathType Leaf) -or (Dll-Info $g)[1] -or (Pe-Machine $g) -eq 'x86') { return }
    New-Item -ItemType Directory -Force -Path (F 'backup') | Out-Null
    Copy-Item -LiteralPath (G 'iw4x.dll') -Destination (F 'backup/iw4x.dll') -Force
}
function Install-Ours {
    $src = F 'iw4x.dll'; $tmp = G 'iw4x.dll.iw4x32-new'
    if ((Pe-Machine $src) -eq 'x86') { throw 'files\iw4x.dll is a 32-bit file - IW4x-32 is x64 only; nothing was installed' }
    Copy-Item -LiteralPath $src -Destination $tmp -Force
    Move-Item -LiteralPath $tmp -Destination (G 'iw4x.dll') -Force
    if ((Sha (G 'iw4x.dll')) -ne (Sha $src)) { throw 'installing iw4x.dll failed (antivirus?)' }
}
function Restore-V1Exe {
    # an IW4x-32 v1.x install put its own iw4x.exe in the game folder: the official one comes back from backup\
    if ((Sha (G 'iw4x.exe')) -ne $V1_EXE) { return }
    foreach ($b in 'backup/iw4x.exe', 'backup-x86/iw4x.exe') {
        $h = Sha (F $b)
        if ($h -and $h -ne $V1_EXE) {
            Say 'an older IW4x-32 replaced iw4x.exe - putting your official one back'
            Copy-Item -LiteralPath (F $b) -Destination (G 'iw4x.exe') -Force   # a restore from backup only
            return
        }
    }
    Say 'an older IW4x-32 replaced your iw4x.exe and there is no backup of it - the official IW4x launcher repairs it'
    Remove-Item -LiteralPath (G 'iw4x.exe') -Force
}
# ---- the x64 layout: our x64 iw4x.dll next to IW4x's pinned x64 iw4x.exe ---------------------------------------
function X64-Pin($m) {
    # the expected SHA-256 of IW4x's x64 iw4x.exe: the signed release's pin when online, the built-in one otherwise
    if ($m -and $m.official) { $w = "$($m.official.$X64_EXE)"; if ($w -match '^[0-9a-f]{64}$') { return $w } }
    return $X64_EXE_SHA
}
function Check-Exe($m) {
    # an unknown iw4x.exe hash: leave the game as it is and start nothing of ours
    $have = Sha (G $X64_EXE); $want = X64-Pin $m
    if ($have -eq $want) { return }
    $script:UnknownExe = $true
    if (-not $have -or (Pe-Machine (G $X64_EXE)) -eq 'x86') {
        throw "IW4x's 64-bit $X64_EXE is not in $Game and the official IW4x launcher did not put it there - is the internet working? GitHub allows only so many downloads an hour: start IW4x-32 again a little later"
    }
    throw "IW4x's x64 $X64_EXE in $Game has an unknown hash ($($have.Substring(0, 16))..., IW4x-32 is made for $($want.Substring(0, 16))...) - nothing was changed and nothing of IW4x-32 is started. An IW4x-32 update for this IW4x follows; vanilla IW4x still runs: IW4x-32.bat --vanilla"
}
function Ensure-Exe($m) {
    # IW4x's 64-bit iw4x.exe in the game folder. None there, a 32-bit one, or one of an IW4x older than the one IW4x-32
    # is built for: the official launcher installs / updates IW4x. A 64-bit one we do not know next to an IW4x that is
    # new enough is left alone (Check-Exe refuses). In an xi game folder the old launcher never runs: xi updates
    # IW4x itself, so a missing or older one is said and nothing is changed (Xi-Startable).
    if (Xi-IsGame) {
        $why = Xi-Startable
        if ($why) { Say $why; $script:UnknownExe = $true; throw $why }
        Check-Exe $m                                   # xi's iw4x.exe: the pinned one runs, an unknown one refuses
        return
    }
    if ((Sha (G $X64_EXE)) -eq (X64-Pin $m)) { return }
    $y = Iw4x-Version
    if ((Pe-Machine (G $X64_EXE)) -ne 'x64' -or ($y -and (VNum $y) -lt (VNum (Built-For)))) {
        Say "IW4x's 64-bit $X64_EXE is not here yet - the official IW4x launcher gets it"
        Install-Official | Out-Null
    }
    Check-Exe $m
}
function Migrate-X86 {
    # a game folder with the old 32-bit IW4x-32 (v2.56 and older): the official files go back first, the 32-bit
    # copies move to files\backup-x86\, then the x64 layout is installed by the caller. Nothing here removes the
    # official files: a player is never left without a startable game.
    $g = G 'iw4x.dll'; $bakDll = F 'backup/iw4x.dll'; $bakExe = F 'backup/iw4x.exe'
    $oursX86 = (Dll-Info $g)[1] -and (Pe-Machine $g) -eq 'x86'
    if (-not ($oursX86 -or (Test-Path -LiteralPath $bakExe) -or (Pe-Machine $bakDll) -eq 'x86' -or (Sha (G 'iw4x.exe')) -eq $V1_EXE)) { return $false }
    Say 'the 32-bit IW4x-32 is installed here - putting the official IW4x files back, then IW4x-32 x64 goes in'
    Restore-V1Exe
    if ((Test-Path -LiteralPath $bakExe) -and -not (Test-Path -LiteralPath (G 'iw4x.exe'))) { Copy-Item -LiteralPath $bakExe -Destination (G 'iw4x.exe') -Force }   # a restore from backup only
    if ($oursX86) {
        if (Sha $bakDll) {
            $tmp = G 'iw4x.dll.iw4x32-off'
            Copy-Item -LiteralPath $bakDll -Destination $tmp -Force
            Move-Item -LiteralPath $tmp -Destination $g -Force
        } else { Remove-Item -LiteralPath $g -Force }   # ours out; the official launcher repairs IW4x
    }
    $x86 = F 'backup-x86'
    foreach ($n in 'iw4x.dll', 'iw4x.exe', 'iw4x.exe.sha256') {
        $p = F "backup/$n"
        if (-not (Test-Path -LiteralPath $p -PathType Leaf) -or ($n -eq 'iw4x.dll' -and (Pe-Machine $p) -ne 'x86')) { continue }
        New-Item -ItemType Directory -Force -Path $x86 | Out-Null
        Move-Item -LiteralPath $p -Destination (P $x86 $n) -Force
    }
    if ((Pe-Machine $g) -eq 'x86' -and -not (Dll-Info $g)[1] -and -not (Test-Path -LiteralPath (P $x86 'iw4x.dll'))) {
        New-Item -ItemType Directory -Force -Path $x86 | Out-Null
        Copy-Item -LiteralPath $g -Destination (P $x86 'iw4x.dll') -Force   # the official 32-bit one: kept
    }
    foreach ($n in $LegacyX86) { Remove-Item -LiteralPath (P $Kit $n) -Force -ErrorAction SilentlyContinue }
    Say 'the official files are back (32-bit copies in files\backup-x86\)'
    return $true
}
# ---- xi: IW4x's own installer - a game folder xi made (state.json record, .xi\, its own Proton) ----------------------
function Xi-UserDataDirs {
    # the Electron userData folders xi's record (state.json) may be in - its app / product name. Nothing here may
    # throw: it runs on every start, and a folder that is not there simply has no record in it.
    $h = if ($env:IW4X32_XI_HOME) { $env:IW4X32_XI_HOME }
         elseif ($env:USERPROFILE) { $env:USERPROFILE }
         else { [Environment]::GetFolderPath('UserProfile') }
    if (-not $h) { return @() }
    # xi's userData per platform: %APPDATA%\<name> on Windows, $XDG_CONFIG_HOME/<name> (or ~/.config) elsewhere
    $base = if ($env:OS -eq 'Windows_NT') {
        if ($env:APPDATA) { $env:APPDATA } else { Join-Path (Join-Path $h 'AppData') 'Roaming' }
    } else {
        if ($env:XDG_CONFIG_HOME) { $env:XDG_CONFIG_HOME } else { Join-Path $h '.config' }
    }
    return @($XiNames | ForEach-Object { Join-Path $base $_ })
}
function Xi-State {
    # xi's record: {"version": 2, "installation": {"root": ..., "phase": "installed" | "installing"}} -> the
    # installation block, or $null. A record that is missing, corrupt or unreadable counts as none: it never blocks
    # a start, the search simply goes on.
    $paths = @()
    if ($env:IW4X32_XI_STATE) { $paths = @(Join-Path $env:IW4X32_XI_STATE 'state.json') }
    else { $paths = @(Xi-UserDataDirs | ForEach-Object { Join-Path $_ 'state.json' }) }
    foreach ($p in $paths) {
        try { $j = Get-Content -LiteralPath $p -Raw -ErrorAction Stop | ConvertFrom-Json } catch { continue }
        if (-not $j -or -not $j.installation) { continue }
        if ("$($j.installation.root)") { return $j.installation }
    }
    return $null
}
function Xi-Candidates {
    # the game folders to look at for xi, most likely first: the one xi's record names, then the defaults
    # %USERPROFILE%\Games\IW4x and <drive>\Games\IW4x (xi's own defaults). Only these - never a whole-drive scan.
    $out = @()
    $i = Xi-State
    if ($i -and "$($i.root)") {
        $r = [IO.Path]::GetFullPath([Environment]::ExpandEnvironmentVariables("$($i.root)"))
        if ($out -notcontains $r) { $out += $r }
    }
    $h = if ($env:IW4X32_XI_HOME) { $env:IW4X32_XI_HOME }
         elseif ($env:USERPROFILE) { $env:USERPROFILE }
         else { [Environment]::GetFolderPath('UserProfile') }
    if ($h) {
        $d = [IO.Path]::GetFullPath((Join-Path (Join-Path $h 'Games') 'IW4x'))
        if ($out -notcontains $d) { $out += $d }
    }
    # Windows only: xi also defaults to <drive>\Games\IW4x on the other drives. Only drive-letter drives are
    # looked at - never a whole-drive scan, and never another platform's mounts.
    if ($env:OS -eq 'Windows_NT') {
        foreach ($drv in @([IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.DriveType -eq 'Fixed' -and $_.Name -match '^[A-Za-z]:' })) {
            $d = [IO.Path]::GetFullPath((Join-Path $drv.Name 'Games\IW4x'))
            if ($out -notcontains $d) { $out += $d }
        }
    }
    return @($out)
}
function Xi-Folder {
    # xi's game folder, or $null: a candidate counts only with .xi\ in it AND xi's iw4x.exe in it
    foreach ($r in @(Xi-Candidates)) {
        if ((Test-Path -LiteralPath (Join-Path $r $XiMarker) -PathType Container -ErrorAction Ignore) -and
            (Test-Path -LiteralPath (Join-Path $r $X64_EXE) -PathType Leaf -ErrorAction Ignore)) { return $r }
    }
    return $null
}
function Xi-IsGame { $Game -and (Xi-Folder) -and ((Xi-Folder) -ieq $Game) }
function Xi-Busy {
    # xi is changing the installation right now: its journal (.xi\commit.json) is there, xi itself runs, or its
    # record says the installation is not finished (phase "installing")
    if ($env:IW4X32_XI_RUNNING -eq '1') { return $true }
    $i = Xi-State
    if ($i -and "$($i.phase)" -eq 'installing') { return $true }
    foreach ($r in @(Xi-Candidates)) {
        if (Test-Path -LiteralPath (Join-Path $r (Join-Path $XiMarker $XiCommit)) -ErrorAction Ignore) { return $true }
    }
    return $false
}
function Xi-Startable {
    # $null = an xi game folder IW4x-32 may put itself in; otherwise why it may not. xi updates IW4x itself - the
    # old IW4x launcher never runs here - so a missing or older IW4x is the player's one step in xi, not ours.
    $r = Xi-Folder
    if (-not $r) { return $null }
    if (Xi-Busy) {
        return 'xi is changing the installation (.xi\commit.json is there, xi is running, or its record says the installation is not finished) - IW4x-32 installs nothing while that goes on'
    }
    if (-not (Test-Path -LiteralPath (Join-Path $r 'iw4x.dll') -PathType Leaf)) {
        return 'xi has not put IW4x''s own iw4x.dll here yet - open xi once, it updates IW4x, then start IW4x-32 again'
    }
    $y = (Dll-Info (Join-Path $r 'iw4x.dll'))[0]
    if ($y -and (VNum $y) -lt (VNum (Built-For))) {
        return "your IW4x $y is older than $(Built-For) (IW4x-32 is built for it) - open xi once, it updates IW4x, then start IW4x-32 again"
    }
    return $null
}

# ---- the official IW4x launcher: it installs and updates IW4x itself -------------------------------------------
function Ensure-Launcher {
    $p = @('iw4x-launcher', 'iw4x-launcher.exe') | ForEach-Object { G $_ } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($p) { return $p }
    try {
        $rel = Get-Json $LauncherRelease
        $asset = @($rel.assets | Where-Object { $_.name -like '*-x86_64-windows.zip' }) | Select-Object -First 1
        $data = Get-Bytes $asset.browser_download_url 120 'official IW4x launcher'
    } catch { Say 'the official IW4x launcher is not in the game folder and could not be downloaded - no internet?'; return $null }
    if (('sha256:' + (ShaBytes $data)) -ne "$($asset.digest)".ToLower()) { Say 'download check failed for the IW4x launcher'; return $null }
    $tmp = P $Files ('.launcher-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    try {
        New-Item -ItemType Directory -Force -Path $tmp | Out-Null
        $zip = P $tmp 'iw4x.zip'
        [IO.File]::WriteAllBytes($zip, $data)
        Expand-Archive -LiteralPath $zip -DestinationPath (P $tmp 'x')
        $got = @(Get-ChildItem -LiteralPath (P $tmp 'x') -Recurse -File | Where-Object { $_.Name -eq 'iw4x-launcher.exe' }) | Select-Object -First 1
        if (-not $got) { Say 'the IW4x launcher download has no iw4x-launcher.exe in it'; return $null }
        $dst = G 'iw4x-launcher.exe'
        Move-Item -LiteralPath $got.FullName -Destination $dst -Force
    } finally { Remove-Item -LiteralPath $tmp -Recurse -Force -ErrorAction SilentlyContinue }
    Say "downloaded the official IW4x launcher $($rel.tag_name)"
    return $dst
}
function Run-Launcher($launcherArgs, $remote = $true) {
    # the official IW4x launcher; $remote = $false: --skip-remote (no GitHub, no file check). The official iw4x.dll
    # goes back in first - its file check finds IW4x-32's and downloads the official one again otherwise. Never in an
    # xi game folder: xi keeps and updates its own IW4x, the old launcher has no part there.
    if (Xi-IsGame) { Say 'the official IW4x launcher never runs in an xi game folder - open xi once, it updates IW4x'; return $null }
    $launcher = Ensure-Launcher
    if (-not $launcher) { return $null }
    Put-OfficialDll | Out-Null
    $la = @($launcherArgs | Where-Object { $_ })
    if (-not $remote) { $la += '--skip-remote' } else { Save-RemoteCheck }
    if ($la.Count) { return Start-Process -FilePath $launcher -ArgumentList $la -WorkingDirectory $Game -Wait -PassThru }
    return Start-Process -FilePath $launcher -WorkingDirectory $Game -Wait -PassThru
}
function Install-Official {
    Say 'the official IW4x launcher installs / updates IW4x (this can take a few minutes the first time) ...'
    return [bool](Run-Launcher '--skip-launch')
}
function Put-OfficialDll {
    if ((Dll-Info (G 'iw4x.dll'))[1] -and (Sha (F 'backup/iw4x.dll'))) {
        $tmp = G 'iw4x.dll.iw4x32-off'
        Copy-Item -LiteralPath (F 'backup/iw4x.dll') -Destination $tmp -Force
        Move-Item -LiteralPath $tmp -Destination (G 'iw4x.dll') -Force
        return $true
    }
    return $false
}
function Restore-Official {
    # put the official IW4x iw4x.dll back - what vanilla IW4x and a vanilla server start from
    if (Put-OfficialDll) { Say 'put the official IW4x iw4x.dll back' }
    Restore-V1Exe
}

# ---- updates and repairs ---------------------------------------------------------------------------------------
function Repair($m) {
    # IW4x-32's x64 iw4x.dll belongs next to the pinned iw4x.exe whenever IW4x-32 starts: an old 32-bit IW4x-32 is
    # migrated first; an unknown iw4x.exe changes nothing; the official IW4x launcher (vanilla, its file check)
    # puts the official one back - a new official one becomes the backup. An IW4x older than the one IW4x-32 is built
    # for is updated first; a newer one stays (vanilla runs it, IW4x-32 runs its own build).
    Migrate-X86 | Out-Null
    Ensure-Exe $m
    if ((Xi-IsGame) -and -not (Test-Path -LiteralPath (G 'iw4x.dll'))) {
        $script:UnknownExe = $true
        throw "xi has not put IW4x's iw4x.dll here - open xi once, it updates IW4x, then start IW4x-32 again"
    }
    if (-not (Test-Path -LiteralPath (G 'iw4x.dll')) -and -not (Sha (F 'backup/iw4x.dll'))) {
        Say 'IW4x is not installed here - the official IW4x launcher installs it'; Install-Official | Out-Null
        if (-not (Test-Path -LiteralPath (G 'iw4x.dll'))) { throw 'IW4x is not installed in the game folder' }
    }
    $ours = Sha (F 'iw4x.dll')
    $gh = Sha (G 'iw4x.dll')
    if ($gh -and $gh -ne $ours -and -not (Dll-Info (G 'iw4x.dll'))[1]) {
        if ($gh -eq (Sha (F 'backup/iw4x.dll'))) { $w = if (Xi-IsGame) { '(xi restored it?)' } else { '(IW4x launcher?)' }; Say "the official IW4x iw4x.dll is back $w - putting IW4x-32 back" }
        elseif ((Pe-Machine (G 'iw4x.dll')) -eq 'x86') { Say 'the game folder has the old 32-bit IW4x iw4x.dll - kept in files\backup-x86\, IW4x-32 x64 goes in' }
        else {
            $v = Iw4x-Version; if (-not $v) { $v = '(unknown version)' }
            Say "the official IW4x launcher installed IW4x $v$(Bits (G 'iw4x.dll')) - kept as your vanilla IW4x"; Backup-Dll
        }
    }
    Update-Iw4x
    if ((Sha (G 'iw4x.dll')) -ne $ours) { Install-Ours }
}
function Update-Iw4x {
    # y older than x: the official IW4x launcher updates IW4x (at most every 15 min - it asks GitHub). Never in an
    # xi game folder: xi updates IW4x itself - the player opens xi once (Xi-Startable says so).
    $x = Built-For; $y = Iw4x-Version
    if (-not $y -or (VNum $y) -ge (VNum $x)) { return }
    if (Xi-IsGame) { Say "your IW4x $y is older than $x (IW4x-32 is built for it) - open xi once, it updates IW4x, then start IW4x-32 again"; return }
    if (-not (Remote-Due)) { Say "your IW4x $y is older than $x (IW4x-32 is built for it) - the IW4x launcher tried less than 15 min ago"; return }
    Say "your IW4x $y is older than $x (IW4x-32 is built for it) - the official IW4x launcher updates it ..."
    $p = Run-Launcher '--skip-launch'
    if ($p -and (Test-Path -LiteralPath (G 'iw4x.dll'))) { Backup-Dll }
    if ((VNum (Iw4x-Version)) -lt (VNum $x)) { Say "the IW4x launcher did not update IW4x (exit $(if ($p) { $p.ExitCode } else { '-' })) - start again later to retry" }
}
function Update-Kit($m) {
    # every file of the release whose SHA-256 differs: download all, check all, then swap them in
    $skip = @(@($m.legacy) | Where-Object { $_ -ne 'files/iw4x.dll' })   # "legacy" only keeps the 32-bit launchers off the x64 dll
    $all = @($m.files.PSObject.Properties); $n = 0
    $todo = @(foreach ($t in $all) {
        $n++; Show-Live '   checking files  ' ($n / $all.Count) "$n of $($all.Count)  $($t.Name)"
        if ($skip -notcontains $t.Name -and (Sha (P $Kit $t.Name)) -ne $t.Value) { $t }
    })
    Clear-Live
    # README.txt says which version this is: last, so that a swap that breaks off half way is done again at the next start
    $todo = @($todo | Where-Object { $_.Name -ne 'README.txt' }) + @($todo | Where-Object { $_.Name -eq 'README.txt' })
    Say "IW4x-32 $($m.version): downloading $($todo.Count) file(s) ..."
    $stage = P $Files ('.update-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    try {
        $n = 0
        foreach ($t in $todo) {
            $n++; $step = "[$("$n".PadLeft("$($todo.Count)".Length))/$($todo.Count)] $($t.Name)"
            $url = $m.base_url + ((($t.Name -split '/') | ForEach-Object { [Uri]::EscapeDataString($_) }) -join '/')
            $data = Get-Bytes $url 120 $step
            if ((ShaBytes $data) -ne $t.Value) { throw "download check failed for $($t.Name) - nothing was changed" }
            $dst = P $stage $t.Name
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
            [IO.File]::WriteAllBytes($dst, $data)
            if ($Live) { Put "   $step  "; Write-Host "$(Size $data.Length) - SHA-256 checked" -ForegroundColor DarkGray }
        }
        $n = 0
        foreach ($t in $todo) {   # all verified: swap in (this script is already loaded; the .bat is one line)
            $dst = P $Kit $t.Name
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
            Move-Item -LiteralPath (P $stage $t.Name) -Destination $dst -Force
            $n++; Show-Live '   installing      ' ($n / $todo.Count) "$n of $($todo.Count)"
        }
        Clear-Live
        if ($Live) { Write-Host "   installed $($todo.Count) file(s)" -ForegroundColor Green }
    } finally { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}
function Finish-X64Update($m) {
    # the 32-bit IW4x-32 (v2.56 and older) updated itself to this launcher: it cannot start the x64 iw4x.dll, so
    # latest.json has it leave that file alone ("legacy") and play its own once more. Here the x64 one follows.
    if ((Pe-Machine (F 'iw4x.dll')) -ne 'x86') { return }
    if (Game-Running) { $script:UnknownExe = $true; throw 'close the game first - IW4x-32 is moving to the 64-bit version' }
    Say 'IW4x-32 is 64-bit now - getting the new version (this happens once) ...'
    try { if (-not $m) { $m = Get-Manifest 30 } }
    catch { $script:UnknownExe = $true; throw 'the 64-bit IW4x-32 could not be downloaded - check your internet connection and start IW4x-32 again' }
    Update-Kit $m
    Record-Issued $m
}
function Show-Iw4xCheck($latest) {
    # what the check says about the official IW4x: the official launcher is the one that updates it
    $x = Built-For; $y = Iw4x-Version
    if ($y -and (VNum $y) -lt (VNum $x)) { Show-Check '!' 'IW4x' $y "old - the official launcher updates it to $x or newer" 'Yellow' }
    elseif (-not $latest) { Show-Check '-' 'IW4x' $y 'not checked (no internet?)' 'Yellow' }
    elseif ($y -and (VNum $y) -ge (VNum $latest)) { Show-Check $Tick 'IW4x' $y 'up to date' }
    else { Show-Check '!' 'IW4x' $y "$latest is out - playing vanilla IW4x updates it" 'Yellow' }
}
function Check-Updates {
    # before the start menu (or before a --play): is there a new IW4x, a new IW4x-32? A new IW4x-32 is installed here,
    # every changed file downloaded and checked. Returns why it could not be, $null = fine.
    $script:checked = $true
    $have = Installed-Version
    $m = $null; $note = $null; $failed = $null
    $before = "$env:IW4X32_UPDATED_FROM"; $env:IW4X32_UPDATED_FROM = $null   # the old launcher just updated and started this one
    Show-Banner
    Show-Heading 'CHECKING FOR UPDATES'
    if ($NoUpdate -and -not $before) {
        Show-Check '-' 'IW4x' (Iw4x-Version) 'check skipped' 'DarkGray'
        Show-Check '-' 'IW4x-32' $have 'check skipped' 'DarkGray'
        return $null
    }
    if ($Live) { Put '   asking GitHub about IW4x and IW4x-32 ...' 'Yellow' }
    $ask = Start-AskIw4x
    if ($before) {
        $latest = End-AskIw4x $ask
        Clear-Live
        Show-Iw4xCheck $latest
        Show-Check $Tick 'IW4x-32' $have "updated just now ($before -> $have)"
        return $null
    }
    $row = $null
    try { $m = Get-Manifest }
    catch {
        $em = "$($_.Exception.Message)"
        if ($em -like 'UNSIGNED:*' -or $em -like 'REFUSED:*') {
            $row = @('!', 'update refused', 'Red'); $note = "update refused: $($em.Substring($em.IndexOf(':') + 2)) - starting IW4x-32 $have as it is"
        } else { $row = @('-', 'not checked (no internet?)', 'Yellow'); $note = "no update check (no internet?) - starting IW4x-32 $have" }
    }
    $latest = End-AskIw4x $ask
    if ($m) {
        if ((KVer $m.version) -lt (KVer $have)) {
            $row = @($Tick, 'newer than the release on GitHub', 'Green')
            $note = "the release on GitHub ($($m.version)) is older than this IW4x-32 ($have) - not downgrading"
        } elseif ((KVer $m.version) -eq (KVer $have)) { $row = @($Tick, 'up to date', 'Green') }
        elseif (Game-Running) { $row = @('!', "$($m.version) is out", 'Yellow'); $note = 'the game is running - updating next time'; $m = $null }
        else { $row = @('!', "$($m.version) is out - updating now", 'Yellow') }
    }
    Clear-Live
    Show-Iw4xCheck $latest
    Show-Check $row[0] 'IW4x-32' $have $row[1] $row[2]
    if ($note) { Say $note }
    $script:FoundManifest = $m
    if ($m -and (KVer $m.version) -gt (KVer $have)) {
        $me = Sha (F 'iw4x32.ps1')
        Write-Host ''
        try {
            Update-Kit $m
            Record-Issued $m                     # the replay floor moves with every install
            Migrate-Legacy | Out-Null
            Say "updated to IW4x-32 $($m.version) (built for IW4x $(Built-For))"
        } catch { $failed = $_ }
        if (-not $failed -and (Sha (F 'iw4x32.ps1')) -ne $me) {
            # the update brought a new launcher: that one does the rest of this start, not the old one still in memory -
            # the start menu too, when nothing was picked yet
            $again = @($Argv)
            if ($Mode -and -not @($again | Where-Object { "$_" -in '--play', '--iw4x32', '--server' }).Count) { $again += $(if ($Mode -eq 'server') { '--server' } else { '--play' }) }
            $again += '--no-update'
            $env:IW4X32_UPDATED_FROM = $have
            & (F 'iw4x32.ps1') @again | Out-Host
            exit $LASTEXITCODE
        }
    }
    return $failed
}
function Do-Update {
    # a new IW4x-32 (unless the start menu looked already), then IW4x-32 is put (back) in
    # the update before the repair: a launcher whose own check is wrong (v2.57 - v2.60 looked for the wrong file) must
    # still be able to fetch the one that is right. A failed download changes nothing and is said after the repair.
    $failed = $null
    if (-not $script:checked) { $failed = Check-Updates }
    Finish-X64Update $script:FoundManifest
    Repair $script:FoundManifest                 # iw4x.dll in; an IW4x older than it is built for: updated
    if ($failed) { throw $failed }
}

# ---- setup -----------------------------------------------------------------------------------------------------
function Steam-Libraries {
    $roots = @()
    if ($env:IW4X32_STEAM) { $roots = @($env:IW4X32_STEAM) }
    else {
        foreach ($k in 'HKCU:\Software\Valve\Steam', 'HKLM:\SOFTWARE\WOW6432Node\Valve\Steam', 'HKLM:\SOFTWARE\Valve\Steam') {
            try { $p = Get-ItemProperty -Path $k -ErrorAction Stop; foreach ($v in @($p.SteamPath, $p.InstallPath)) { if ($v) { $roots += ($v -replace '/', '\') } } } catch { }
        }
        $roots += @("${env:ProgramFiles(x86)}\Steam", "$env:ProgramFiles\Steam")
    }
    $libs = @()
    foreach ($r in $roots) {
        if (-not $r -or -not (Test-Path -LiteralPath $r)) { continue }
        $libs += $r
        $vdf = P $r 'steamapps/libraryfolders.vdf'
        if (Test-Path -LiteralPath $vdf) {
            foreach ($x in [regex]::Matches((Get-Content -LiteralPath $vdf -Raw), '"(?:path|\d+)"\s+"([^"]+)"')) { $libs += ($x.Groups[1].Value -replace '\\\\', '\') }
        }
    }
    return @($libs | Select-Object -Unique)
}
function Pick-Game {
    # the game folder to set up: a Steam copy, an xi copy (xi's state.json record, then the default folders), or
    # both. Both: the player chooses - the Steam copy is the default when nobody is asked. A saved choice (files\
    # state.json's "game") is never asked again.
    $found = @()
    foreach ($lib in Steam-Libraries) {
        $common = P $lib 'steamapps/common'
        if (-not (Test-Path -LiteralPath $common)) { continue }
        foreach ($d in @(Get-ChildItem -LiteralPath $common -Directory -Filter "$MW2*" -ErrorAction SilentlyContinue)) {
            if ((Is-Game $d.FullName) -and $found -notcontains $d.FullName) { $found += $d.FullName }
        }
    }
    $xi = Xi-Folder
    $saved = (Get-State).game
    if ($saved -and ($found -contains $saved -or ($xi -and $saved -ieq $xi))) {
        Say "using the game folder saved from last time: $saved"; return $saved
    }
    if ($xi -and $found -notcontains $xi) { $found += $xi }
    if ($found.Count -eq 1) { Say "found Modern Warfare 2: $($found[0])"; return $found[0] }
    if ($found.Count -gt 1) {
        Write-Host 'Modern Warfare 2 is installed in more than one place:'
        for ($n = 0; $n -lt $found.Count; $n++) {
            $label = if ($xi -and $found[$n] -ieq $xi) { ' (xi)' } else { ' (Steam)' }
            Write-Host "  [$($n + 1)] $($found[$n])$label"
        }
        $a = if (Interactive) { Read-Host 'Which one? (Enter = the Steam copy)' } else { '' }
        if (-not $a) { $a = '1' }
        if ($a -match '^\d+$' -and [int]$a -ge 1 -and [int]$a -le $found.Count) {
            $pick = $found[[int]$a - 1]
            if (Interactive) { Save-GameChoice $pick }   # the choice is saved: never asked again
            return $pick
        }
        return $null
    }
    Write-Host 'Modern Warfare 2 was not found in your Steam libraries.'
    Write-Host '  You need "Call of Duty: Modern Warfare 2" (2009) - the multiplayer part - from Steam.'
    if (-not (Interactive)) { return $null }
    $a = Read-Host 'Type your MW2 folder (the one with iw4mp.exe), S = open Steam to install MW2, Enter = stop'
    if ($a -eq 's' -or $a -eq 'S') {
        Start-Process 'steam://install/10190'
        Write-Host 'Install it in Steam, then double-click IW4x-32.bat again.'
        return $null
    }
    return $a.Trim('"', ' ')
}
function Copy-Kit($dest) {
    # the kit into <game>\IW4x-32 (an existing backup\ and mode.txt there are kept)
    Say "copying IW4x-32 to $dest"
    New-Item -ItemType Directory -Force -Path (P $dest 'files') | Out-Null
    foreach ($n in 'IW4x-32.bat', 'IW4x-32.sh', 'README.txt') { if (Test-Path -LiteralPath (P $Kit $n)) { Copy-Item -LiteralPath (P $Kit $n) -Destination (P $dest $n) -Force } }
    Get-ChildItem -LiteralPath $Files -Force | Where-Object { $_.Name -ne 'backup' -and $_.Name -ne 'backup-x86' -and $_.Name -ne 'mode.txt' -and $_.Name -ne 'state.json' -and $_.Name -notlike '.*' } |
        ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (P $dest 'files') -Recurse -Force }
}
function Make-Shortcuts {
    if ($env:IW4X32_NO_SHORTCUTS -eq '1' -or $env:OS -ne 'Windows_NT') { return }
    try {
        $w = New-Object -ComObject WScript.Shell
        $bat = P $Kit 'IW4x-32.bat'
        $menu = Join-Path ([Environment]::GetFolderPath('Programs')) 'IW4x-32'
        New-Item -ItemType Directory -Force -Path $menu | Out-Null
        $list = @(@([Environment]::GetFolderPath('Desktop'), 'IW4x-32', ''), @($menu, 'IW4x-32', ''),
            @($menu, 'IW4x-32 Server', '--server'), @($menu, 'IW4x (vanilla)', '--vanilla'), @($menu, 'Uninstall IW4x-32', '--uninstall'))
        foreach ($s in $list) {
            $l = $w.CreateShortcut((Join-Path $s[0] ($s[1] + '.lnk')))
            $l.TargetPath = $env:ComSpec
            $l.Arguments = '/c ""' + $bat + '" ' + $s[2] + '"'
            $l.WorkingDirectory = $Kit
            $l.IconLocation = (G $X64_EXE) + ',0'
            $l.Description = "IW4x-32 - Modern Warfare 2 with up to $Players players"
            $l.Save()
        }
        Say 'shortcuts: "IW4x-32" on your desktop, and an IW4x-32 folder in the Start menu'
    } catch { Say "could not make the shortcuts ($($_.Exception.Message)) - start IW4x-32 with $bat" }
}
function Remove-Shortcuts {
    if ($env:OS -ne 'Windows_NT') { return }
    Remove-Item -LiteralPath (Join-Path ([Environment]::GetFolderPath('Desktop')) 'IW4x-32.lnk') -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath (Join-Path ([Environment]::GetFolderPath('Programs')) 'IW4x-32') -Recurse -Force -ErrorAction SilentlyContinue
}
function Install-Here {
    # IW4x (official launcher) + IW4x-32 x64 into $Game, then the shortcuts. An xi game folder: no official
    # launcher at all - xi put IW4x there and updates it itself; IW4x-32 only puts its own dll in.
    Say "setting up IW4x-32 in $Game"
    if (Game-Running) { Say 'ERROR: the game is running - close it and try again'; return $false }
    $xi = Xi-IsGame
    if ($xi) {
        $why = Xi-Startable
        if ($why) { Say $why; return $false }
    }
    Migrate-X86 | Out-Null
    Ensure-Exe $null                                 # IW4x's 64-bit game; an unknown one: nothing changed
    if (-not $xi) {
        # the official launcher only when there is no official IW4x here (it asks GitHub and checks every file)
        if (-not (Sha (Official-Dll))) { Install-Official | Out-Null }
        if (-not (Sha (Official-Dll))) {
            Say 'ERROR: IW4x could not be installed - is the internet working? Start IW4x-32 again to retry.'
            return $false
        }
    }
    Backup-Dll
    Update-Iw4x
    if ((Sha (G 'iw4x.dll')) -ne (Sha (F 'iw4x.dll'))) { Install-Ours }
    Say "installed the IW4x-32 x64 iw4x.dll next to $X64_EXE"
    Make-Shortcuts
    Say 'IW4x-32 is installed.'
    return $true
}
function Do-Setup {
    $g = $SetupPath
    if (-not $g) { $g = Pick-Game }
    if (-not $g) { Say 'nothing was changed'; return $false }
    if (-not (Is-Game $g)) { Say "ERROR: no iw4mp.exe in $g - nothing was changed"; return $false }
    $g = (Resolve-Path -LiteralPath $g).Path
    $script:Game = $g
    $dest = P $g 'IW4x-32'
    if ($dest -ne $Kit) {
        $theirs = Installed-Version $dest; $mine = Installed-Version
        if ((Test-Path -LiteralPath (P $dest 'files/iw4x32.ps1')) -and (KVer $theirs) -ge (KVer $mine)) {
            # this game already has IW4x-32 (an update may have made it newer than this copy): start that one - a
            # setup from here would put this older copy over it, and the next update download it all again
            Say "IW4x-32 $theirs is already set up in $g - starting that one (this copy, $Kit, is not needed)"
            & (P $dest 'files/iw4x32.ps1') @Argv
            exit $LASTEXITCODE
        }
        try { Copy-Kit $dest } catch { Say "ERROR: could not copy to $dest - if the game is under Program Files, right-click IW4x-32.bat -> Run as administrator"; return $false }
        $script:Kit = $dest; $script:Files = P $dest 'files'
    }
    $script:Game = $g
    Migrate-Legacy | Out-Null
    return (Install-Here)
}
function Migrate-Legacy {
    # an IW4x-32 v2.0 folder: state into files\, the old scripts out (only when it really is one)
    if (-not (@('iw4x32_update.ps1', 'Play IW4x-32.bat', 'IW4x-32 Launcher.bat', 'install-linux.sh') | Where-Object { Test-Path -LiteralPath (P $Kit $_) })) { return $false }
    foreach ($n in 'backup', 'mode.txt') {
        $old = P $Kit $n
        if (-not (Test-Path -LiteralPath $old)) { continue }
        if (Test-Path -LiteralPath (F $n)) { Remove-Item -LiteralPath $old -Recurse -Force } else { Move-Item -LiteralPath $old -Destination (F $n) }
    }
    foreach ($n in $Legacy) { Remove-Item -LiteralPath (P $Kit $n) -Force -ErrorAction SilentlyContinue }
    foreach ($n in $LegacyDirs) { Remove-Item -LiteralPath (P $Kit $n) -Recurse -Force -ErrorAction SilentlyContinue }
    if (-not @(Get-ChildItem -LiteralPath (P $Kit 'server') -Force -ErrorAction SilentlyContinue)) { Remove-Item -LiteralPath (P $Kit 'server') -Force -ErrorAction SilentlyContinue }
    Say 'tidied up the IW4x-32 folder - everything starts from IW4x-32.bat now'
    return $true
}

# ---- what to start ---------------------------------------------------------------------------------------------
function Read-Mode {
    $f = F 'mode.txt'
    if (Test-Path -LiteralPath $f) {
        $w = "$(Get-Content -LiteralPath $f -TotalCount 1 -ErrorAction SilentlyContinue)".Trim()
        if ($w -in 'iw4x32', 'vanilla', 'server', 'vanilla-server') { return $w }
    }
    return 'iw4x32'
}
# IW4x-32: the renderer. The game's own config is the one place it is kept, so the start menu and the game's
# Options > IW4X-32 GRAPHICS page always show the same thing.
$Renderers = @(
    @{ Name = 'Direct3D 9'; Set = @(, @('r_backend', 'd3d9')) },
    @{ Name = 'Vulkan'; Set = @(@('r_backend', 'vulkan'), @('r_rtEffects', '0')) },
    @{ Name = 'Vulkan + ray tracing'; Set = @(@('r_backend', 'vulkan'), @('r_rtEffects', '7')) })
$Latin1 = [Text.Encoding]::GetEncoding(28591)
function Game-Setting($name, $text) {
    $m = [regex]::Matches($text, "(?im)^\s*seta?\s+$name\s+`"?([^`"\r\n]*)`"?")
    if ($m.Count) { return $m[$m.Count - 1].Groups[1].Value.Trim() }
    return ''
}
function Read-Renderer {
    # index into $Renderers of what the game starts with
    if ($null -ne $script:Renderer) { return $script:Renderer }
    $t = ''
    try { $t = [IO.File]::ReadAllText((G 'players/iw4x_config.cfg'), $Latin1) } catch { }
    for ($i = 0; $i + 2 -lt $GameArgs.Count; $i++) {     # a shortcut's own +set wins over the config, in the game too
        if ("$($GameArgs[$i])" -in '+set', '+seta') { $t += "`nseta $($GameArgs[$i + 1]) $($GameArgs[$i + 2])" }
    }
    if ((Game-Setting 'r_backend' $t) -ne 'vulkan') { return 0 }
    if ((Game-Setting 'r_rtEffects' $t) -in '', '0') { return 1 }
    return 2
}
function Save-Renderer($n) {
    # into the game's config; without one yet (never started) it goes with this start and the game saves it
    $script:Renderer = $n
    $cfg = G 'players/iw4x_config.cfg'
    if ($Dry -or -not (Test-Path -LiteralPath $cfg)) { return }
    try {
        $t = [IO.File]::ReadAllText($cfg, $Latin1)
        foreach ($s in $Renderers[$n].Set) {
            $re = "(?im)^([ \t]*seta?[ \t]+$($s[0])[ \t]+)[^\r\n]*"
            if ([regex]::IsMatch($t, $re)) { $t = [regex]::Replace($t, $re, "`${1}`"$($s[1])`"") }
            else { if ($t -and -not $t.EndsWith("`n")) { $t += "`r`n" }; $t += "seta $($s[0]) `"$($s[1])`"`r`n" }
        }
        [IO.File]::WriteAllText("$cfg.iw4x32", $t, $Latin1)
        Move-Item -LiteralPath "$cfg.iw4x32" -Destination $cfg -Force
    } catch { }
}
function Start-Args {
    # the game's arguments: a renderer picked for this start first, and a shortcut's own +set of it gone
    if ($null -eq $script:Renderer) { return $GameArgs }
    $out = @(); foreach ($s in $Renderers[$script:Renderer].Set) { $out += @('+set', $s[0], $s[1]) }
    for ($i = 0; $i -lt $GameArgs.Count; $i++) {
        if ("$($GameArgs[$i])" -in '+set', '+seta' -and $i + 2 -lt $GameArgs.Count -and "$($GameArgs[$i + 1])" -in 'r_backend', 'r_rtEffects') { $i += 2; continue }
        $out += $GameArgs[$i]
    }
    return $out
}
function Show-Choice($n, $name, $text) { Put '   ['; Put $n 'Green'; Put ('] ' + $name.PadRight(24) + ' '); Write-Host $text -ForegroundColor DarkGray }
function Show-Renderer($n) { Put '   ['; Put '3' 'Green'; Put '] Renderer: '; Put $Renderers[$n].Name 'White'; Write-Host '   (3 changes it)' -ForegroundColor DarkGray }
function Select-Mode {
    $menu = @('iw4x32', 'vanilla', $null, 'fix', 'uninstall')      # [1] ... [5]; $null: the renderer. Hosting: --server
    $def = Read-Mode
    if ($env:IW4X32_NO_MENU -eq '1' -or -not (Interactive)) { return $def }
    if (-not $script:checked -and -not $Dry) {
        $e = Check-Updates
        if ($e) { Say "the update did not work: $e" }              # nothing was changed: play what is here
        $y = Iw4x-Version
        if ($y -and (VNum $y) -lt (VNum (Built-For)) -and -not $NoUpdate -and (Pe-Machine (G $X64_EXE)) -eq 'x64' -and -not (Game-Running)) { Update-Iw4x }
    } elseif ($Dry) { Show-Banner }
    if ((Built-For) -ne (Iw4x-Version)) { Write-Host ''; Write-Host "  $(Version-Status)" }
    $d = [array]::IndexOf($menu, $def) + 1; if ($d -lt 1) { $d = 1 }   # a "server" picked in an older menu: play
    $rend = Read-Renderer
    Show-Heading 'PLAY'
    Show-Choice 1 'Play IW4x-32' "servers up to $Players players, and normal ones"
    Show-Choice 2 'Play vanilla IW4x' 'the official IW4x'
    Show-Heading 'OPTIONS'
    Show-Renderer $rend
    Show-Choice 4 'Game crashed / stuck?' 'closes what is left, so Steam can start it again'
    Show-Choice 5 'Uninstall IW4x-32' 'puts the official files back'
    Write-Host ''
    Write-Host "  game: $Game" -ForegroundColor DarkGray
    Write-Host ''
    if (-not $Live) { Write-Host -NoNewline "  Press 1-5 - or wait: [$d] starts in 5 s " }
    $wait = 5; $end = (Get-Date).AddSeconds($wait); $pick = $d
    while ((Get-Date) -lt $end) {
        $left = ($end - (Get-Date)).TotalSeconds
        Show-Live ('  Press 1-5 - or wait: [{0}] starts in {1,2} s  ' -f $d, [int][Math]::Ceiling($left)) ($left / $wait) ''
        if (-not [Console]::KeyAvailable) { Start-Sleep -Milliseconds 100; continue }
        $k = [Console]::ReadKey($true)
        if ($k.Key -eq [ConsoleKey]::Enter) { break }
        if ("$($k.KeyChar)" -match '^[1245]$') { $pick = [int]"$($k.KeyChar)"; break }
        if ("$($k.KeyChar)" -eq '3') {
            $rend = ($rend + 1) % $Renderers.Count; Save-Renderer $rend
            Clear-Live
            if (-not $Live) { Write-Host '' }
            Show-Renderer $rend
            $wait = 15                                   # time to look, and to press 3 again
        } else { $wait = 30 }                            # a key that is no choice: somebody is reading
        $end = (Get-Date).AddSeconds($wait)
    }
    Clear-Live
    Put '  > ' 'Green'; Write-Host "[$pick]"
    Write-Host ''
    $m = $menu[$pick - 1]
    if ($m -in 'iw4x32', 'vanilla') { try { Set-Content -LiteralPath (F 'mode.txt') -Value $m -Encoding ASCII } catch { } }
    return $m
}

# ---- after a crash: a hung game / its crash reporter keeps Steam saying "running" ---------------------------------
function Leftovers {
    # this game folder's processes (the game, its crash reporter, the IW4x launcher) - never a dedicated server
    try {
        return @(Get-CimInstance Win32_Process -ErrorAction Stop | Where-Object {
            $_.ExecutablePath -and $_.ExecutablePath.StartsWith($Game + '\', [StringComparison]::OrdinalIgnoreCase) -and "$($_.CommandLine)" -notmatch '-dedicated' })
    } catch { return @() }
}
function Is-GameExe($name) { "$name" -match '^(iw4mp\.exe|iw4x\.exe|iw4x \(mm\))' }
function Kill-Procs($procs) {
    Say "closing what is left of the game ($((@($procs | ForEach-Object { $_.Name } | Sort-Object -Unique)) -join ', ')) so Steam can start it again"
    foreach ($p in $procs) { Stop-Process -Id $p.ProcessId -Force -ErrorAction SilentlyContinue }
    Start-Sleep -Seconds 2
    $left = @($procs | Where-Object { Get-Process -Id $_.ProcessId -ErrorAction SilentlyContinue })
    if ($left.Count) { Say "could not close: $((@($left | ForEach-Object { "$($_.Name) (pid $($_.ProcessId))" })) -join ', ')"; return $false }
    return $true
}
function Clear-Leftovers {
    # before a start: leftovers of a crash are closed; a game that still runs (or hangs) only after a yes.
    # $false = it keeps running.
    $procs = Leftovers
    if (-not $procs.Count) { return $true }
    if (@($procs | Where-Object { Is-GameExe $_.Name }).Count) {
        if (-not (Interactive)) { Say 'the game is already running - not starting it twice (IW4x-32.bat --fix closes it)'; return $false }
        if ((Read-Host '[IW4x-32] the game is still running - hung after a crash? Close it and start again? [Y/n]') -match '^[nN]') { return $false }
    }
    return (Kill-Procs $procs)
}
function Do-Fix {
    $procs = Leftovers
    if (-not $procs.Count) { Say 'nothing of the game is running - Steam can start it'; return 0 }
    if (Kill-Procs $procs) { return 0 } else { return 1 }
}

# ---- start things ----------------------------------------------------------------------------------------------
function Start-Game {
    # IW4x's iw4x.exe: it loads IW4x-32's iw4x.dll next to it. steam_appid.txt / SteamAppId keep Steam from taking
    # over and starting plain MW2
    $exe = G $X64_EXE
    if (-not (Test-Path -LiteralPath $exe)) { Say "ERROR: no $X64_EXE in $Game - run IW4x-32.bat --setup"; return 1 }
    $sa = @(Start-Args)
    Write-Host "  command: `"$exe`" $($sa -join ' ')"
    if ($Dry -or $env:IW4X32_NO_START -eq '1') { return 0 }
    if (-not (Test-Path -LiteralPath (G 'steam_appid.txt'))) { Set-Content -LiteralPath (G 'steam_appid.txt') -Value '10190' -Encoding ASCII }
    $env:SteamAppId = '10190'; $env:SteamGameId = '10190'
    Say 'starting IW4x-32 ...'
    if ($sa.Count) { Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $sa } else { Start-Process -FilePath $exe -WorkingDirectory $Game }
    return 0
}
# IW4x-32: the slot ladder (32 -> 64 -> 96 -> 128). Hosting asks for a rung instead of always
# taking $Players: a host with fewer players, less RAM or a wider rotation does not need the widest table
# the dll takes. $Players stays the ceiling - the kit cannot build a server wider than files/iw4x.dll.
function Slot-Choices { $c = @($SlotRungs | Where-Object { $_ -le $Players }); if ($c.Count) { $c } else { @($Players) } }
function Clamp-Slots($n) {
    $c = @(Slot-Choices | Where-Object { $_ -le $n })
    if ($c.Count) { return ($c | Measure-Object -Maximum).Maximum }
    return $HostSlots
}
function Read-Slots {
    $n = 0
    $f = F 'slots.txt'
    if (Test-Path -LiteralPath $f) { [void][int]::TryParse("$(Get-Content -LiteralPath $f -TotalCount 1 -ErrorAction SilentlyContinue)".Trim(), [ref]$n) }
    if (@(Slot-Choices) -contains $n) { return $n }
    return $HostSlots
}
function Save-Slots($n) { if (@(Slot-Choices) -contains $n) { try { Set-Content -LiteralPath (F 'slots.txt') -Value "$n" -Encoding ASCII } catch { } } }
function Ask-Slots($default) {
    # --slots is the answer without a menu; a terminal is asked once, and no answer or an answer off the
    # ladder keeps the default - asking must never stop a server starting
    if ($null -ne $Slots) {
        $n = Clamp-Slots $Slots
        if ($n -ne $Slots) { Say "$Slots is not a slot count this kit hosts - taking $n" }
        Save-Slots $n
        return $n
    }
    $choices = @(Slot-Choices)
    if ($choices.Count -eq 1 -or -not (Interactive) -or $env:IW4X32_NO_MENU -eq '1') { return $default }
    Write-Host ''
    Write-Host -NoNewline "  how many players? $($choices -join ' / ') - Enter keeps [$default]: "
    $line = ''
    $end = (Get-Date).AddSeconds(10)
    while ((Get-Date) -lt $end) {
        if (-not [Console]::KeyAvailable) { Start-Sleep -Milliseconds 100; continue }
        $k = [Console]::ReadKey($true)
        if ($k.Key -eq [ConsoleKey]::Enter) { break }
        if ("$($k.KeyChar)" -match '^\d$') {
            $line += "$($k.KeyChar)"; Write-Host -NoNewline $k.KeyChar
            if ($line.Length -ge 3 -or [int]$line * 10 -gt $Players) { break }   # no rung starts with these digits
        }
    }
    Write-Host ''
    $n = $default
    if ($line -match '^\d+$') { $n = Clamp-Slots ([int]$line) }
    Save-Slots $n
    return $n
}
function Start-Server($slots, $cfg, $label) {
    $exe = G $X64_EXE
    if (-not (Test-Path -LiteralPath $exe)) { Say "ERROR: no $X64_EXE in $Game - run IW4x-32.bat --setup"; return 1 }
    if ($slots -gt 18 -and (Sha (G 'iw4x.dll')) -ne (Sha (F 'iw4x.dll'))) { Say 'ERROR: IW4x-32 is not installed - run IW4x-32.bat --setup'; return 1 }
    $user = G 'userraw'
    if (-not $Dry -and -not (Test-Path -LiteralPath (P $user $cfg))) {
        New-Item -ItemType Directory -Force -Path $user | Out-Null
        Copy-Item -LiteralPath (F $cfg) -Destination (P $user $cfg)
        Say "made userraw\$cfg - set your server name and an rcon password there, then restart the server"
    }
    $sa = @('-dedicated', '-stdout', '+set', 'net_port', $Port, '+exec', $cfg, '+set', 'sv_maxclients', $slots, '+set', 'party_maxplayers', $slots, '+set', 'party_enable', '0', '+map_rotate')
    Write-Host $label
    Write-Host "  game folder: $Game"
    Write-Host "  settings:    $(P $user $cfg)"
    Write-Host "  port:        $Port UDP - forward it on your router for players on the internet"
    Write-Host "  bots:        type  spawnBot 10  in the server console"
    Write-Host "  command:     $X64_EXE $($sa -join ' ')"
    if ($Dry -or $env:IW4X32_NO_START -eq '1') { return 0 }
    Start-Process -FilePath $exe -ArgumentList $sa -WorkingDirectory $Game -NoNewWindow -Wait
    Say 'the server stopped'
    Wait-Close
    return 0
}
function Do-Uninstall {
    if ($env:IW4X32_YES -ne '1') {
        if (-not (Interactive)) { Say 'uninstall needs a yes: IW4X32_YES=1'; return 1 }
        if ((Read-Host 'Uninstall IW4x-32 and put the official IW4x files back? [y/N]') -notmatch '^[yY]') { Say 'nothing was changed'; return 0 }
    }
    if (Game-Running) { Say 'ERROR: close the game first'; return 1 }
    if (Test-Path -LiteralPath (F 'backup/iw4x.dll')) {
        Copy-Item -LiteralPath (F 'backup/iw4x.dll') -Destination (G 'iw4x.dll') -Force   # a restore from backup only
        Restore-V1Exe
        Say 'the official IW4x files are back'
    } else {
        Say 'no backup of the official iw4x.dll - the official IW4x launcher repairs it'
        if ((Dll-Info (G 'iw4x.dll'))[1]) { Remove-Item -LiteralPath (G 'iw4x.dll') -Force }
        Install-Official | Out-Null
    }
    Remove-Shortcuts
    Say "IW4x-32 is uninstalled. You can delete the folder $Kit"
    Wait-Close
    return 0
}

# ---- main ------------------------------------------------------------------------------------------------------
[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
$rc = 0
try {
    if (-not (Test-Path -LiteralPath (F 'iw4x.dll'))) {
        # only IW4x-32.bat was downloaded (or the zip was not fully extracted): get the rest of the release
        Say 'getting IW4x-32 from GitHub ...'
        Update-Kit (Get-Manifest 30)
    }
    $migrated = Migrate-Legacy
    if ($env:IW4X32_GAME) { $Game = $env:IW4X32_GAME } elseif (Is-Game (Split-Path -Parent $Kit)) { $Game = Split-Path -Parent $Kit }
    if (-not $Game) {
        $x = Xi-Folder                               # xi's game folder (its state.json record, then the defaults)
        if ($x) { $Game = $x; Say "IW4x-32 found the xi game folder: $Game" }
    }
    if ($Setup -or -not $Game) {
        if (-not (Do-Setup)) { Wait-Close; exit 1 }
        if (-not $Mode -and $Setup) { exit 0 }
    } elseif (-not (Test-Path -LiteralPath (F 'backup/iw4x.dll')) -and (Sha (G 'iw4x.dll')) -ne (Sha (F 'iw4x.dll'))) {
        if (-not (Install-Here)) { Wait-Close; exit 1 }  # the kit is in the game folder but was never installed
    } elseif ($migrated) { Make-Shortcuts }
    if ($Mode -eq 'fix') { exit (Do-Fix) }
    if (-not $Mode) { $Mode = Select-Mode }
    while ($Mode -eq 'fix') { Do-Fix | Out-Null; $Mode = Select-Mode }   # [4] in the menu: clean up, then the menu again
    switch ($Mode) {
        'vanilla' {
            Restore-Official
            if ($Dry -or $env:IW4X32_NO_START -eq '1') { Say "starting vanilla IW4x $(Iw4x-Version)" }
            elseif (Xi-IsGame) {
                # xi folder: the official dll is back (Restore-Official above); xi's own iw4x.exe is started
                # directly - never through the official IW4x launcher
                if (Clear-Leftovers) {
                    Say "starting vanilla IW4x $(Iw4x-Version) - xi's own iw4x.exe, started directly (never through the official IW4x launcher)"
                    $exe = G $X64_EXE
                    $sa = @(Start-Args)
                    Write-Host "  command: `"$exe`" $($sa -join ' ')"
                    if (-not $Dry) {
                        $env:SteamAppId = $XiAppId; $env:SteamGameId = $XiAppId
                        if ($sa.Count) { Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $sa } else { Start-Process -FilePath $exe -WorkingDirectory $Game }
                    }
                }
            }
            elseif (Clear-Leftovers) {
                $remote = Remote-Due
                Say ("starting vanilla IW4x $(Iw4x-Version) (the official IW4x launcher" + $(if ($remote) { ' updates it first) ...' } else { ', no online check - it checked less than 15 min ago) ...' }))
                if (-not (Run-Launcher $null $remote)) { $rc = 1 }
            }
        }
        'vanilla-server' { if (-not $Dry) { Restore-Official }; $rc = Start-Server 18 'server_vanilla.cfg' 'IW4x server - vanilla, 18 players' }
        'server' {
            if (-not $Dry) { Do-Update }
            $slots = Ask-Slots (Read-Slots)
            Say 'everybody who joins needs IW4x-32 v3.7 or newer'
            $rc = Start-Server $slots 'server_iw4x32.cfg' "IW4x-32 server - $slots players"
        }
        'uninstall' { $rc = Do-Uninstall }
        default {
            if (-not $Dry) { Do-Update } else { Check-Exe $null }
            Say (Version-Status)
            if ($Dry -or $env:IW4X32_NO_START -eq '1' -or (Clear-Leftovers)) { $rc = Start-Game }
        }
    }
} catch {
    Say "ERROR: $($_.Exception.Message)"
    $rc = 1
    if ($Game -and ($Mode -eq 'iw4x32' -or -not $Mode) -and -not $script:UnknownExe -and (Sha (G $X64_EXE)) -eq $X64_EXE_SHA) { Say 'starting the game anyway'; try { $rc = Start-Game } catch { } }
    if ($rc -ne 0) { Wait-Close }
}
if ($Warned -and (Interactive)) { Start-Sleep -Seconds 5 }   # let a warning be read before the window closes
exit $rc
