#Requires -Version 5.1
<#
  flash.ps1 - 联想小新 Pad Pro GT (TB710FU) Arch Linux + GNOME 纯 Fastboot 刷机脚本 (Windows 10/11)

  用法：
    .\scripts\flash.ps1                交互模式（校验镜像 + 风险确认 + 刷入 + 日志落盘）
    .\scripts\flash.ps1 -SkipVerify    跳过 SHA256 重复校验（仅在你刚校验过时使用）
    .\scripts\flash.ps1 -Yes           跳过交互确认（自动化场景）

  纯 Fastboot 刷入（完全不使用 NBD）：
    1. fastboot -s <serial> set_active a
    2. fastboot -s <serial> flash misc images\misc_zero.img
    3. fastboot -s <serial> flash boot_a images\boot_a.img
    4. fastboot -s <serial> flash userdata images\rootfs.img
    5. fastboot -s <serial> reboot
#>
[CmdletBinding()]
param(
    [switch]$SkipVerify,
    [switch]$Yes
)

$ErrorActionPreference = 'Stop'
$ProgressPreference    = 'SilentlyContinue'

. "$PSScriptRoot\lib-fastboot.ps1"

$Root = Get-PackageRoot
if ($Root.StartsWith('\\')) {
    Fail '请勿在网络共享路径下运行，请将刷机包完整复制到本地硬盘（NTFS）后再运行。'
}

# 创建带时间戳的刷机日志
$LogDir  = Join-Path $Root 'logs'
if (-not (Test-Path -LiteralPath $LogDir)) {
    New-Item -ItemType Directory -Path $LogDir -Force | Out-Null
}
$LogFile = Join-Path $LogDir ("flash-{0}.log" -f (Get-Date -Format 'yyyyMMdd-HHmmss'))
$TranscriptStarted = $false
try {
    Start-Transcript -Path $LogFile -Force | Out-Null
    $TranscriptStarted = $true
} catch {
    Warn "无法启动日志文件记录：$($_.Exception.Message)"
}

try {
    Write-Host '====================================================================' -ForegroundColor White
    Write-Host '  TB710FU (小新 Pad Pro GT) Arch Linux + GNOME 纯 Fastboot 刷机工具' -ForegroundColor White
    Write-Host '  版本: 2026-11-27 (精简内核 + 内存优化 + 全新 OOBE / Windows 10/11)' -ForegroundColor Gray
    Write-Host "  日志: $LogFile" -ForegroundColor Gray
    Write-Host '====================================================================' -ForegroundColor White

    Say '步骤 1/5：检查刷机包完整性'
    Test-PackageFiles $Root
    if (-not $SkipVerify) {
        Test-Checksums $Root
    } else {
        Warn '已按参数跳过 SHA256 校验（-SkipVerify）'
    }

    Say '步骤 2/5：检测 Fastboot 唯一设备与分区'
    $Fastboot = Get-FastbootExe $Root
    $info = Assert-TabletReady $Fastboot
    $Serial = $info.Serial

    Say '步骤 3/5：刷机前最后确认'
    Write-Host @'
即将执行纯 Fastboot 刷入，影响范围如下：
  [会写入]
    - boot_a   : 写入 U-Boot 引导程序（原生 EFI 引导，非 kShim；由 userdata 上的 /EFI/BOOT/BOOTAA64.EFI 启动系统）
    - misc     : 清零 BCB 启动标志，防止开机循环弹回 Fastboot
    - userdata : 写入全新 Arch Linux + GNOME 根文件系统（含精简内核 /boot/Image 与 DTB，将清空原有全部用户数据！）
  [绝不触碰]
    - persist / modemst1 / modemst2 / fsg / fsc / devinfo / frp / keystore / ssd
    - super / boot_b / vbmeta* / dtbo* / vendor_boot* / init_boot*

首次开机说明：
  - 系统会自动在线扩容 userdata 分区到平板全部可用空间（128G / 256G / 512G 均自适应）；
  - 随后自动进入 GNOME 欢迎与配置界面，由你自行设置语言、Wi-Fi、时区和账户密码；
  - 刷机过程中请保持电量 >= 40%，切勿拔掉 USB 数据线或强制关机！
'@ -ForegroundColor Yellow

    if (-not $Yes) {
        $ans = Read-Host '确认了解以上风险并开始刷入？请输入大写的 YES 后回车'
        if ($ans -cne 'YES') {
            Write-Host "`n已取消操作，设备未被修改。" -ForegroundColor Gray
            exit 0
        }
    }

    $bootImg = Join-Path $Root 'images\boot_a.img'
    $miscImg = Join-Path $Root 'images\misc_zero.img'
    $rootImg = Join-Path $Root 'images\rootfs.img'

    Say '步骤 4/5：开始通过 Fastboot 写入分区（请勿断开数据线）'

    Write-Host "`n[1/4] 切换活动槽位到 A (set_active a)..." -ForegroundColor Cyan
    $rc = Invoke-FastbootLive $Fastboot @('-s', $Serial, 'set_active', 'a')
    if ($rc -ne 0) { Fail "fastboot set_active a 失败（退出码 $rc）" }

    Write-Host "`n[2/4] 清空 misc BCB 启动标志 (flash misc)..." -ForegroundColor Cyan
    $rc = Invoke-FastbootLive $Fastboot @('-s', $Serial, 'flash', 'misc', $miscImg)
    if ($rc -ne 0) { Fail "fastboot flash misc 失败（退出码 $rc）" }

    Write-Host "`n[3/4] 刷入 boot_a 引导镜像 (flash boot_a)..." -ForegroundColor Cyan
    $rc = Invoke-FastbootLive $Fastboot @('-s', $Serial, 'flash', 'boot_a', $bootImg)
    if ($rc -ne 0) { Fail "fastboot flash boot_a 失败（退出码 $rc）" }

    Write-Host "`n[4/4] 刷入 userdata 系统镜像（约 6.7 GiB，自动分片发送，通常耗时 2~4 分钟）..." -ForegroundColor Cyan
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $rc = Invoke-FastbootLive $Fastboot @('-s', $Serial, 'flash', 'userdata', $rootImg)
    $sw.Stop()
    if ($rc -ne 0) { Fail "fastboot flash userdata 失败（退出码 $rc）。请保持在 Fastboot 界面，换一根 USB 线或接口后重新运行本脚本。" }
    Ok ("userdata 刷入完成，耗时 {0:mm\:ss}" -f $sw.Elapsed)

    Say '步骤 5/5：重启进入全新系统'
    $rc = Invoke-FastbootLive $Fastboot @('-s', $Serial, 'reboot')
    if ($rc -ne 0) { Warn "fastboot reboot 返回退出码 $rc，若平板未自动重启请长按电源键重启。" }

    Write-Host "`n====================================================================" -ForegroundColor Green
    Write-Host '  刷机全部完成！平板正在启动进入全新的 Arch Linux + GNOME 系统。' -ForegroundColor Green
    Write-Host '  首次开机约需 30~60 秒（自动扩容根分区并初始化配置），' -ForegroundColor White
    Write-Host '  随后会显示欢迎界面，按屏幕指引设置语言、Wi-Fi 和账户密码即可使用。' -ForegroundColor White
    Write-Host "  本次刷机日志已保存：$LogFile" -ForegroundColor Gray
    Write-Host '====================================================================' -ForegroundColor Green
} finally {
    if ($TranscriptStarted) {
        try { Stop-Transcript | Out-Null } catch {}
    }
}
