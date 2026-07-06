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

    if ($status.Installed) {
        Write-Host '  Driver service : installed' -ForegroundColor Green
    } else {
        Write-Host '  Driver service : not installed' -ForegroundColor Yellow
        Write-Host ''
        Write-Host '  Without it Windows cannot create a second monitor. The host'
        Write-Host '  application will connect and then report that no display could'
        Write-Host '  be created, which is correct rather than a bug.'
    }

    Write-Host "  Test signing   : $(if ($status.TestSigning) { 'on' } else { 'off' })"

    Write-Host ''
    Write-Host '  Display devices currently present:'
    Get-PnpDevice -Class Display -ErrorAction SilentlyContinue |
        ForEach-Object { Write-Host "    $($_.Status.PadRight(8)) $($_.FriendlyName)" }
    Write-Host ''
}

function Install-Driver {
    if (-not (Test-Administrator)) {
        throw 'Installing a driver needs an elevated PowerShell prompt.'
    }

    if (-not (Test-Path $InfPath)) {
        throw @"
Driver package not found at:
  $InfPath

Build it first with the Windows Driver Kit, then sign it. See
windows/driver/README.md for the steps. Pass -InfPath if the package is
somewhere else.
"@
    }

    $status = Get-DriverStatus
    if (-not $status.TestSigning) {
        Write-Host ''
        Write-Host 'Test signing is off.' -ForegroundColor Yellow
        Write-Host 'Windows will refuse a driver that is not signed by a trusted'
        Write-Host 'certificate. For development, enable test signing and restart:'
        Write-Host ''
        Write-Host '    bcdedit /set testsigning on'
        Write-Host ''
        Write-Host 'Test signing weakens a real security boundary. Turn it off again'
        Write-Host 'when you are finished with it.'
        Write-Host ''

        $answer = Read-Host 'Continue anyway? (y/N)'
        if ($answer -ne 'y') { return }
    }

    Write-Host "Installing $InfPath ..."
    & pnputil.exe /add-driver $InfPath /install
    if ($LASTEXITCODE -ne 0) {
        throw "pnputil failed with exit code $LASTEXITCODE. A signature problem is the usual cause."
    }

    Write-Host ''
    Write-Host 'Installed.' -ForegroundColor Green
    Write-Host 'Confirm with:  ipaddisplay-host.exe --check'
}

function Uninstall-Driver {
    if (-not (Test-Administrator)) {
        throw 'Removing a driver needs an elevated PowerShell prompt.'
    }

    # Find the published name Windows assigned, which is not the original file
    # name and is what pnputil needs to remove it.
    $published = (& pnputil.exe /enum-drivers) -join "`n"
    $matches = [regex]::Matches($published,
        'Published Name:\s+(oem\d+\.inf)[\s\S]*?Original Name:\s+ipaddisplay\.inf')

    if ($matches.Count -eq 0) {
        Write-Host 'No iPadDisplay driver package is installed.' -ForegroundColor Yellow
        return
    }

    foreach ($match in $matches) {
        $name = $match.Groups[1].Value
        Write-Host "Removing $name ..."
        & pnputil.exe /delete-driver $name /uninstall /force
    }

    Write-Host ''
    Write-Host 'Removed.' -ForegroundColor Green
}

switch ($Action) {
    'install'   { Install-Driver; Show-Status }
    'uninstall' { Uninstall-Driver; Show-Status }
    'status'    { Show-Status }
}
