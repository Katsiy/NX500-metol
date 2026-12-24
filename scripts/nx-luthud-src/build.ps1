# Cross-compile nx-luthud (ARMv7, glibc 2.13) using local Zig
$ErrorActionPreference = 'Stop'

$ZigExe = 'C:\DsNX\_host\zig\zig.exe'
$Src    = Join-Path $PSScriptRoot 'nx_luthud.c'
$OutBin = Join-Path $PSScriptRoot 'nx-luthud'
$TmpBin = "$OutBin.tmp"

if (-not (Test-Path $ZigExe)) { throw "Zig not found at $ZigExe" }
Remove-Item -Force -ErrorAction SilentlyContinue $TmpBin

& $ZigExe cc `
    -target arm-linux-gnueabi.2.13 -mcpu=generic+v7a -marm -O2 -fno-lto -fPIC `
    '-Wl,-z,nocopyreloc' -s -Wall -Wextra `
    -DNX_ZIG_GLIBC213_COMPAT `
    -o $TmpBin $Src -ldl -lpthread
if ($LASTEXITCODE -ne 0) { throw "zig cc failed with exit code $LASTEXITCODE" }

Move-Item -Force $TmpBin $OutBin
$item = Get-Item $OutBin
$md5  = (Get-FileHash -Algorithm MD5 $OutBin).Hash.ToLower()
Write-Host "OK: $($item.Length) bytes, MD5=$md5 -> $OutBin" -ForegroundColor Green
