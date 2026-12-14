# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# scripts/build-recorder-ffmpeg.sh on Windows: from a PowerShell with the MSVC
# environment (x64 Native Tools), through MSYS2's bash (C:\msys64, or $env:MSYS2_ROOT).
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$root = Split-Path -Parent $PSScriptRoot
$msys = if ($env:MSYS2_ROOT) { $env:MSYS2_ROOT } else { 'C:\msys64' }
$bash = "$msys\usr\bin\bash.exe"
if (-not (Test-Path $bash)) { throw "MSYS2 is not at $msys" }
if (-not (Get-Command cl -ErrorAction SilentlyContinue)) { throw 'cl is not on PATH: use an x64 Native Tools prompt' }
$env:MSYS2_PATH_TYPE = 'inherit'
$env:CHERE_INVOKING = '1'
if (-not (Test-Path "$msys\usr\bin\make.exe")) {
    & $bash -lc 'pacman -Sy --noconfirm --needed make diffutils'
    if ($LASTEXITCODE -ne 0) { throw 'make could not be installed in MSYS2' }
}
$script = (& "$msys\usr\bin\cygpath.exe" -u "$root\scripts\build-recorder-ffmpeg.sh").Trim()
& $bash -lc "bash '$script'"
if ($LASTEXITCODE -ne 0) { throw "the FFmpeg build failed ($LASTEXITCODE)" }
