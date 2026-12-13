#Requires -Version 5.1
<#
  check_env.ps1 - pre-flight environment check for the TB710FU Arch ROM v3.

    .\check_env.ps1              full check (tablet must be in the bootloader)
    .\check_env.ps1 -SkipDevice  package/host checks only (tablet not plugged yet)

  Read-only: writes nothing, touches no device. Exit code 0 = ready.
#>
[CmdletBinding()]
param([switch]$SkipDevice)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
. "$PSScriptRoot\lib-tb710fu.ps1"

$failures = @()

Say 'host'
if (-not [Environment]::Is64BitOperatingSystem) { Fail 'a 64-bit Windows is required' }
$os = [Environment]::OSVersion.Version
Write-Host ("Windows {0}.{1} build {2}, 64-bit; PowerShell {3}" -f $os.Major, $os.Minor, $os.Build, $PSVersionTable.PSVersion)
if ($PSVersionTable.PSVersion.Major -lt 5) { Fail 'PowerShell 5.1+ is required' }

Say 'package layout'
$Root = Get-PackageRoot
if ($Root.StartsWith('\\')) { Fail 'the package is on a network share - copy it to a local disk first' }
Test-PackageFiles $Root

Say 'checksums'
Test-Checksums $Root

Say 'disk space (work\ needs the unpacked image)'
Test-DiskFree $Root 40

Say 'fastboot'
$Fastboot = Get-FastbootExe $Root
Write-Host "fastboot: $Fastboot"

$isAdmin = ([Security.Principal.WindowsPrincipal] `
    [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)
Write-Host ("administrator: {0} (flash scripts elevate themselves; only the firewall rule and the static fallback IP need it)" -f $isAdmin)

if (-not $SkipDevice) {
    Say 'device (in the bootloader: power + volume down)'
    $st = Get-DeviceState $Fastboot
    if (-not $st.Online) {
        Fail @'
No fastboot device found.
  1. Power the tablet off, hold Power + Volume Down until the bootloader screen, plug USB.
  2. Drivers: drivers\README.md (Google USB driver; device manager should show
     "Android Bootloader Interface").
  3. Battery >= 50% and your backups done BEFORE flashing (see docs\risks.md).
'@
    }
    Write-Host "product=$($st.Product) unlocked=$($st.Unlocked) slot=$($st.Slot)"
    if ($st.Product -notmatch 'TB710FU|tb710fu|sm8650|SM8650|topaz_') {
        Fail "product=$($st.Product) is not a TB710FU - this package is model-specific; refusing"
    }
    if ($st.Unlocked -ne 'yes') { Fail 'bootloader is not unlocked - unlocking is a precondition (do not flash locked devices)' }
    if ($st.Slot -ne 'a') { Fail "current-slot=$($st.Slot); run tools\fastboot.exe set_active a first" }
    Write-Host "userdata=$(if ($st.UdSize) { $st.UdSize } else { 'none' })  arch=$(if ($st.ArchSize) { $st.ArchSize } else { 'none' })"
    if ($st.ArchSize -and -not $st.UdSize) {
        Warn 'device already runs this ROM (arch, no userdata): run tb-prepare-reinstall.sh ON the tablet before flashing (docs\reinstall.md)'
    }
} else {
    Say 'device check skipped (-SkipDevice)'
}

Say 'summary'
Write-Host 'check_env: PASS - proceed with scripts\flash_single.ps1 or scripts\flash_dual.ps1'
exit 0
