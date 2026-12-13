#Requires -Version 5.1
# verify_files.ps1 - 单独校验刷机包内所有文件的 SHA256 哈希

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\lib-fastboot.ps1"

$Root = Get-PackageRoot
Say '校验刷机包文件完整性 (SHA256)'
Test-PackageFiles $Root
Test-Checksums $Root
Write-Host "`n全部文件完整无损。" -ForegroundColor Green
