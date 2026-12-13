#Requires -Version 5.1
# lib-fastboot.ps1 - Windows 10/11 公共辅助函数（纯 fastboot 刷入，严禁 NBD）

[Console]::InputEncoding  = [System.Text.UTF8Encoding]::new($false)
[Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
$OutputEncoding           = [System.Text.UTF8Encoding]::new($false)

function Say([string]$Text)  { Write-Host "`n== $Text" -ForegroundColor Cyan }
function Ok([string]$Text)   { Write-Host "   [OK] $Text" -ForegroundColor Green }
function Warn([string]$Text) { Write-Host "   [!!] $Text" -ForegroundColor Yellow }
function Fail([string]$Text) { Write-Host "`n[错误] $Text" -ForegroundColor Red; exit 1 }

function Get-PackageRoot {
    Split-Path -Parent $PSScriptRoot
}

# 捕获输出版（用于 getvar / devices 等短命令）
function Invoke-FastbootCapture {
    param([string]$Fastboot, [string[]]$Arguments)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = & $Fastboot @Arguments 2>&1 | Out-String
        return [pscustomobject]@{ Output = $text; Code = $LASTEXITCODE }
    } finally {
        $ErrorActionPreference = $prev
    }
}

# 实时输出版（用于 flash 大镜像，让用户实时看到分片进度）
function Invoke-FastbootLive {
    param([string]$Fastboot, [string[]]$Arguments)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $Fastboot @Arguments
        return $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
}

function Get-FastbootExe {
    param([string]$Root)
    $bundled = Join-Path $Root 'tools\fastboot.exe'
    if (Test-Path -LiteralPath $bundled) { return $bundled }
    $cmd = Get-Command fastboot.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    Fail '未找到 tools\fastboot.exe，请确保已完整解压整个刷机包。'
}

function Test-PackageFiles {
    param([string]$Root)
    $required = @(
        'checksums.txt',
        'images\boot_a.img',
        'images\misc_zero.img',
        'images\rootfs.img',
        'tools\fastboot.exe',
        'tools\AdbWinApi.dll',
        'tools\AdbWinUsbApi.dll'
    )
    foreach ($rel in $required) {
        $p = Join-Path $Root $rel
        if (-not (Test-Path -LiteralPath $p)) {
            Fail "缺少文件：$rel —— 请将完整刷机包解压到本地磁盘（NTFS 分区，不要在压缩包内直接双击运行）。"
        }
    }
    Ok '刷机包必需文件齐全'
}

function Test-Checksums {
    param([string]$Root)
    $sums = Join-Path $Root 'checksums.txt'
    $bad = @()
    $lines = Get-Content -LiteralPath $sums -Encoding UTF8
    foreach ($line in $lines) {
        if ($line -notmatch '^\s*([0-9a-fA-F]{64})\s+\*?(.+?)\s*$') { continue }
        $want = $Matches[1].ToLowerInvariant()
        $rel  = $Matches[2] -replace '/', '\'
        $path = Join-Path $Root $rel
        if (-not (Test-Path -LiteralPath $path)) {
            $bad += "$rel (文件缺失)"
            continue
        }
        Write-Host "   校验 $rel ..." -NoNewline
        $got = (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()
        if ($got -ne $want) {
            Write-Host ' 失败' -ForegroundColor Red
            $bad += "$rel (预期 $want, 实际 $got)"
        } else {
            Write-Host ' 通过' -ForegroundColor Green
        }
    }
    if ($bad.Count -gt 0) {
        Fail ("SHA256 校验未通过：`n  " + ($bad -join "`n  "))
    }
    Ok '所有镜像与工具 SHA256 校验通过'
}

function Get-FastbootVar {
    param([string]$Fastboot, [string]$Serial, [string]$Name)
    $argsList = if ($Serial) { @('-s', $Serial, 'getvar', $Name) } else { @('getvar', $Name) }
    $r = Invoke-FastbootCapture $Fastboot $argsList
    if ($r.Output -match '(?i)FAILED|not found|unknown variable') { return '' }
    if ($r.Output -match "$([regex]::Escape($Name))`:\s*(\S+)") { return $Matches[1] }
    return ''
}

function Convert-HexOrDecToUInt64 {
    param([string]$Val)
    if ([string]::IsNullOrWhiteSpace($Val)) { return [uint64]0 }
    if ($Val -match '^0[xX]([0-9a-fA-F]+)$') {
        return [Convert]::ToUInt64($Matches[1], 16)
    }
    if ($Val -match '^\d+$') {
        return [uint64]$Val
    }
    return [uint64]0
}

function Get-DeviceInfo {
    param([string]$Fastboot)
    $dev = Invoke-FastbootCapture $Fastboot @('devices')
    $serials = @()
    foreach ($line in ($dev.Output -split "`r?`n")) {
        if ($line -match '^\s*(\S+)\s+fastboot\b') {
            $serials += $Matches[1]
        }
    }
    $online = ($serials.Count -eq 1)
    $serial = if ($online) { $serials[0] } else { '' }
    $info = [pscustomobject]@{
        Online        = $online
        DeviceCount   = $serials.Count
        AllSerials    = $serials
        Serial        = $serial
        Product       = ''
        Unlocked      = ''
        Slot          = ''
        UserdataSize  = [uint64]0
        ArchSize      = [uint64]0
        MaxDownload   = ''
    }
    if (-not $online) { return $info }
    $info.Product      = Get-FastbootVar $Fastboot $serial 'product'
    $info.Unlocked     = Get-FastbootVar $Fastboot $serial 'unlocked'
    $info.Slot         = Get-FastbootVar $Fastboot $serial 'current-slot'
    $info.MaxDownload  = Get-FastbootVar $Fastboot $serial 'max-download-size'
    $info.UserdataSize = Convert-HexOrDecToUInt64 (Get-FastbootVar $Fastboot $serial 'partition-size:userdata')
    $info.ArchSize     = Convert-HexOrDecToUInt64 (Get-FastbootVar $Fastboot $serial 'partition-size:arch')
    return $info
}

function Assert-TabletReady {
    param([string]$Fastboot)
    $info = Get-DeviceInfo $Fastboot
    if ($info.DeviceCount -gt 1) {
        Fail ("检测到多个处于 Fastboot 模式的设备（共 $($info.DeviceCount) 台：$($info.AllSerials -join ', ')）。`n为防止误刷其他设备，请拔掉多余设备，仅保留待刷机的 TB710FU 后重试。")
    }
    if (-not $info.Online) {
        Fail @'
未检测到处于 Fastboot 模式的设备。
请确认：
  1. 平板完全关机后，长按【电源键 + 音量减键】进入 Fastboot / Bootloader 界面；
  2. 使用支持数据传输的 USB-C 数据线直连电脑主板 USB 口（避免劣质线或扩展坞）；
  3. 若设备管理器中出现黄色感叹号，请安装 Google USB Driver 或通过 Windows 更新安装可选驱动；
  4. 可运行 check_env.bat 再次检测。
'@
    }

    $udGiB = [math]::Round($info.UserdataSize / 1GB, 1)
    Write-Host "   设备序列号 : $($info.Serial)（唯一设备校验通过）"
    Write-Host "   机型代号   : $($info.Product)"
    Write-Host "   BL 解锁状态: $($info.Unlocked)"
    Write-Host "   当前槽位   : $($info.Slot)"
    Write-Host "   userdata   : ${udGiB} GiB"

    if ($info.Product -and ($info.Product -notmatch 'TB710FU|tb710fu|sm8650|SM8650|topaz_|pineapple|kalama')) {
        Warn "检测到的机型代号为 '$($info.Product)'，请务必确认该设备确实为联想小新 Pad Pro GT (TB710FU)！"
    }

    if ($info.Unlocked -ne 'yes') {
        Fail "Bootloader 未解锁（unlocked=$($info.Unlocked)），请先解锁 BL 后再刷入。"
    }

    if ($info.UserdataSize -eq 0) {
        if ($info.ArchSize -gt 0) {
            Fail @'
未找到名为 userdata 的分区，但检测到旧版重命名后的 arch 分区。
本刷机包采用纯 fastboot 刷入 userdata 分区，需要先将 GPT 分区表中的 arch 分区恢复为 userdata 名称（或刷回原厂 GPT 表），再运行本脚本。
'@
        }
        Fail '未能读取到 userdata 分区大小，已中止以防误刷。'
    }

    $minBytes = [uint64]16GB
    if ($info.UserdataSize -lt $minBytes) {
        Fail "userdata 分区容量过小（${udGiB} GiB < 16 GiB），无法容纳完整系统镜像，已中止。"
    }

    Ok '设备状态与分区检查通过'
    return $info
}
