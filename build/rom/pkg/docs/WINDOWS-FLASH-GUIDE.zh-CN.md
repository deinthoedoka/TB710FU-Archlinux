# Windows 刷机教程(TB710FU Arch ROM v3.0)

面向 **Windows 10 / 11 x64(内置 PowerShell 5.1+)**。两条路径:一键脚本(推荐)与手动。
全程不可逆点都有 YES 二次确认;动手前读 `risks.md`。

## 准备

1. **解压整包到本地磁盘**(NTFS/exFAT;不要网络共享/UNC,不要 FAT32 —— 单文件 >4 GiB)。
   Win11 资源管理器可直接解压;Win10 报错装免费 7-Zip。
2. 磁盘空闲 **≥ 40 GiB**(`work\arch-nbd.img` 展开约 31 GiB,装完可删 `work\`)。
3. **平板电量 ≥ 50%**;Android 侧要留的数据先备份走(dual 会恢复出厂);
   有 EDL 全分区备份(至少原厂 `boot_a`、`super`、GPT)。
4. 数据线 USB-C(很多充电线没有数据芯)。
5. 驱动:`drivers\README.md`(Google USB Driver;设备管理器出现
   `Android Bootloader Interface` 即正常)。

## 一键路径

1. 平板关机 → 按住 **电源 + 音量下** 直到 bootloader 画面 → 插 USB。
2. 双击 `scripts\check_env.cmd`(或命令行跑 `scripts\check_env.ps1`)。
   它会:检查 Windows/PS 版本 → 包完整性(SHA256)→ 磁盘空间 →
   `fastboot devices` + `getvar product/unlocked/current-slot` + 分区状态。
   全绿才继续;任何 FAIL 按提示处理(驱动/电量/解锁/slot/重装先 prepare)。
3. 选形态并执行(会自行请求管理员权限——加防火墙规则、必要时配 172.16.42.2 静态地址):

   ```bat
   scripts\flash_single.cmd      :: 单系统:Android 数据全清
   :: 或
   scripts\flash_dual.cmd        :: 双系统:ZUXOS 出厂首启,与 Arch 共存
   ```

4. 阅读风险提示,输入 `YES`。脚本随后:校验 checksums → 解压 rootfs →
   起 NBD(TCP 10809)→ `fastboot flash boot_a boot_install_*.img` → 重启平板 →
   等 USB 网卡出现 → 平板端安装器自动分区/rsync/写最终 boot_a →
   回到 fastboot 后脚本 `fastboot reboot` 进新系统。
5. **安装期间不要拔线**(屏幕有进度,几分钟到十几分钟)。
   45 分钟没回 fastboot:看平板屏幕 + `work\nbd.log`,按 `risks.md` 处理,别直接拔。
6. 完成后:`scripts\verify.cmd`(包完整性复核 + 设备状态;平板联网后可
   `scripts\verify.ps1 -TabletSsh <ip>`)。平板端跑 `tb-verify-clean.sh` 出 PASS。

## 手动路径(排障时)

```bat
set FB=scripts\..\tools\fastboot.exe   :: 或你自己的 fastboot
%FB% devices
%FB% getvar product     :: topaz_prc_wifi
%FB% getvar unlocked    :: yes
%FB% getvar current-slot:: a
tools\zstd.exe -d images\rootfs\arch-nbd.img.zst -o work\arch-nbd.img
tools\nbdserver.exe --image work\arch-nbd.img --port 10809   :: 另开窗口
%FB% flash boot_a images\single\boot_install_single.img      :: 或 dual 版
%FB% reboot
:: 平板装完后回到 fastboot:
%FB% reboot
```

## 常见问题

- **`fastboot devices` 空**:装 Google USB 驱动;换线/换口;确认按键组合进了 bootloader。
- **本机没有 172.16.42.x 地址**:网络连接器里找到新 RNDIS/NCM 网卡,手动 IPv4 `172.16.42.2/24`。
- **防火墙**:脚本自动加 `TB710FU NBD 10809` 入站规则;公司机禁止改防火墙时手动放行。
- **SmartScreen/杀软**:`nbdserver.exe` 未签名,选"仍要运行";校验由 checksums.txt 保证。
- **设备已有 arch 分区(刷过本包)**:脚本会拒绝 —— 先在平板跑
  `sudo CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh`(见 `reinstall.md`)。
- **装完重启又进 fastboot**:`misc` 里一次性 BCB 正常表现是进一次;反复进则
  `%FB% set_active a` + reboot,并参考 README §8.2。
