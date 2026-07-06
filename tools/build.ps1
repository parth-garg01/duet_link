# Configure, build, test, and report.
#
# Wraps the CMake invocation so a contributor does not have to remember the
# flags, and finishes by printing what this machine can actually do.

[CmdletBinding()]
param(
    [ValidateSet('Debug', 'RelWithDebInfo', 'Release')]
    [string]$Config = 'RelWithDebInfo',

    [string]$BuildDir = "$PSScriptRoot\..\build",

    [switch]$Clean,
    [switch]$SkipTests,
    [switch]$WarningsAsErrors,

    # Measures every host stage with the real encoder on this machine.
    [switch]$Probe
)

$ErrorActionPreference = 'Stop'
$root = Resolve-Path "$PSScriptRoot\.."

if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host 'Removing the previous build directory ...'
    Remove-Item -Recurse -Force $BuildDir
}

Write-Host ''
Write-Host 'Configuring ...' -ForegroundColor Cyan

$configureArgs = @(
    '-S', $root,
    '-B', $BuildDir,
    "-DCMAKE_BUILD_TYPE=$Config"
)
if ($WarningsAsErrors) { $configureArgs += '-DIPD_WARNINGS_AS_ERRORS=ON' }

& cmake @configureArgs
if ($LASTEXITCODE -ne 0) { throw "Configure failed with exit code $LASTEXITCODE." }

Write-Host ''
Write-Host 'Building ...' -ForegroundColor Cyan
& cmake --build $BuildDir --config $Config
if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE." }

if (-not $SkipTests) {
    Write-Host ''
    Write-Host 'Testing ...' -ForegroundColor Cyan
    & ctest --test-dir $BuildDir --output-on-failure --build-config $Config
    if ($LASTEXITCODE -ne 0) { throw "Tests failed with exit code $LASTEXITCODE." }
}

$hostExe = Join-Path $BuildDir 'bin\ipaddisplay-host.exe'
if (Test-Path $hostExe) {
    Write-Host ''
    Write-Host 'System report' -ForegroundColor Cyan
    & $hostExe --check
}

if ($Probe) {
    $probeExe = Join-Path $BuildDir 'bin\latency_probe.exe'
    if (Test-Path $probeExe) {
        Write-Host ''
        Write-Host 'Latency probe' -ForegroundColor Cyan
        & $probeExe --1440p --frames 300
    } else {
        Write-Host 'The latency probe was not built. Configure with -DIPD_BUILD_TOOLS=ON.'
    }
}

Write-Host ''
Write-Host 'Done.' -ForegroundColor Green
