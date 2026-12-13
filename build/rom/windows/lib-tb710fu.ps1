#Requires -Version 5.1
# lib-tb710fu.ps1 — shared helpers for the TB710FU v3 Windows flash scripts.
# Dot-sourced by check_env.ps1 / flash_single.ps1 / flash_dual.ps1 / verify.ps1.

function Say([string]$Text)  { Write-Host "`n== $Text" -ForegroundColor Cyan }
function Warn([string]$Text) { Write-Host "!! $Text" -ForegroundColor Yellow }
function Fail([string]$Text) { Write-Host "`n!! $Text" -ForegroundColor Red; exit 1 }

# Native commands (fastboot/zstd) write progress and getvar replies to stderr.
# PowerShell 5.1 turns redirected native stderr into a terminating error when
# $ErrorActionPreference is Stop, so every native call goes through this helper.
function Invoke-Native {
    param([string]$Exe, [string[]]$Arguments)
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = & $Exe @Arguments 2>&1 | Out-String
        return [pscustomobject]@{ Output = $text; Code = $LASTEXITCODE }
    } finally {
        $ErrorActionPreference = $previous
    }
}

function Get-PackageRoot { Split-Path -Parent $PSScriptRoot }

function Test-PackageFiles {
    param([string]$Root)
    $required = @(
        'checksums.txt',
        'images\rootfs\arch-nbd.img.zst',
        'images\single\boot_install_single.img',
        'images\dual\boot_install_dual.img',
        'tools\zstd.exe',
        'tools\nbdserver.exe'
    )
    foreach ($rel in $required) {
        if (-not (Test-Path -LiteralPath (Join-Path $Root $rel))) {
            Fail "missing $rel - extract the WHOLE package to a local disk (not a network share, not FAT32)"
        }
    }
}

function Test-Checksums {
    param([string]$Root)
    $sums = Join-Path $Root 'checksums.txt'
    $bad = @()
    foreach ($line in Get-Content -LiteralPath $sums) {
        if ($line -notmatch '^\s*([0-9a-fA-F]{64})\s+\*?(.+?)\s*$') { continue }
        $want = $Matches[1].ToLowerInvariant()
        $rel = $Matches[2] -replace '/', '\'
        $path = Join-Path $Root $rel
        if (-not (Test-Path -LiteralPath $path)) { $bad += "$rel (missing)"; continue }
        $got = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($got -ne $want) { $bad += "$rel ($got != $want)" }
    }
    if ($bad.Count -gt 0) { Fail ("checksums.txt mismatch:`n  " + ($bad -join "`n  ")) }
    Write-Host 'all hashes match'
}

function Get-FastbootExe {
    param([string]$Root)
    $fb = Join-Path $Root 'tools\fastboot.exe'
    if (Test-Path -LiteralPath $fb) { return $fb }
    $cmd = Get-Command fastboot.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    Fail 'fastboot.exe not found: the package tools\ is incomplete and fastboot is not on PATH'
}

function Get-FastbootVar {
    param([string]$Fastboot, [string]$Name)
    $out = (Invoke-Native $Fastboot @('getvar', $Name)).Output
    if ($out -match "$([regex]::Escape($Name))`:\s*(\S+)") { return $Matches[1] }
    return ''
}

function Get-FastbootPartitionSize {
    # returns '' when the partition does not exist (getvar answers FAILED)
    param([string]$Fastboot, [string]$Name)
    $out = (Invoke-Native $Fastboot @('getvar', "partition-size:$Name")).Output
    if ($out -match '(?i)FAILED|not found|unknown|error') { return '' }
    if ($out -match "partition-size:$([regex]::Escape($Name))`:\s*(0x[0-9a-fA-F]+|\d+)") { return $Matches[1] }
    return ''
}

function Get-DeviceState {
    param([string]$Fastboot)
    $devices = (Invoke-Native $Fastboot @('devices')).Output
    $st = [pscustomobject]@{
        Online = ($devices -match '\S+\s+fastboot')
        Product = ''; Unlocked = ''; Slot = ''; ArchSize = ''; UdSize = ''
    }
    if (-not $st.Online) { return $st }
    $st.Product   = Get-FastbootVar $Fastboot 'product'
    $st.Unlocked  = Get-FastbootVar $Fastboot 'unlocked'
    $st.Slot      = Get-FastbootVar $Fastboot 'current-slot'
    $st.ArchSize  = Get-FastbootPartitionSize $Fastboot 'arch'
    $st.UdSize    = Get-FastbootPartitionSize $Fastboot 'userdata'
    return $st
}

function Assert-DeviceIsTabletReady {
    param([string]$Fastboot)
    $st = Get-DeviceState $Fastboot
    if (-not $st.Online) {
        Fail @'
No fastboot device found.
  1. Power the tablet off, then hold Power + Volume Down until the bootloader
     screen appears, and connect a DATA-capable USB-C cable.
  2. If Windows does not recognise it, install the Google USB driver
     (see drivers\README.md).
  3. Check with: tools\fastboot.exe devices
'@
    }
    Write-Host "product=$($st.Product) unlocked=$($st.Unlocked) slot=$($st.Slot)"
    if ($st.Product -notmatch 'TB710FU|tb710fu|sm8650|SM8650|topaz_') {
        Fail "this does not look like a TB710FU (product=$($st.Product)); refusing"
    }
    if ($st.Unlocked -ne 'yes') { Fail 'the bootloader is not unlocked; unlocking is a precondition of this package' }
    if ($st.Slot -ne 'a') {
        Fail "current slot is '$($st.Slot)'; run `"tools\fastboot.exe set_active a`" first (metadata only), then rerun"
    }
    return $st
}

function Assert-PartitionState {
    # The installer boot image boots an on-disk 'arch' partition in preference
    # to the NBD installer, and the dual installer refuses while 'arch' exists.
    # A device that already ran this ROM must be prepared first with
    # tb-prepare-reinstall.sh (renames arch -> userdata, restores the Android
    # type GUID; metadata-only, contents untouched until reformat).
    param($st, [string]$Mode)
    if ($st.ArchSize -and -not $st.UdSize) {
        Fail @"
This tablet already runs this ROM: the previous installer renamed Android's
'userdata' partition into 'arch' ($($st.ArchSize)). Flashing now would boot the
OLD system instead of the installer, and the dual installer refuses while an
'arch' partition exists.

Prepare the device first, from the RUNNING tablet (console or SSH):
    sudo CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh
(it only renames the GPT entry and keeps a GPT backup). Then power off, enter
the bootloader (power + volume down) and run this script again.
See docs\reinstall.md.
"@
    }
    if ($st.ArchSize -and $st.UdSize) {
        Fail 'both arch and userdata partitions exist - unexpected layout; see docs\risks.md before doing anything else'
    }
    if (-not $st.ArchSize -and -not $st.UdSize) {
        Fail 'neither a userdata nor an arch partition found - this is not a stock GPT TB710FU; refusing'
    }
    Write-Host "partition state: userdata=$($st.UdSize) arch=$(if ($st.ArchSize) { $st.ArchSize } else { 'none (stock layout, first install)' })"
}

function Test-DiskFree {
    param([string]$Path, [double]$NeedGB)
    $driveRoot = [System.IO.Path]::GetPathRoot($Path)
    try {
        $free = (Get-PSDrive -Name $driveRoot.TrimEnd(':\')).Free
        if ($free -and $free -lt ($NeedGB * 1GB)) {
            Fail ("only {0:N1} GiB free on {1}; the unpacked NBD image needs about $NeedGB GiB under work\" -f ($free / 1GB), $driveRoot)
        }
        Write-Host ("disk: {0} free {1:N1} GiB" -f $driveRoot, ($free / 1GB))
    } catch {
        Warn "could not measure free disk space on $driveRoot - check manually (>= $NeedGB GiB needed)"
    }
}

function Add-FirewallRule {
    $ruleName = 'TB710FU NBD 10809'
    try {
        $existing = Get-NetFirewallRule -DisplayName $ruleName -ErrorAction SilentlyContinue
        if (-not $existing) {
            New-NetFirewallRule -DisplayName $ruleName -Direction Inbound -Action Allow `
                -Protocol TCP -LocalPort 10809 -RemoteAddress 172.16.42.0/24 -Profile Any | Out-Null
            Write-Host 'firewall: allowed TCP 10809 from 172.16.42.0/24'
        }
    } catch {
        Warn "could not add the firewall rule: $($_.Exception.Message) - allow TCP 10809 from 172.16.42.0/24 manually"
    }
}

function Get-UsbAddress {
    Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
        Where-Object { $_.IPAddress -like '172.16.42.*' }
}

function Wait-UsbAddress {
    $addr = $null
    for ($i = 0; $i -lt 60; $i++) {
        $addr = Get-UsbAddress
        if ($addr) { break }
        Start-Sleep -Seconds 2
    }
    if (-not $addr) {
        Write-Host 'no DHCP address yet; trying the USB network adapters directly'
        $candidates = Get-NetAdapter -ErrorAction SilentlyContinue |
            Where-Object {
                $_.Status -eq 'Up' -and
                $_.InterfaceDescription -match 'RNDIS|NCM|USB Ethernet|Remote NDIS|CDC'
            }
        foreach ($adapter in $candidates) {
            try {
                Enable-NetAdapter -InputObject $adapter -Confirm:$false -ErrorAction SilentlyContinue
                New-NetIPAddress -InterfaceIndex $adapter.ifIndex -IPAddress 172.16.42.2 `
                    -PrefixLength 24 -ErrorAction SilentlyContinue | Out-Null
            } catch { }
        }
        for ($i = 0; $i -lt 15; $i++) {
            $addr = Get-UsbAddress
            if ($addr) { break }
            Start-Sleep -Seconds 2
        }
    }
    if ($addr) {
        $addr | ForEach-Object { Write-Host ("USB link: {0}/{1} on {2}" -f $_.IPAddress, $_.PrefixLength, $_.InterfaceAlias) }
    } else {
        Warn 'this PC still has no 172.16.42.x address.'
        Write-Host 'If the installer does not connect, open Network Connections, find the new'
        Write-Host 'USB/RNDIS adapter and set 172.16.42.2/24 on it manually.'
    }
}

function Start-NbdServer {
    param([string]$Root, [string]$Image)
    $tools = Join-Path $Root 'tools'
    $work  = Join-Path $Root 'work'
    $nbdLog = Join-Path $work 'nbd.log'
    $nbdErr = Join-Path $work 'nbd.err'
    Get-Process nbdserver -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Remove-Item -LiteralPath $nbdLog, $nbdErr -Force -ErrorAction SilentlyContinue
    $nbd = Start-Process -FilePath (Join-Path $tools 'nbdserver.exe') `
        -ArgumentList "--image `"$Image`" --port 10809" `
        -RedirectStandardOutput $nbdLog -RedirectStandardError $nbdErr `
        -PassThru -WindowStyle Hidden
    Start-Sleep -Seconds 2
    if ($nbd.HasExited) {
        Get-Content -LiteralPath $nbdErr -ErrorAction SilentlyContinue | Write-Host
        Fail 'the NBD server exited immediately (see work\nbd.err)'
    }
    Write-Host "NBD server pid $($nbd.Id); log: $nbdLog"
    return $nbd
}

function Unpack-Rootfs {
    param([string]$Root)
    $rootfsZst = Join-Path $Root 'images\rootfs\arch-nbd.img.zst'
    $work = Join-Path $Root 'work'
    $image = Join-Path $work 'arch-nbd.img'
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    if ((-not (Test-Path -LiteralPath $image)) -or
        ((Get-Item -LiteralPath $rootfsZst).LastWriteTime -gt (Get-Item -LiteralPath $image).LastWriteTime)) {
        $tmp = "$image.tmp"
        Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue
        Write-Host "zstd: $rootfsZst -> $tmp (a few minutes)"
        $zstd = Join-Path $Root 'tools\zstd.exe'
        $r = Invoke-Native -Exe $zstd -Arguments @('-d', '-q', '-f', '--no-progress', $rootfsZst, '-o', $tmp)
        if ($r.Code -ne 0) { Fail "zstd failed (exit $($r.Code)): $($r.Output)" }
        Move-Item -LiteralPath $tmp -Destination $image -Force
    }
    Write-Host ("image: {0} ({1:N1} GiB)" -f $image, ((Get-Item -LiteralPath $image).Length / 1GB))
    return $image
}

function Wait-FastbootDevice {
    param([string]$Fastboot, [int]$Minutes)
    Start-Sleep -Seconds 20
    $deadline = (Get-Date).AddMinutes($Minutes)
    while ((Get-Date) -lt $deadline) {
        $out = (Invoke-Native $Fastboot @('devices')).Output
        if ($out -match '\S+\s+fastboot') { return $true }
        Start-Sleep -Seconds 5
    }
    return $false
}

function Confirm-Risk {
    param([string]$Text, [bool]$Skip)
    Write-Host $Text
    if (-not $Skip) {
        $answer = Read-Host "`nThis is irreversible. Type YES to continue"
        if ($answer -ne 'YES') { Fail 'aborted' }
    }
}

function Invoke-EnsureAdmin {
    # Firewall rules and the static fallback address need elevation; relaunch
    # the calling script elevated and exit this (unelevated) instance.
    param([string]$ScriptPath, [bool]$Yes)
    $isAdmin = ([Security.Principal.WindowsPrincipal] `
        [Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if ($isAdmin) { return $true }
    Write-Host 'Requesting administrator rights (needed for the USB network / firewall)...'
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$ScriptPath`"")
    if ($Yes) { $argList += '-Yes' }
    try {
        Start-Process -FilePath 'powershell.exe' -Verb RunAs -Wait -ArgumentList ($argList -join ' ')
    } catch {
        Fail 'Could not elevate. Right-click the .cmd launcher and choose "Run as administrator".'
    }
    exit
}
