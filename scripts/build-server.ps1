# Builds libopus then openwire.exe with MinGW-w64 + CMake.
# Usage:  powershell -ExecutionPolicy Bypass -File scripts\build-server.ps1
$ErrorActionPreference = "Stop"

$root = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
$work = Join-Path $env:TEMP "owbuild"
$mingw = Get-ChildItem $work\mingw -Directory | Select-Object -First 1
$gcc = Join-Path $mingw.FullName "bin\g++.exe"
$cmake = (Get-ChildItem $work\cmake -Recurse -Filter cmake.exe | Where-Object { $_.FullName -match '\\bin\\cmake\.exe$' } | Select-Object -First 1).FullName

if (-not (Test-Path $gcc))   { throw "g++ not found under $work\mingw" }
if (-not (Test-Path $cmake)) { throw "cmake.exe not found under $work\cmake" }

$env:PATH = (Join-Path $mingw.FullName "bin") + ";" + (Split-Path $cmake) + ";" + $env:PATH

$opusSrc = (Get-ChildItem $work\opus -Directory | Select-Object -First 1).FullName
$opusBuild = Join-Path $work "opus-build"
$opusPrefix = Join-Path $work "opus-install"

Write-Host "== opus configure"
& $cmake -G "MinGW Makefiles" -S $opusSrc -B $opusBuild `
    -DCMAKE_BUILD_TYPE=Release `
    -DOPUS_BUILD_PROGRAMS=OFF `
    -DOPUS_BUILD_TESTING=OFF `
    -DOPUS_BUILD_SHARED_LIBRARY=OFF `
    ("-DCMAKE_INSTALL_PREFIX=" + $opusPrefix)

Write-Host "== opus build"
& $cmake --build $opusBuild -j 8
& $cmake --install $opusBuild

Write-Host "== openwire configure"
& $cmake -G "MinGW Makefiles" -S $root -B (Join-Path $root "build") `
    -DCMAKE_BUILD_TYPE=Release `
    ("-DOPUS_LIBRARY=" + (Join-Path $opusPrefix "lib\libopus.a")) `
    ("-DOPUS_INCLUDE_DIR=" + (Join-Path $opusPrefix "include"))

Write-Host "== openwire build"
& $cmake --build (Join-Path $root "build") -j 8

$exe = Get-ChildItem (Join-Path $root "build") -Filter "openwire*.exe" | Select-Object -First 2
if (-not $exe) { throw "no executables produced" }
foreach ($e in $exe) { Write-Host ("built: " + $e.FullName + "  " + $e.Length + " bytes") }
