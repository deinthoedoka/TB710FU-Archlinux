#Requires -Version 5.1
<#
  flash_dual.ps1 - install the TB710FU Arch ROM v3 in DUAL-system mode
  (ZUXOS/Android kept, Arch Linux ARM added).

    .\flash_dual.ps1        interactive (YES confirmation required)
    .\flash_dual.ps1 -Yes   scripted reinstall (confirmation skipped)

  IRREVERSIBLE aspects: the GPT is modified (userdata shrunk, a new `arch`
  partition created at the tail) and ZUXOS's userdata/metadata heads are zeroed
  -> the Android side factory-resets on its next boot. Android user data
  cannot be restored (QTEE anti-rollback forbids flashing old userdata dumps).
  super/boot_b/vbmeta*/dtbo/init_boot/vendor_boot and all important partitions
  are NOT touched, so ZUXOS itself stays intact.

  Boot choice afterwards: kShim menu on every power-on, 8 s timeout, default
  entry Arch; volume keys move, power key confirms.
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
Assert-PartitionState -st $st -Mode 'dual'

Confirm-Risk -Skip ([bool]$Yes) -Text @'
DUAL-SYSTEM install will:
  * shrink the Android `userdata` partition and create an `arch` partition in
    the free tail: ZUXOS keeps >= 40 GiB, Arch gets the rest (>= 32 GiB), so
    8+128 / 8+256 / 12+256 / 12+512 boards each use their own capacity
  * factory-reset Android (userdata/metadata heads zeroed; Android will boot
    like a freshly shipped device - any existing Android data is LOST and
    cannot be restored afterwards)
  * write a final boot_a with the kShim menu (ZUXOS / Arch, 8 s, default Arch)
  * leave persist/modemst/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore,
    super, boot_b, vbmeta*, dtbo, init_boot, vendor_boot untouched

Preconditions: battery >= 50%, backups done, model = TB710FU, ZUXOS system
partition images (super) intact. Do NOT run the official Lenovo OTA or an
official flash tool afterwards - both rewrite the GPT and destroy the Arch
partition.
'@

Say 'unpack the rootfs (one-time; ~30 GiB under work\)'
Test-DiskFree $Root 40
$Image = Unpack-Rootfs $Root

Say 'firewall + NBD server (TCP 10809)'
Add-FirewallRule
$nbd = Start-NbdServer $Root $Image

try {
    Say 'write boot_install_dual.img to boot_a and reboot'
    $boot = Join-Path $Root 'images\dual\boot_install_dual.img'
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
    Write-Host 'The 8 s boot menu offers ZUXOS and Arch (default: Arch).'
    Write-Host 'First ZUXOS boot performs the factory-reset first start; first Arch boot'
    Write-Host 'initialises GNOME + the fresh droidloom Android cell (a few minutes).'
    Write-Host 'Default password for alarm and root: tb710fu  (change it right after login).'
    Write-Host 'Now run scripts\verify.ps1 plus the tablet checklist in docs\acceptance-checklist.md.'
} finally {
    if ($nbd -and -not $nbd.HasExited) { Stop-Process -Id $nbd.Id -Force -ErrorAction SilentlyContinue }
}
