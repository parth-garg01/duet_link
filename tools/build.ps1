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
