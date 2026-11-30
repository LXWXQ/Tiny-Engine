# tools/meshlet/build.ps1
# Builds the offline meshlet splitter (P6-1) with MSVC. No CMake, no third-party deps.
# Kept separate from tools/build.ps1 on purpose: that script does not bootstrap MSVC, and a
# bare cl.exe run dies in D:\work\vulkan\Include\vulkan\vk_platform.h(62): fatal error C1083:
# cannot open "stddef.h". vcvars64 must be called in the same cmd session as cl.
param(
    [ValidateSet("Release", "Debug")]
    [string]$Configuration = "Release"
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$sourceFile = Join-Path $PSScriptRoot "meshlet_split.cpp"
$outDir = Join-Path $root "build\meshlet"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$vcvarsCandidates = @(
    "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
)
$vcvars = $vcvarsCandidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $vcvars) { throw "vcvars64.bat not found; MSVC x64 toolchain is required" }

$optFlags = if ($Configuration -eq "Debug") { "/Zi /Od" } else { "/O2" }
# Debug builds emit a program database; /Fd keeps it under build\meshlet, never the repo root.
$pdbFlags = if ($Configuration -eq "Debug") { '/Fd"' + $outDir + '\vc140.pdb"' } else { "" }
$includeDir = Join-Path $root "src"
$exePath = Join-Path $outDir "meshlet_split.exe"

# Doubled backslash before the closing quote: MSVC reads "\" as an escaped quote.
$command = 'call "' + $vcvars + '" >nul && cl /nologo /std:c++17 /utf-8 /W4 /EHsc ' + $optFlags +
           ' ' + $pdbFlags + ' /I "' + $includeDir + '" /Fo"' + $outDir + '\\" /Fe"' + $exePath +
           '" "' + $sourceFile + '"'
cmd /c $command
if ($LASTEXITCODE -ne 0) { throw "meshlet_split build failed (cl exit $LASTEXITCODE)" }
Write-Host "[meshlet-build] ok -> $exePath"
