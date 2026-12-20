# SPDX-License-Identifier: GPL-3.0-only
# see LICENSE (additional term on the name)
# Makes the release zip: builds a clean Release (the binaries name their .pdb without a folder; the .pdb files are not packed) and packs
#   vcursor-<version>-win-x64\bin\        vcursor.exe, vcursor.dll, vcursor-testtarget.exe
#   vcursor-<version>-win-x64\mcp\        server.py, cli.py, requirements.txt
#   vcursor-<version>-win-x64\docs\, examples\, README.md, USAGE.md, LICENSE, THIRD-PARTY-NOTICES.md, CONTRIBUTING.md, CHANGELOG.md, VERSION,
#     and the translations README.*.md, CONTRIBUTING.*.md, CHANGELOG.*.md (docs\ carries guidance.*.md)
# into <Out>\vcursor-<version>-win-x64.zip, plus <zip>.sha256 ("<sha256>  <zip name>"). The version comes from VERSION.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\make-release.ps1 -Out <folder> [-BuildDir <folder>]
# The binaries are checked for the build folder's path and the user name before packing (a hit stops it, exit 3).
param([Parameter(Mandatory)][string]$Out, [string]$BuildDir = "")
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
$version = (Get-Content (Join-Path $root "VERSION") -TotalCount 1).Trim()
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw "VERSION: '$version' is not x.y.z" }
if (-not $BuildDir) { $BuildDir = Join-Path ([IO.Path]::GetTempPath()) "vcursor-release-build" }
$name = "vcursor-$version-win-x64"

& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $root "build.ps1") -Config Release -Clean -Out $BuildDir
if ($LASTEXITCODE) { throw "build failed (exit $LASTEXITCODE)" }

New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path
$stage = Join-Path $Out $name
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force (Join-Path $stage "bin"), (Join-Path $stage "mcp") | Out-Null
foreach ($f in "vcursor.exe", "vcursor.dll", "vcursor-testtarget.exe") { Copy-Item (Join-Path $BuildDir $f) (Join-Path $stage "bin") }
foreach ($f in "server.py", "cli.py", "requirements.txt") { Copy-Item (Join-Path $root "mcp\$f") (Join-Path $stage "mcp") }
foreach ($d in "docs", "examples") { Copy-Item -Recurse (Join-Path $root $d) (Join-Path $stage $d) }
foreach ($f in "README.md", "USAGE.md", "LICENSE", "THIRD-PARTY-NOTICES.md", "CONTRIBUTING.md", "CHANGELOG.md", "VERSION") { Copy-Item (Join-Path $root $f) $stage }
foreach ($p in "README.*.md", "CONTRIBUTING.*.md", "CHANGELOG.*.md") { Copy-Item (Join-Path $root $p) $stage }

# no local paths in the binaries (the build folder, the user name)
$needles = @($BuildDir, $root, $env:USERNAME, $env:COMPUTERNAME) | ? { $_ -and $_.Length -ge 4 }
foreach ($b in Get-ChildItem (Join-Path $stage "bin") -File) {
    $bytes = [IO.File]::ReadAllBytes($b.FullName)
    $text = [Text.Encoding]::GetEncoding(28591).GetString($bytes) + [Text.Encoding]::Unicode.GetString($bytes)
    foreach ($n in $needles) {
        if ($text.IndexOf($n, [StringComparison]::OrdinalIgnoreCase) -ge 0) { Write-Error "bin\$($b.Name) contains '$n': not packed" -ErrorAction Continue; exit 3 }
    }
}

$zip = Join-Path $Out "$name.zip"
if (Test-Path $zip) { Remove-Item -Force $zip }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$fixed = [DateTimeOffset]::new(2026, 1, 1, 0, 0, 0, [TimeSpan]::Zero)
$fs = [IO.File]::Open($zip, [IO.FileMode]::CreateNew)
$za = [IO.Compression.ZipArchive]::new($fs, [IO.Compression.ZipArchiveMode]::Create)
try {   # sorted entries, fixed timestamps: the same files give the same zip
    foreach ($f in Get-ChildItem $stage -Recurse -File | Sort-Object FullName) {
        $rel = $name + "/" + $f.FullName.Substring($stage.Length + 1).Replace("\", "/")
        $e = $za.CreateEntry($rel, [IO.Compression.CompressionLevel]::Optimal)
        $e.LastWriteTime = $fixed
        $s = $e.Open(); try { $bytes = [IO.File]::ReadAllBytes($f.FullName); $s.Write($bytes, 0, $bytes.Length) } finally { $s.Dispose() }
    }
} finally { $za.Dispose(); $fs.Dispose() }
$hash = (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant()
[IO.File]::WriteAllText("$zip.sha256", "$hash  $name.zip`n")
Remove-Item -Recurse -Force $stage
Write-Host "release: $zip ($hash)"
