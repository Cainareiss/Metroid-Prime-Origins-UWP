# Compiles the UWP host only. It does not claim the game is ready to package.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$SDL3Root,
    [Parameter(Mandatory=$true)][string]$SDL3LibraryDir,
    [string]$WindowsSdkVersion = '10.0.26100.0',
    [ValidateSet('Release','RelWithDebInfo')][string]$Configuration = 'Release'
)
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'Requires Windows + Visual Studio 2022 C++ UWP + Windows SDK.' }
$portRoot = Split-Path -Parent $PSScriptRoot
$source = Join-Path $portRoot 'vendor\Butterscotch'
$build = Join-Path $portRoot 'build-uwp'
foreach ($file in @((Join-Path $SDL3Root 'include\SDL3\SDL.h'), (Join-Path $SDL3LibraryDir 'SDL3.lib'))) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing SDL3-UWP dependency: $file" }
}
Get-Command cmake -ErrorAction Stop | Out-Null
# Use the patched SDL3-UWP tree from Castlevania; desktop SDL is NOT compatible.
$configure = @('-S', $source, '-B', $build, '-G', 'Visual Studio 17 2022', '-A', 'x64',
    '-DCMAKE_SYSTEM_NAME=WindowsStore', "-DCMAKE_SYSTEM_VERSION=$WindowsSdkVersion",
    '-DBACKEND=sdl3', '-DAUDIO_BACKEND=miniaudio', '-DVIDEO_BACKEND=none',
    '-DBUTTERSCOTCH_UWP=ON', '-DBUTTERSCOTCH_REVAMPED_COMPAT=OFF',
    '-DBUTTERSCOTCH_RUNTIME_TESTS=OFF', "-DBUTTERSCOTCH_SDL3_ROOT=$SDL3Root",
    "-DBUTTERSCOTCH_SDL3_INCLUDE_DIR=$SDL3Root/include",
    "-DBUTTERSCOTCH_SDL3_LIBRARY_DIR=$SDL3LibraryDir", '-DENABLE_LEGACY_GL=OFF',
    '-DENABLE_FMOD=OFF', '-DENABLE_PHYSICS=OFF', '-DENABLE_VM_TRACING=OFF',
    '-DENABLE_VM_GML_PROFILER=OFF', '-DENABLE_VM_STUB_LOGS=ON', '-DENABLE_ASAN=OFF')
& cmake @configure
if ($LASTEXITCODE -ne 0) { throw "UWP configuration failed: $LASTEXITCODE" }
& cmake --build $build --config $Configuration --target butterscotch --parallel 2
if ($LASTEXITCODE -ne 0) { throw "UWP compile failed: $LASTEXITCODE" }
Write-Host 'Host compilation finished. This script has NOT been validated on Windows yet.'
Write-Host 'No playable MSIX is generated: Linux gameplay replay passed, but text rendering, SDL3/ANGLE, Xbox input and audio still need validation.'
