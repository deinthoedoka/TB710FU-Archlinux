#Requires -Version 5.1
<#
  verify.ps1 - post-flash verification helper for the TB710FU Arch ROM v3.

    .\verify.ps1                       re-check package hashes + device state
    .\verify.ps1 -TabletSsh 192.168.x  run the tablet-side cleanliness verifier
                                       over SSH (the tablet must have
                                       `sudo systemctl enable --now sshd` and
                                       a network reachable from this PC)

  The deep checks (excluded apps absent, Steam/Firefox first-boot clean,
  partition sizes) run ON the tablet: /usr/local/bin/tb-verify-clean.sh, baked
  into the installed system. This script re-verifies the package, reports the
  device state, and either runs the verifier remotely or prints the manual
  checklist.
#>
[CmdletBinding()]
param(
    [string]$TabletSsh,
    [switch]$SkipChecksum,
    [string]$SshUser = 'root'
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
. "$PSScriptRoot\lib-tb710fu.ps1"

$Root = Get-PackageRoot

if (-not $SkipChecksum) {
    Say 'package integrity'
    Test-PackageFiles $Root
    Test-Checksums $Root
}

Say 'device state'
$Fastboot = Get-FastbootExe $Root
$st = Get-DeviceState $Fastboot
if ($st.Online) {
    Warn 'the tablet is still in the bootloader - the last flash did not finish; see docs\risks.md'
} else {
    Write-Host 'no fastboot device - good: it means the tablet booted the installed system'
}

if ($TabletSsh) {
    Say "tablet-side cleanliness verifier over SSH ($SshUser@$TabletSsh)"
    $ssh = Get-Command ssh.exe -ErrorAction SilentlyContinue
    if (-not $ssh) { $ssh = Get-Command ssh -ErrorAction SilentlyContinue }
    if (-not $ssh) {
        Warn 'no OpenSSH client found (install "OpenSSH Client" in optional features); printing the manual checklist instead'
    } else {
        $r = Invoke-Native -Exe $ssh.Source -Arguments @("$SshUser@$TabletSsh", '/usr/local/bin/tb-verify-clean.sh')
        Write-Host $r.Output
        if ($r.Code -ne 0) { Fail 'tb-verify-clean.sh reported FAIL (output above)' }
        Say 'verify: PASS (package + tablet cleanliness)'
        exit 0
    }
}

Say 'manual tablet checklist (console or SSH as root)'
Write-Host @'
  tb-verify-clean.sh            # excluded apps + privacy assertions, must print VERIFY-CLEAN: PASS
  lsblk -o NAME,SIZE,PARTLABEL,MOUNTPOINTS /dev/sda   # partition sizes match docs\storage-matrix.md
  df -h /                       # ext4 root, LABEL=arch-root
  pacman -Qs 'localsend|linuxqq|zcode'                # must print nothing
  firefox &                       # first start = fresh profile, no account
  steam   &                       # first start = login window, no account/games
  droidloomctl list               # Android cell initialised, no preinstalled user apps
  lsblk -o NAME,SIZE,PARTLABEL /dev/sda | grep -w userdata   # dual mode only
See docs\acceptance-checklist.md for the full acceptance matrix.
'@
Write-Host 'verify: package checked; tablet-side PASS still pending (run the checklist).'
