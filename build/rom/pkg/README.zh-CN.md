# TB710FU Arch Linux 刷机包 v3.0(双系统 / 单系统)

适用于 **联想小新 Pad Pro GT(TB710FU,SM8650/骁龙 8 Gen 3)**。支持
**8 GB+128 GB / 8 GB+256 GB / 12 GB+256 GB / 12 GB+512 GB** 四种存储配置
(安装器按实机 `userdata` 大小现场分区,矩阵见 `docs/storage-matrix.md`)。
**Bootloader 必须已解锁**(`fastboot getvar unlocked` = `yes`),不是这个型号不要刷。

系统内容:Arch Linux ARM + GNOME 51(刷新率磁贴、电源键长按菜单、自动亮度、
旋转动画、安卓窗口控制、安卓式电源键语义=短按熄屏锁屏)+ droidloom(Android 容器,
全新空 cell)+ Firefox + Steam(仅 ARM64 客户端与运行库,**不含游戏与账号**)+
Shelly + Nautilus + GNOME Console + APK 安装器,以及 lazarus/dart/meson 等开发包。

**已彻底排除(本体+数据+桌面条目+启动项)**:LocalSend、QQ(linuxqq)、ZCode、
荒野乱斗(Android cell 内的 `com.tencent.tmgp.supercell.brawlstars`)。
验证方法见下方"验证"一节与 `docs/acceptance-checklist.md`。

**隐私**:镜像不含任何个人数据 —— Steam 账号态/token/userdata/config/截图/日志、
Firefox profile/书签/密码/cookies、QQ/ZCode 配置、Wi-Fi 密码、蓝牙配对、SSH
host key、machine-id、droidloom Android cell 数据全部清除;清理发生在构建阶段,
首启即干净。

> **Windows 用户**:先看 `docs/WINDOWS-FLASH-GUIDE.zh-CN.md`。

---

## 下载哪个包

| 你的电脑 | 下载 | 内容 |
| --- | --- | --- |
| Windows 10/11 x64(PS 5.1+) | `tb710fu-arch-rom-v3.0-windows.zip` | 固件 + `scripts\*.ps1`(自动提权)+ 内置 fastboot/zstd/nbdserver |
| Linux / WSL2 | `tb710fu-arch-rom-v3.0-linux.tar.zst` | 固件 + `flash.sh` + Python NBD 服务 |

两个包的固件(rootfs、两个安装 boot)**字节相同**,只是各带本平台的工具。**只下载一个**。

Windows 包 **5.34 GiB**,Linux 包 **5.20 GiB**;两者的 SHA256 见发布目录旁的
`<archive>.sha256`(README 允许使用者自行加笔记,故不在 checksums.txt 内,
也不把哈希写进 README 本身)。rootfs `arch-nbd.img.zst` 展开为 26 GiB 磁盘镜像。

---

## 0. 刷机机制(为什么没有"卡刷")

这台机器 ABL **禁用 `fastboot boot`**、无第三方 recovery,首次安装链路是:

1. 电脑 `fastboot flash boot_a` 写入**安装专用** boot;
2. 平板重启后 initramfs 建 USB 网卡(NCM/RNDIS,172.16.42.1/24),经 **NBD** 从电脑(TCP 10809)读 rootfs;
3. 安装器在平板上分区 → `mkfs.ext4` → `rsync` → 写最终 `boot_a`(带 sha256 回读校验)→ 通过 `misc` BCB 回 fastboot;
4. 电脑检测到 fastboot 后 `fastboot reboot` 进新系统。

全程只写 `boot_a`、`userdata`/`arch` 分区、`metadata` 头部(dual)与 `misc` BCB。
`super`、`boot_b`、`vbmeta*`、`dtbo`、`init_boot`、`vendor_boot` 与全部重要分区
(`persist/modemst1/modemst2/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore/cdt/ddr`)
**零写入**。

---

## 1. 两种形态

| | 双系统(dual) | 单系统(single) |
| --- | --- | --- |
| Android / ZUXOS | 保留(super 原样) | 不保留 |
| 分区 | 缩 `userdata`(Android ≥40 GiB),尾部建 `arch`(≥32 GiB) | `userdata` 改名 `arch`,扩展到磁盘可用末尾 |
| Android 数据 | **出厂首启**(userdata/metadata 头部清零;实机数据不可恢复,见 risks) | 全部清除 |
| 首次启动 | 8 s kShim 菜单(音量键选、电源键确认),默认 Arch | 无菜单直进 Arch |
| 切换方式 | 每次开机进菜单选 ZUXOS / Arch;装好后可用 `tbboot` 改默认项 | — |
| 数据隔离 | Android 只见 userdata/super;Arch 只见 `arch`;互不挂载 | — |

## 2. 刷机前提(必须逐条确认)

- 机型 = TB710FU;`fastboot getvar product` 应为 `topaz_prc_wifi`(或含 TB710FU/sm8650);
- **电量 ≥ 50%**;`unlocked = yes`;`current-slot = a`;
- 双系统请先备份 Android 侧要留的数据 —— 刷机后 Android 是出厂态,且**旧 userdata 镜像不可回刷**(QTEE 防回滚,PIN 会永久失效);
- 刷机前做过 EDL 全分区备份(至少 `boot_a`、`super`、GPT);没有备份不要动手,见 `docs/risks.md`;
- Windows:能传数据的 USB-C 线、本地磁盘 ≥ 40 GiB 空闲、管理员权限、Google USB 驱动(`drivers/README.md`)。

## 3. 刷机步骤(Windows)

```
解压到本地磁盘(NTFS/exFAT;Win10 报错用 7-Zip)
平板关机 → 按住 电源+音量下 进 bootloader → 插 USB
scripts\check_env.cmd          # 环境+校验和+设备识别,只读
scripts\flash_single.cmd       # 或 flash_dual.cmd(输入 YES 二次确认)
安装期间不要拔线;平板屏幕有进度;日志 work\nbd.log
```

Linux/WSL2:`./flash.sh dual|single`(依赖 `fastboot`、`python3`、`zstd`)。

## 4. 重装 / 单↔双互换

设备上已有 `arch` 分区时(即已经刷过本包),安装 boot 会先启动旧系统、dual 安装器会拒绝。
先在**运行中的平板**上执行:

```sh
sudo CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh
```

它只把 GPT 条目 `arch` 改回 `userdata`(恢复 Android 类型 GUID,先备份 GPT,文件系统内容不动)。
然后关机进 bootloader,再正常跑 `flash_single` / `flash_dual`。详见 `docs/reinstall.md`。

## 5. 首次启动

- 默认账号 `alarm` / 密码 `tb710fu`(root 同)。第一件事:`passwd` 和 `sudo passwd root`。
- SSH 默认关闭;需要时先改密码再 `sudo systemctl enable --now sshd`。
- Wi-Fi 自己连(镜像不预置任何网络配置);Firefox/Steam 首启为全新状态(无账号)。
- droidloom 首启初始化 Android cell(几分钟),**不带任何预装应用**;APK 安装器可自己装。
- 电源键:短按 = 熄屏+锁屏;长按 ≥1 s = 重启/关机菜单;空闲 5 分钟熄屏锁屏,不自动挂起(s2idle 可用,设置 → 电源可改;`tb-no-suspend` 备用拦截默认关闭)。
- 合盖 = 背光灭+锁屏(不会误锁 Wi-Fi/蓝牙);自动亮度在 设置 → 电源。
- 128 GB 机型 dual 下 Arch ≈ 59 GiB(见矩阵)。

## 6. 验证(排除项与隐私)

平板上跑(构建时已烘进镜像):

```sh
tb-verify-clean.sh    # 必须输出 VERIFY-CLEAN: PASS
```

它断言:`localsend-bin/linuxqq/zcode` 不在 pacman 库;`/opt/{localsend,QQ,ZCode}`、
`/usr/bin/zcode`、三个 `.desktop`、荒野乱斗启动条目、`~/.zcode`、`~/.config/QQ`、
LocalSend 数据目录不存在;Steam `userdata/config/ssfn*/loginvdf/appcache/logs/screenshots`
不存在且 `steamapps` 为空;Firefox 无 profile 残留;Wi-Fi 连接、蓝牙配对、
SSH host key、machine-id、dconf 用户库为空;`/etc/hosts` 无 Steamcommunity302 劫持块;
droidloom cell 数据为空;保留项(Firefox/Steam 客户端/Shelly/droidloom/GNOME)在位。

电脑侧:`scripts\verify.ps1`(包完整性+设备状态,可 `-TabletSsh <ip>` 远程跑上面的断言)。
完整验收矩阵与日志模板见 `docs/acceptance-checklist.md`。

## 7. 回滚与救砖

- **启动层可回滚**:用自己 EDL 备份里的原厂 `boot_a.img`:`fastboot flash boot_a stock_boot_a.img && fastboot reboot`。
- **数据层不可回滚**:被改写的 userdata/arch 无法恢复旧 Android 数据;禁止回刷旧 userdata dump。
- **救砖(9008/EDL)**:`docs/rescue-edl.md`(firehose loader + bkerler/edl,或厂商工具)。
- 安装器把改分区前的 GPT 备份写在新系统 `/root/gpt-sda-before-*.gpt`,回滚指引见 `rollback/README.md`。

## 8. 已知限制

1. 无第三方 recovery/卡刷;首次安装只走 fastboot + USB-NBD。
2. A/B `slot-retry-count:a`:系统内有 `tb-slot-successful` 续命;若每次重启进 fastboot:`fastboot set_active a && fastboot reboot`。
3. Steam 只带 ARM64 客户端与运行库,**不带游戏**;x86_64 游戏需自行安装 FEX 与下载游戏。
4. 镜像含从本机 `super` 提取的 Lenovo/Qualcomm 固件,分发前自行确认版权(见 CREDITS.md)。
5. 不要 `pacman -Syu`(`IgnorePkg` 已挡发行版内核,但整系统升级仍可能覆盖自编组件)。
6. 8 GB 内存机型跑 GNOME+Firefox+droidloom 较紧(登录后自动释放后台);12 GB 无此问题。8 GB 机型在本套 v3 镜像上未做长时稳定性验证,首次使用者请自担并反馈。
7. 刷改过 GPT 的机器后不要跑官方 OTA/官方线刷(会重写 GPT 毁掉 Arch)。
8. 指纹、摄像头、蜂窝/GPS 无 Linux 驱动;内屏 120 Hz。

## 9. 校验

```
Windows: scripts 里自动逐项校验 checksums.txt,任何一项不匹配即退出
Linux:   sha256sum -c checksums.txt
```

`checksums.txt` 覆盖包内全部文件(README 除外,方便你自己加笔记)。
