#Requires -Version 5.1
<#
  flash_single.ps1 - install the TB710FU Arch ROM v3 in SINGLE-system mode.

    .\flash_single.ps1        interactive (YES confirmation required)
    .\flash_single.ps1 -Yes   scripted reinstall (confirmation skipped)

  IRREVERSIBLE: the Android userdata partition is reformatted as Arch. All
  Android user data is lost; there is no Android left to boot afterwards.
  persist/modemst/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore,
  super, boot_b, vbmeta*, dtbo, init_boot, vendor_boot are NOT touched.

  Writes only: boot_a (fastboot), the userdata/arch partition, misc BCB.
#>
[CmdletBinding()]
param([switch]$Yes)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
. "$PSScriptRoot\lib-tb710fu.ps1"

Invoke-EnsureAdmin -ScriptPath $PSCommandPath -Yes ([bool]$Yes)

$Root = Get-PackageRoot
if ($Root.StartsWith('\\')) { Fail 'the package is on a network share - copy it to a local disk first' }

Say 'verify package hashes'
Test-PackageFiles $Root
Test-Checksums $Root

$Fastboot = Get-FastbootExe $Root
Say 'check the device (bootloader: power + volume down)'
$st = Assert-DeviceIsTabletReady $Fastboot
Assert-PartitionState -st $st -Mode 'single'

Confirm-Risk -Skip ([bool]$Yes) -Text @'
SINGLE-SYSTEM install will:
  * erase ALL Android user data (the userdata partition becomes the Arch root)
  * rename userdata -> arch, extending it to the end of the disk
    (capacity-adaptive: 8+128 / 8+256 / 12+256 / 12+512 all work)
  * boot straight into Arch afterwards (no dual-boot menu)
  * leave persist/modemst/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore,
    super, boot_b, vbmeta*, dtbo, init_boot, vendor_boot untouched

Preconditions you must have done: battery >= 50%, your own backups, model
confirmed = Lenovo Xiaoxin Pad Pro GT / TB710FU. Android user data cannot be
restored later (QTEE anti-rollback forbids flashing old userdata dumps).
'@

Say 'unpack the rootfs (one-time; ~30 GiB under work\)'
Test-DiskFree $Root 40
$Image = Unpack-Rootfs $Root

Say 'firewall + NBD server (TCP 10809)'
Add-FirewallRule
$nbd = Start-NbdServer $Root $Image

try {
    Say 'write boot_install_single.img to boot_a and reboot'
    $boot = Join-Path $Root 'images\single\boot_install_single.img'
    $r = Invoke-Native -Exe $Fastboot -Arguments @('flash', 'boot_a', $boot)
    Write-Host $r.Output
    if ($r.Code -ne 0) { Fail "fastboot flash failed (exit $($r.Code))" }
    Invoke-Native $Fastboot @('reboot') | Out-Null

    Say 'wait for the USB-NBD link (172.16.42.x on this PC)'
    Wait-UsbAddress

    Say 'the installer now runs on the tablet (watch its screen; DO NOT unplug)'
    if (-not (Wait-FastbootDevice $Fastboot 45)) {
        Fail 'timed out waiting for the installer. Check the tablet screen and work\nbd.log; do NOT unplug yet - see docs\risks.md'
    }

    Say 'installer finished; rebooting into the installed system'
    Invoke-Native $Fastboot @('reboot') | Out-Null
    Say 'done'
    Write-Host 'First boot takes a few minutes (GNOME + droidloom initialise the fresh Android cell).'
    Write-Host 'Default password for alarm and root: tb710fu  (change it right after login).'
    Write-Host 'Now run scripts\verify.ps1 plus the tablet checklist in docs\acceptance-checklist.md.'
} finally {
    if ($nbd -and -not $nbd.HasExited) { Stop-Process -Id $nbd.Id -Force -ErrorAction SilentlyContinue }
}
