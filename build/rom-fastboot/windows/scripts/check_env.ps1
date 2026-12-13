#Requires -Version 5.1
# check_env.ps1 - 刷机前只读环境检测（不会向平板写入任何数据）

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\lib-fastboot.ps1"

$Root = Get-PackageRoot

Say '检查刷机包文件'
Test-PackageFiles $Root

Say '检测 Fastboot 工具版本'
$Fastboot = Get-FastbootExe $Root
$ver = Invoke-FastbootCapture $Fastboot @('--version')
Write-Host $ver.Output.Trim()

Say '检测平板连接与分区状态（只读，不修改设备）'
$null = Assert-TabletReady $Fastboot

Write-Host "`n环境检测全部通过！现在可以运行根目录的 flash.bat 开始刷机。" -ForegroundColor Green
