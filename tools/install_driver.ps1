# Installs or removes the iPadDisplay indirect display driver.
#
# The driver has to be built with the Windows Driver Kit and signed first. See
# windows/driver/README.md. This script only installs what that produced; it
# does not build or sign anything.

[CmdletBinding()]
param(
    [Parameter()]
    [ValidateSet('install', 'uninstall', 'status')]
    [string]$Action = 'status',

    [Parameter()]
    [string]$InfPath = "$PSScriptRoot\..\windows\driver\build\ipaddisplay.inf"
)

$ErrorActionPreference = 'Stop'

function Test-Administrator {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Get-DriverStatus {
    $serviceKey = 'HKLM:\SYSTEM\CurrentControlSet\Services\iPadDisplayIdd'
    $installed = Test-Path $serviceKey

    # The service key is what the host application checks, so this reports the
    # same thing the application will see rather than a different signal.
    [PSCustomObject]@{
        Installed  = $installed
        ServiceKey = $serviceKey
        TestSigning = (bcdedit /enum '{current}' | Select-String 'testsigning\s+Yes') -ne $null
    }
}

function Show-Status {
    $status = Get-DriverStatus

    Write-Host ''
    Write-Host 'iPadDisplay driver status' -ForegroundColor Cyan
    Write-Host '========================='
    Write-Host ''
