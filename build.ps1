# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Builds vcursor.exe, vcursor.dll and vcursor-testtarget.exe (MSVC x64, NMake) into <this folder>\build.
# Usage: powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 [-Clean] [-Config RelWithDebInfo] [-Out <folder>]
# Needs Visual Studio 2022 or its Build Tools with "Desktop development with C++" (MSVC x64, a Windows 10/11 SDK, CMake). Run it from a plain
# PowerShell: it finds Visual Studio with vswhere and imports its x64 developer environment (VCURSOR_VS = a Visual Studio folder overrides).
# -Clean wipes the build folder first (files that are in use are kept and named: the DLL copies in build\loaded\ stay loaded in a
# target for as long as it runs). With a non-English MSVC an incremental build after a header edit can miss dependencies
# (/showIncludes parsing), so the build asks for English compiler messages; use -Clean after touching a header if in doubt.
param([string]$Config = "RelWithDebInfo", [switch]$Clean, [string]$Out = "")
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$build = if ($Out) { $Out } else { Join-Path $root "build" }

if (-not $env:VCToolsVersion) {   # not inside a developer prompt: import the x64 environment of the newest Visual Studio with MSVC x64
    $vs = $env:VCURSOR_VS
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not $vs -and (Test-Path $vswhere)) {
        $saved = $ErrorActionPreference; $ErrorActionPreference = "Continue"
        try { $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1 }
        finally { $ErrorActionPreference = $saved }
    }
    if (-not $vs -or -not (Test-Path (Join-Path $vs "Common7\Tools\VsDevCmd.bat"))) {
        throw "No Visual Studio with the MSVC x64 toolset found. Install the C++ workload (or Build Tools), or set VCURSOR_VS to its folder."
    }
    $installer = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer"
    if (Test-Path $installer) { $env:PATH = "$installer;$env:PATH" }   # VsDevCmd calls vswhere through PATH
    cmd /c "`"$(Join-Path $vs 'Common7\Tools\VsDevCmd.bat')`" -arch=x64 -host_arch=x64 >nul 2>nul && set" | ForEach-Object {
        if ($_ -match '^([^=]+)=(.*)$') { Set-Item -Path "env:$($matches[1])" -Value $matches[2] }
    }
    if (-not $env:VCToolsVersion) { throw "VsDevCmd in $vs did not set up the MSVC x64 environment." }
    Write-Host "Using Visual Studio at $vs (MSVC $env:VCToolsVersion)"
}
$env:VSLANG = "1033"   # English compiler messages: CMake's NMake dependency scan matches the English /showIncludes prefix

if ($Clean -and (Test-Path $build)) {
    $kept = @()
    foreach ($f in @(Get-ChildItem $build -Recurse -Force -File)) {
        try { Remove-Item -Force -LiteralPath $f.FullName } catch { $kept += $f.FullName.Substring($build.Length + 1) }
    }
    foreach ($d in @(Get-ChildItem $build -Recurse -Force -Directory | Sort-Object { $_.FullName.Length } -Descending)) {
        if (-not @(Get-ChildItem -LiteralPath $d.FullName -Force).Count) { try { Remove-Item -Force -LiteralPath $d.FullName } catch {} }
    }
    if ($kept.Count) { Write-Host ("-Clean kept {0} file(s) that are in use: {1}" -f $kept.Count, ($kept -join ", ")) }
}
cmake -S $root -B $build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=$Config
if ($LASTEXITCODE) { throw "configure failed" }
cmake --build $build
if ($LASTEXITCODE) { throw "build failed" }
Write-Host "Built: $build\vcursor.exe, vcursor.dll, vcursor-testtarget.exe"
