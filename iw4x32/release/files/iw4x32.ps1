# IW4x-32 for Windows - setup, start menu, auto-update, play, host a server, uninstall: all of it is this file.
# IW4x-32.bat (double-click) runs it. Linux: iw4x32.py next to it does the same steps.
#
#   IW4x-32.bat                          first time: sets everything up; then the start menu
#   IW4x-32.bat --play                   IW4x-32 (IW4x-32 servers up to 128 players, and normal ones)
#   IW4x-32.bat --vanilla                vanilla IW4x (the official IW4x launcher updates and starts it)
#   IW4x-32.bat --server [port]          128-player dedicated server (port 28960)
#   IW4x-32.bat --vanilla-server [port]  normal 18-player IW4x server
#   IW4x-32.bat --setup [game folder]    do the setup again, e.g. for another game folder
#   IW4x-32.bat --uninstall              put the official IW4x files back, remove the shortcuts
#   IW4x-32.bat --fix                    the game crashed / hangs and Steam will not start it: close what is left
#   --no-update  skip the update check     --dry  only print what would be started
#   anything else goes to the game, e.g.   +connect 1.2.3.4:28960
#
# Setup (the first start does it by itself): finds MW2 (the folder this IW4x-32 folder is in, then every Steam
# library), copies IW4x-32 to <game>\IW4x-32 (when that game already has this IW4x-32 or a newer one, that one is
# started instead), lets the OFFICIAL IW4x launcher install IW4x when there is none (IW4x-32 never downloads IW4x's
# own files), backs up the official iw4x.dll, installs files\iw4x.dll (iw4x.exe stays the official one) and makes
# the shortcuts.
# Versions: IW4x-32's iw4x.dll is built for one IW4x release (x, e.g. r5278); your official IW4x is y. Both are read
# from the dlls themselves. x = y: all good. Otherwise vanilla IW4x runs y and IW4x-32 runs its own x build; a y
# older than x is updated with the official launcher first.
# Every start: checks GitHub for a new IW4x-32 (5 s, no network = just start) and installs it with every file's
# SHA-256 checked; puts IW4x-32 back when the IW4x launcher's file check replaced it. The official IW4x launcher only
# runs when it is needed (it checks GitHub, which allows 60 requests an hour): to install or update IW4x, or for
# vanilla IW4x - at most every 15 minutes with its online check, in between with --skip-remote.
# A crash: a hung iw4x.exe or its crash reporter keeps Steam saying MW2 is running. Before every start they are
# closed (a game that still runs only after a yes); [6] in the menu / --fix does it on its own.
# Test hooks: IW4X32_GAME, IW4X32_STEAM, IW4X32_UPDATE_URL, IW4X32_LAUNCHER_RELEASE_URL,
# IW4X32_NO_START=1 (print the command, start nothing), IW4X32_NO_SHORTCUTS=1, IW4X32_YES=1 (uninstall without asking).
$ErrorActionPreference = 'Stop'
$Repo = 'shaunypnz/iw4x-32'
# IW4x-32: the player count files\iw4x.dll is built for (Game::MAX_CLIENTS) - what 'host' runs
$Players = 128
$OFFICIAL_VER = 'r5318'
$OFFICIAL_DLL = 'd9f1440a6e17f397b1eb8a7d770d1be8043b9ea276b9c8775a4677cdaa10615d'
$OFFICIAL_EXE = '49ea90e34c9cd64d9d0ae7f4b399e4ecc5ea13976823b2b8667390a4b8767009'
$V1_EXE = '2609c2687dd2ffb3f32c7687ed04f57b38ef6879c14b1c546faf8bfd8f35ea6b'   # iw4x.exe of an IW4x-32 v1.x install
# the IW4x-32 release key (RSA-3072 modulus, exponent): an update is taken only from a latest.json signed with it
# (latest.json.sig next to it) - a release that is not signed by the owner's key never reaches this PC
$ReleaseKeyN = (
    'b3d1e635d2cbb05774f8f9e016a111bd6f3fc2ef1d2c0010d63003ffb503b5a43bfa5e104a3b039135bb9ca8cf15a18d' +
    '0375798e2c246c884c9319c9328463600382e8eab31886ff59f1d2e0ec8eeaad642cf0f46b625b36bc4571c05f050180' +
    'f0ba99310892eb4e4bb6d5e6770b6be91d69be07bfefd598381a6a8cf9e84a5be9f94bfdbbb4dbd55f9bc8ea485630b7' +
    'de40db5b53df40efb3970f57f2fec67ec4be2a346306a1ef02f0b4db4a22babe70ac14271c152c37a2414c148d821a37' +
    'd96d2bba03dcab4e79bd976b664b3875c38ecaa29bd0d173f73a86e2937722e4635cbccac33821da93158ced0069d431' +
    'ee291697ccaee886f5afa8cf967e4f7efba9b65e25d9cad1bf377053a8f94ab9a5c1a3850307c6544bf50a5cedfab8a4' +
    'a1195926d8e13813457d590db39cca1599c622054b8fd99d576bcda8c36a31ff21970d43464923913da2082c37b669f8' +
    '483862b64fc68354e4883543c3e40757284a2912d92502fa2db1384eb192b925039a14a9ff3742537b7e94a333a307fb')
$ReleaseKeyE = '10001'
$Manifest = if ($env:IW4X32_UPDATE_URL) { $env:IW4X32_UPDATE_URL } else { "https://github.com/$Repo/releases/latest/download/latest.json" }
$LauncherRelease = if ($env:IW4X32_LAUNCHER_RELEASE_URL) { $env:IW4X32_LAUNCHER_RELEASE_URL } else { 'https://api.github.com/repos/iw4x/launcher/releases/latest' }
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

$Mode = $null; $Port = '28960'; $Dry = $false; $NoUpdate = ($env:IW4X32_NO_UPDATE -eq '1'); $Setup = $false
$SetupPath = $null; $GameArgs = @(); $Warned = $false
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
    elseif ($a -eq '--dry' -or $a -eq '--dry-run') { $Dry = $true }
    elseif ($a -eq '--migrate') { }                      # an IW4x-32 v2.0 script forwarded here (iw4x32_update.ps1)
    elseif ($a -match '^\d+$' -and ($Mode -eq 'server' -or $Mode -eq 'vanilla-server')) { $Port = $a }
    else { $GameArgs += $a }
}

function Say($m) { Write-Host "[IW4x-32] $m" }
function Warn($m) { $script:Warned = $true; Write-Host "[IW4x-32] WARNING: $m" -ForegroundColor Yellow }
function P($dir, $name) { Join-Path $dir ($name -replace '[\\/]', [IO.Path]::DirectorySeparatorChar) }
function F($name) { P $script:Files $name }
function G($name) { P $script:Game $name }
function Sha($p) { if ($p -and (Test-Path -LiteralPath $p -PathType Leaf)) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash.ToLower() } else { $null } }
function ShaBytes($b) { -join ([Security.Cryptography.SHA256]::Create().ComputeHash($b) | ForEach-Object { $_.ToString('x2') }) }
function Get-Bytes($url, $timeoutSec = 5) {   # 5 s: a version check must never hold up a game start
    $req = [Net.HttpWebRequest]::Create($url)
    $req.UserAgent = 'iw4x32-updater'; $req.Timeout = $timeoutSec * 1000; $req.ReadWriteTimeout = $timeoutSec * 1000
    $req.Headers.Add('Cache-Control', 'no-cache')
    $resp = $req.GetResponse()
    try { $ms = New-Object IO.MemoryStream; $resp.GetResponseStream().CopyTo($ms); return , $ms.ToArray() } finally { $resp.Close() }
}
function HexBytes($h) { if ($h.Length % 2) { $h = '0' + $h }; [byte[]](0..($h.Length / 2 - 1) | ForEach-Object { [Convert]::ToByte($h.Substring($_ * 2, 2), 16) }) }
function Get-Manifest($timeoutSec = 5) {
    # latest.json - only when latest.json.sig proves the release key signed exactly these bytes (RSA PKCS#1 v1.5
    # SHA-256, the release pipeline's own check)
    $data = Get-Bytes $Manifest $timeoutSec
    try { $sig = [Convert]::FromBase64String([Text.Encoding]::ASCII.GetString((Get-Bytes ($Manifest + '.sig') $timeoutSec)).Trim()) }
    catch { throw "UNSIGNED: no signature for latest.json" }
    $n = $ReleaseKeyN; $e = $ReleaseKeyE
    if ($env:IW4X32_TEST_RELEASE_KEY -and $Manifest.StartsWith('http://127.0.0.1:')) { $n, $e = $env:IW4X32_TEST_RELEASE_KEY -split ':' }   # kit_test.sh's key, its localhost fake GitHub only
    $p = New-Object Security.Cryptography.RSAParameters
    $p.Modulus = HexBytes $n; $p.Exponent = HexBytes $e
    $rsa = [Security.Cryptography.RSA]::Create()
    try {
        $rsa.ImportParameters($p)
        $ok = $rsa.VerifyData($data, $sig, [Security.Cryptography.HashAlgorithmName]::SHA256, [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    } catch { $ok = $false } finally { $rsa.Dispose() }
    if (-not $ok) { throw "UNSIGNED: latest.json is not signed by the IW4x-32 release key" }
    [Text.Encoding]::UTF8.GetString($data) | ConvertFrom-Json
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
    @(Get-Process -Name iw4x -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($Game, [StringComparison]::OrdinalIgnoreCase) }).Count -gt 0
}
function Get-State {
    # files\state.json: when the official launcher last checked online
    try { return (Get-Content -LiteralPath (F 'state.json') -Raw | ConvertFrom-Json) } catch { return $null }
}
function Save-RemoteCheck {
    try { Set-Content -LiteralPath (F 'state.json') -Value (@{ launcher_remote_at = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds() } | ConvertTo-Json) -Encoding ASCII } catch { }
}
function Remote-Due {
    $s = Get-State
    $at = if ($s -and $s.launcher_remote_at) { [double]$s.launcher_remote_at } else { 0 }
    return ([DateTimeOffset]::UtcNow.ToUnixTimeSeconds() - $at) -gt $RemoteEvery
}
$DllCache = @{}
function Dll-Info($p) {
    # (the IW4x release an iw4x.dll is, whether it is IW4x-32's): both are in its strings ("IW4x r5278", "iw4x32")
    if (-not $p -or -not (Test-Path -LiteralPath $p -PathType Leaf)) { return @($null, $false) }
    $fi = Get-Item -LiteralPath $p
    $key = "$p|$($fi.Length)|$($fi.LastWriteTimeUtc.Ticks)"
    if (-not $DllCache.ContainsKey($key)) {
        $t = [Text.Encoding]::GetEncoding(28591).GetString([IO.File]::ReadAllBytes($p))
        $m = [regex]::Match($t, 'IW4x \(?(r\d{4,})')
        $DllCache[$key] = @($(if ($m.Success) { $m.Groups[1].Value } else { $null }), [regex]::IsMatch($t, '(?i)iw4x32'))
    }
    return $DllCache[$key]
}
function Pe-Machine($p) {
    # 'x86' / 'x64' from a PE file's COFF header, $null for anything else. IW4x-32 2026-11-29: upstream IW4x r5423+
    # ships a 64-bit iw4x.dll for the Steam x64 game; IW4x-32's build is 32-bit and runs on IW4x's 32-bit iw4x.exe.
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
function Iw4x-Version {
    # y: the official IW4x release installed in the game folder ($null = unknown)
    $p = Official-Dll
    $v = (Dll-Info $p)[0]
    if ($v) { return $v }
    if ((Sha $p) -eq $OFFICIAL_DLL) { return $OFFICIAL_VER }
    return $null
}
function Version-Status {
    $x = Built-For; $y = Iw4x-Version
    if (-not $y) { return "IW4x-32 is built for IW4x $x - the version of your IW4x is unknown" }
    if ($y -eq $x) { return "IW4x-32 is built for IW4x $x, your IW4x is $y - they match" }
    if ((Pe-Machine (Official-Dll)) -eq 'x64') {
        # the official IW4x moved to the 64-bit Steam game (r5423): IW4x-32 keeps its own 32-bit build
        return "your IW4x is $y (64-bit) - vanilla IW4x runs that; IW4x-32 runs its own 32-bit $x build (IW4x-32 servers and normal 32-bit IW4x servers). A 64-bit IW4x-32 is in development."
    }
    $rel = if ((VNum $y) -gt (VNum $x)) { 'newer' } else { 'older' }
    return "IW4x-32 is built for IW4x $x, your IW4x is $y ($rel) - vanilla IW4x runs $y, IW4x-32 runs its own $x build"
}
function Backup-Dll {
    # the official iw4x.dll in the game folder becomes the backup (never an IW4x-32 one, e.g. an older release's)
    if ((Dll-Info (G 'iw4x.dll'))[1]) { return }
    New-Item -ItemType Directory -Force -Path (F 'backup') | Out-Null
    Copy-Item -LiteralPath (G 'iw4x.dll') -Destination (F 'backup/iw4x.dll') -Force
}
function Install-Ours {
    $src = F 'iw4x.dll'; $tmp = G 'iw4x.dll.iw4x32-new'
    Copy-Item -LiteralPath $src -Destination $tmp -Force
    Move-Item -LiteralPath $tmp -Destination (G 'iw4x.dll') -Force
    if ((Sha (G 'iw4x.dll')) -ne (Sha $src)) { throw 'installing iw4x.dll failed (antivirus?)' }
}
function Restore-V1Exe($officialExe) {
    # an IW4x-32 v1.x install put its own iw4x.exe in the game folder; v2 runs the official IW4x one
    # ($officialExe = $null: any backup made by an installer is good enough)
    if ((Sha (G 'iw4x.exe')) -ne $V1_EXE) { return }
    $bak = Sha (F 'backup/iw4x.exe')
    if (-not $bak -or ($officialExe -and $bak -ne $officialExe)) {
        Say 'an older IW4x-32 replaced your iw4x.exe and there is no backup of it - the official IW4x launcher repairs it'
        Install-Official | Out-Null; return
    }
    Say 'an older IW4x-32 replaced iw4x.exe - putting your official one back'
    Copy-Item -LiteralPath (F 'backup/iw4x.exe') -Destination (G 'iw4x.exe') -Force
}
# ---- the official IW4x launcher: it installs and updates IW4x itself -------------------------------------------
function Ensure-Launcher {
    $p = @('iw4x-launcher', 'iw4x-launcher.exe', 'iw4x-launcher-x86.exe') | ForEach-Object { G $_ } | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
    if ($p) { return $p }
    try {
        $rel = Get-Json $LauncherRelease
        $asset = @($rel.assets | Where-Object { $_.name -like '*-x86_64-windows.zip' }) | Select-Object -First 1
        $data = Get-Bytes $asset.browser_download_url 120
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
    # goes back in first - its file check finds IW4x-32's and downloads the official one again otherwise.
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
    Restore-V1Exe $null
}

# ---- updates and repairs ---------------------------------------------------------------------------------------
function Ensure-X86Exe($officialExe) {
    # IW4x-32 runs on IW4x's 32-bit iw4x.exe: keep a copy of the official one while it is there, put it back when it
    # is missing or became a 64-bit file. IW4x-32 never downloads IW4x's own files: no copy = a clear message.
    $exe = G 'iw4x.exe'; $bak = F 'backup/iw4x.exe'; $mark = F 'backup/iw4x.exe.sha256'
    $known = @(@($officialExe, $OFFICIAL_EXE) | Where-Object { $_ })
    if (Test-Path -LiteralPath $mark) { try { $known += ((Get-Content -LiteralPath $mark -Raw).Trim() -split '\s+')[0] } catch { } }
    $have = Sha $exe
    if ($have -and ($known -contains $have)) {
        if ((Sha $bak) -ne $have) {
            New-Item -ItemType Directory -Force -Path (F 'backup') | Out-Null
            Copy-Item -LiteralPath $exe -Destination $bak -Force
            Set-Content -LiteralPath $mark -Value $have -Encoding ASCII
        }
        return
    }
    if ($have -and (Pe-Machine $exe) -ne 'x64') { return }   # some other 32-bit / unknown iw4x.exe: not ours to judge
    $why = if ($have) { 'now a 64-bit file' } else { 'missing' }
    if ((Sha $bak) -and ($known -contains (Sha $bak))) {
        Say "IW4x's 32-bit iw4x.exe is $why - putting the official 32-bit one back (IW4x-32 runs on it)"
        $tmp = G 'iw4x.exe.iw4x32-new'
        Copy-Item -LiteralPath (F 'backup/iw4x.exe') -Destination $tmp -Force   # a restore from backup/ only
        Move-Item -LiteralPath $tmp -Destination $exe -Force
        return
    }
    $script:NoX86Exe = $true
    $what = if ($have) { 'a 64-bit file now' } else { 'missing' }
    throw "IW4x-32 needs IW4x's official 32-bit iw4x.exe in the game folder, and it is $what. Run the official IW4x launcher once and pick the classic IW4x (x86) client, then start IW4x-32 again."
}
function Repair($m) {
    # IW4x-32's iw4x.dll belongs in the game folder whenever IW4x-32 starts: the official IW4x launcher (vanilla, its
    # file check) puts the official one back - a new official one becomes the backup. An IW4x older than the one
    # IW4x-32 is built for is updated first; a newer one stays (vanilla runs it, IW4x-32 runs its own build).
    Restore-V1Exe $(if ($m -and $m.official) { $m.official.'iw4x.exe' } else { $OFFICIAL_EXE })
    Ensure-X86Exe $(if ($m -and $m.official) { $m.official.'iw4x.exe' } else { $null })
    if (-not (Test-Path -LiteralPath (G 'iw4x.dll'))) {
        Say 'iw4x.dll is missing - the official IW4x launcher repairs IW4x'; Install-Official | Out-Null
        if (-not (Test-Path -LiteralPath (G 'iw4x.dll'))) { throw 'IW4x is not installed in the game folder' }
    }
    $ours = Sha (F 'iw4x.dll')
    if ((Sha (G 'iw4x.dll')) -ne $ours -and -not (Dll-Info (G 'iw4x.dll'))[1]) {
        if ((Sha (G 'iw4x.dll')) -eq (Sha (F 'backup/iw4x.dll'))) { Say 'the official IW4x iw4x.dll is back (IW4x launcher?) - putting IW4x-32 back' }
        else {
            $v = Iw4x-Version; if (-not $v) { $v = '(unknown version)' }
            Say "the official IW4x launcher installed IW4x $v$(Bits (G 'iw4x.dll')) - kept as your vanilla IW4x"; Backup-Dll
        }
    }
    Update-Iw4x
    if ((Sha (G 'iw4x.dll')) -ne $ours) { Install-Ours }
}
function Update-Iw4x {
    # y older than x: the official IW4x launcher updates IW4x (at most every 15 min - it asks GitHub)
    $x = Built-For; $y = Iw4x-Version
    if (-not $y -or (VNum $y) -ge (VNum $x)) { return }
    if (-not (Remote-Due)) { Say "your IW4x $y is older than $x (IW4x-32 is built for it) - the IW4x launcher tried less than 15 min ago"; return }
    Say "your IW4x $y is older than $x (IW4x-32 is built for it) - the official IW4x launcher updates it ..."
    $p = Run-Launcher '--skip-launch'
    if ($p -and (Test-Path -LiteralPath (G 'iw4x.dll'))) { Backup-Dll }
    if ((VNum (Iw4x-Version)) -lt (VNum $x)) { Say "the IW4x launcher did not update IW4x (exit $(if ($p) { $p.ExitCode } else { '-' })) - start again later to retry" }
}
function Update-Kit($m) {
    # every file of the release whose SHA-256 differs: download all, check all, then swap them in
    $skip = @($m.legacy)
    $todo = @($m.files.PSObject.Properties | Where-Object { $skip -notcontains $_.Name -and (Sha (P $Kit $_.Name)) -ne $_.Value })
    Say "IW4x-32 $($m.version): downloading $($todo.Count) file(s) ..."
    $stage = P $Files ('.update-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    try {
        foreach ($t in $todo) {
            $url = $m.base_url + ((($t.Name -split '/') | ForEach-Object { [Uri]::EscapeDataString($_) }) -join '/')
            $data = Get-Bytes $url 120
            if ((ShaBytes $data) -ne $t.Value) { throw "download check failed for $($t.Name) - nothing was changed" }
            $dst = P $stage $t.Name
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
            [IO.File]::WriteAllBytes($dst, $data)
        }
        foreach ($t in $todo) {   # all verified: swap in (this script is already loaded; the .bat is one line)
            $dst = P $Kit $t.Name
            New-Item -ItemType Directory -Force -Path (Split-Path -Parent $dst) | Out-Null
            Move-Item -LiteralPath (P $stage $t.Name) -Destination $dst -Force
        }
    } finally { Remove-Item -LiteralPath $stage -Recurse -Force -ErrorAction SilentlyContinue }
}
function Do-Update {
    # a new IW4x-32: every changed file downloaded and checked, then IW4x-32 is put (back) in
    $have = Installed-Version
    $m = $null
    if (-not $NoUpdate) {
        try { $m = Get-Manifest }
        catch {
            if ("$($_.Exception.Message)" -like 'UNSIGNED:*') { Say "update refused: $(("$($_.Exception.Message)").Substring(10)) - starting IW4x-32 $have as it is" }
            else { Say "no update check (no internet?) - starting IW4x-32 $have" }
        }
    }
    if ($m -and (KVer $m.version) -gt (KVer $have) -and (Game-Running)) { Say 'the game is running - updating next time'; $m = $null }
    Repair $m
    if (-not $m -or (KVer $m.version) -le (KVer $have)) { return }
    Update-Kit $m
    Repair $m                                    # the new iw4x.dll in; an IW4x older than it is built for: updated
    Migrate-Legacy | Out-Null
    Say "updated to IW4x-32 $($m.version) (built for IW4x $(Built-For))"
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
    $found = @()
    foreach ($lib in Steam-Libraries) {
        $common = P $lib 'steamapps/common'
        if (-not (Test-Path -LiteralPath $common)) { continue }
        foreach ($d in @(Get-ChildItem -LiteralPath $common -Directory -Filter "$MW2*" -ErrorAction SilentlyContinue)) {
            if ((Is-Game $d.FullName) -and $found -notcontains $d.FullName) { $found += $d.FullName }
        }
    }
    if ($found.Count -eq 1) { Say "found Modern Warfare 2: $($found[0])"; return $found[0] }
    if ($found.Count -gt 1) {
        Write-Host 'Modern Warfare 2 is installed in more than one place:'
        for ($n = 0; $n -lt $found.Count; $n++) { Write-Host "  [$($n + 1)] $($found[$n])" }
        $a = if (Interactive) { Read-Host 'Which one? (Enter = 1)' } else { '' }
        if (-not $a) { $a = '1' }
        if ($a -match '^\d+$' -and [int]$a -ge 1 -and [int]$a -le $found.Count) { return $found[[int]$a - 1] }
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
    Get-ChildItem -LiteralPath $Files -Force | Where-Object { $_.Name -ne 'backup' -and $_.Name -ne 'mode.txt' -and $_.Name -ne 'state.json' -and $_.Name -notlike '.*' } |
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
            $l.IconLocation = (G 'iw4x.exe') + ',0'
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
    # IW4x (official launcher) + IW4x-32 into $Game, then the shortcuts
    Say "setting up IW4x-32 in $Game"
    if (Game-Running) { Say 'ERROR: IW4x is running - close the game and try again'; return $false }
    # the official launcher only when there is no official IW4x here (it asks GitHub and checks every file)
    if (-not (Test-Path -LiteralPath (G 'iw4x.exe')) -or -not (Sha (Official-Dll))) { Install-Official | Out-Null }
    Restore-V1Exe $OFFICIAL_EXE
    if (-not (Sha (Official-Dll)) -or -not (Test-Path -LiteralPath (G 'iw4x.exe'))) {
        Say 'ERROR: IW4x could not be installed - is the internet working? Start IW4x-32 again to retry.'
        return $false
    }
    Backup-Dll
    Update-Iw4x
    if ((Sha (G 'iw4x.dll')) -ne (Sha (F 'iw4x.dll'))) { Install-Ours }
    Make-Shortcuts
    Say 'IW4x-32 is installed.'
    return $true
}
function Do-Setup {
    $g = $SetupPath
    if (-not $g) { $g = Pick-Game }
    if (-not $g) { Say 'nothing was changed'; return $false }
    if (-not (Is-Game $g)) { Say "ERROR: no iw4mp.exe or iw4x.exe in $g - nothing was changed"; return $false }
    $g = (Resolve-Path -LiteralPath $g).Path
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
function Select-Mode {
    $modes = @('iw4x32', 'vanilla', 'server', 'vanilla-server', 'uninstall', 'fix')
    $def = Read-Mode
    if ($env:IW4X32_NO_MENU -eq '1' -or -not (Interactive)) { return $def }
    $d = [array]::IndexOf($modes, $def) + 1
    Write-Host ''
    Write-Host "  IW4x-32 $(Installed-Version) - Modern Warfare 2 with up to $Players players"
    Write-Host "  game: $Game"
    Write-Host "  $(Version-Status)"
    Write-Host ''
    Write-Host "  [1] Play IW4x-32          IW4x-32 servers up to $Players players, and normal ones"
    Write-Host '  [2] Play vanilla IW4x     the official IW4x'
    Write-Host "  [3] Host a $Players-player server   (port $Port)"
    Write-Host "  [4] Host a normal IW4x server (port $Port)"
    Write-Host '  [5] Uninstall IW4x-32'
    Write-Host '  [6] Game crashed / stuck?  closes what is left of it, so Steam can start it again'
    Write-Host ''
    Write-Host -NoNewline "  Press 1-6 - or wait: [$d] starts in 5 s "
    $end = (Get-Date).AddSeconds(5); $pick = $d
    while ((Get-Date) -lt $end) {
        if (-not [Console]::KeyAvailable) { Start-Sleep -Milliseconds 100; continue }
        $k = [Console]::ReadKey($true)
        if ($k.Key -eq [ConsoleKey]::Enter) { break }
        if ("$($k.KeyChar)" -match '^[1-6]$') { $pick = [int]"$($k.KeyChar)"; break }
        $end = (Get-Date).AddSeconds(30)                 # a key that is no choice: wait for one
    }
    Write-Host $pick
    $m = $modes[$pick - 1]
    if ($m -ne 'uninstall' -and $m -ne 'fix') { try { Set-Content -LiteralPath (F 'mode.txt') -Value $m -Encoding ASCII } catch { } }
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
function Is-GameExe($name) { "$name" -match '^(iw4x\.exe|iw4x \(mm\)|iw4mp\.exe)' }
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
        if (-not (Interactive)) { Say 'IW4x is already running - not starting it twice (IW4x-32.bat --fix closes it)'; return $false }
        if ((Read-Host '[IW4x-32] IW4x is still running - hung after a crash? Close it and start again? [Y/n]') -match '^[nN]') { return $false }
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
    # what the official IW4x launcher does, minus its file check: without steam_appid.txt / SteamAppId Steam
    # takes over and starts normal MW2
    $exe = G 'iw4x.exe'
    if (-not (Test-Path -LiteralPath $exe)) { Say "ERROR: no iw4x.exe in $Game - run IW4x-32.bat --setup"; return 1 }
    Write-Host "  command: `"$exe`" $($GameArgs -join ' ')"
    if ($Dry -or $env:IW4X32_NO_START -eq '1') { return 0 }
    if (-not (Test-Path -LiteralPath (G 'steam_appid.txt'))) { Set-Content -LiteralPath (G 'steam_appid.txt') -Value '10190' -Encoding ASCII }
    $env:SteamAppId = '10190'; $env:SteamGameId = '10190'
    Say 'starting IW4x-32 ...'
    if ($GameArgs.Count) { Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $GameArgs } else { Start-Process -FilePath $exe -WorkingDirectory $Game }
    return 0
}
function Start-Server($slots, $cfg, $label) {
    $exe = G 'iw4x.exe'
    if (-not (Test-Path -LiteralPath $exe)) { Say "ERROR: no iw4x.exe in $Game - run IW4x-32.bat --setup"; return 1 }
    if ($slots -eq $Players -and (Sha (G 'iw4x.dll')) -ne (Sha (F 'iw4x.dll'))) { Say 'ERROR: IW4x-32 is not installed - run IW4x-32.bat --setup'; return 1 }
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
    Write-Host "  command:     iw4x.exe $($sa -join ' ')"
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
        Copy-Item -LiteralPath (F 'backup/iw4x.dll') -Destination (G 'iw4x.dll') -Force
        Restore-V1Exe $null
        Say 'the official IW4x files are back'
    } else { Say 'no backup of the official iw4x.dll - the official IW4x launcher repairs it'; Install-Official | Out-Null }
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
    if ($Setup -or -not $Game) {
        if (-not (Do-Setup)) { Wait-Close; exit 1 }
        if (-not $Mode -and $Setup) { exit 0 }
    } elseif (-not (Test-Path -LiteralPath (F 'backup/iw4x.dll')) -and (Sha (G 'iw4x.dll')) -ne (Sha (F 'iw4x.dll'))) {
        if (-not (Install-Here)) { Wait-Close; exit 1 }  # the kit is in the game folder but was never installed
    } elseif ($migrated) { Make-Shortcuts }
    if ($Mode -eq 'fix') { exit (Do-Fix) }
    if (-not $Mode) { $Mode = Select-Mode }
    while ($Mode -eq 'fix') { Do-Fix | Out-Null; $Mode = Select-Mode }   # [6] in the menu: clean up, then the menu again
    switch ($Mode) {
        'vanilla' {
            Restore-Official
            if ($Dry -or $env:IW4X32_NO_START -eq '1') { Say "starting vanilla IW4x $(Iw4x-Version)" }
            elseif (Clear-Leftovers) {
                $remote = Remote-Due
                Say ("starting vanilla IW4x $(Iw4x-Version) (the official IW4x launcher" + $(if ($remote) { ' updates it first) ...' } else { ', no online check - it checked less than 15 min ago) ...' }))
                if (-not (Run-Launcher $null $remote)) { $rc = 1 }
            }
        }
        'vanilla-server' { if (-not $Dry) { Restore-Official }; $rc = Start-Server 18 'server_vanilla.cfg' 'IW4x server - vanilla, 18 players' }
        'server' { if (-not $Dry) { Do-Update }; $rc = Start-Server $Players 'server_iw4x32.cfg' "IW4x-32 server - $Players players" }
        'uninstall' { $rc = Do-Uninstall }
        default {
            if (-not $Dry) { Do-Update }
            Say (Version-Status)
            if ($Dry -or $env:IW4X32_NO_START -eq '1' -or (Clear-Leftovers)) { $rc = Start-Game }
        }
    }
} catch {
    Say "ERROR: $($_.Exception.Message)"
    $rc = 1
    if ($Game -and ($Mode -eq 'iw4x32' -or -not $Mode) -and -not $script:NoX86Exe) { Say 'starting the game anyway'; try { $rc = Start-Game } catch { } }
    if ($rc -ne 0) { Wait-Close }
}
if ($Warned -and (Interactive)) { Start-Sleep -Seconds 5 }   # let a warning be read before the window closes
exit $rc
