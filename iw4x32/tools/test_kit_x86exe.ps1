param($Script)
$ast = [System.Management.Automation.Language.Parser]::ParseFile($Script, [ref]$null, [ref]$null)
$want = 'Say','P','F','G','Sha','Pe-Machine','Bits','Ensure-X86Exe'
foreach ($f in $ast.FindAll({ $args[0] -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
    if ($want -contains $f.Name) { . ([scriptblock]::Create($f.Extent.Text)) }
}
$OFFICIAL_EXE = '49ea90e34c9cd64d9d0ae7f4b399e4ecc5ea13976823b2b8667390a4b8767009'
$t = Join-Path ([IO.Path]::GetTempPath()) ("ps-x86exe-" + [guid]::NewGuid()); New-Item -ItemType Directory $t | Out-Null
$script:Game = Join-Path $t 'game'; $script:Files = Join-Path $t 'files'; New-Item -ItemType Directory $script:Game,$script:Files | Out-Null
$pass = 0; $fail = 0
function Gate($ok, $what) { if ($ok) { $script:pass++; "  ok   $what" } else { $script:fail++; "  FAIL $what" } }
function FakePe([uint16]$m, $txt) { $b = New-Object byte[] 0x40; $b[0]=0x4D; $b[1]=0x5A; [BitConverter]::GetBytes([int]0x40).CopyTo($b,0x3c); $b + [byte[]](0x50,0x45,0,0) + [BitConverter]::GetBytes($m) + (New-Object byte[] 32) + [Text.Encoding]::ASCII.GetBytes($txt) }
$exe = G 'iw4x.exe'
[IO.File]::WriteAllBytes($exe, [Text.Encoding]::ASCII.GetBytes('OFFICIAL-EXE'))
$off = Sha $exe
Gate ((Pe-Machine $exe) -eq $null) 'Pe-Machine: a non-PE file says nothing'
[IO.File]::WriteAllBytes((G 'x.dll'), (FakePe 0x8664 'IW4x r5423')); Gate ((Pe-Machine (G 'x.dll')) -eq 'x64' -and (Bits (G 'x.dll')) -eq ' (64-bit)') 'Pe-Machine/Bits: a PE32+ file is x64'
[IO.File]::WriteAllBytes((G 'y.dll'), (FakePe 0x14c 'IW4x r5318')); Gate ((Pe-Machine (G 'y.dll')) -eq 'x86') 'Pe-Machine: a PE32 file is x86'
Ensure-X86Exe $off | Out-Null
Gate ((Sha (F 'backup/iw4x.exe')) -eq $off -and (Test-Path (F 'backup/iw4x.exe.sha256'))) 'the official 32-bit iw4x.exe is backed up (with its hash)'
[IO.File]::WriteAllBytes($exe, (FakePe 0x8664 'SOMETHING-64'))
$o = Ensure-X86Exe $null 6>&1 | Out-String
Gate ((Sha $exe) -eq $off) 'a 64-bit iw4x.exe is replaced by the backup (no manifest: the recorded hash vouches)'
Remove-Item $exe; Ensure-X86Exe $null | Out-Null; Gate ((Sha $exe) -eq $off) 'a missing iw4x.exe comes back from the backup'
Remove-Item $exe; Remove-Item (F 'backup') -Recurse
$threw = $false; $script:NoX86Exe = $false
try { Ensure-X86Exe $null } catch { $threw = $_.Exception.Message -like "*needs IW4x's official 32-bit iw4x.exe*" }
Gate ($threw -and $script:NoX86Exe) 'control: no exe and no backup - a clear error, and the no-start flag is set'
[IO.File]::WriteAllBytes($exe, (FakePe 0x14c 'OTHER-32'))
$threw = $false; try { Ensure-X86Exe $null } catch { $threw = $true }
Gate (-not $threw -and (Pe-Machine $exe) -eq 'x86') 'control: some other 32-bit iw4x.exe is left alone'
Remove-Item $t -Recurse -Force
"ps1 x86-exe test: $pass passed, $fail failed"; if ($fail) { exit 1 }
