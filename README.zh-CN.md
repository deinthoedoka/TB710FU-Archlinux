<p align="right"><a href="README.md">English</a> · <b>简体中文</b></p>

# 联想小新 Pad Pro GT（TB710FU）Arch Linux ARM 移植

面向日常使用的联想小新 Pad Pro GT（TB710FU / 骁龙 8 Gen 3 / SM8650）**Arch Linux ARM + GNOME 51** 移植项目：采用 **原生 ARM64 UEFI U-Boot → systemd-boot** 引导与 **纯 Fastboot** 刷入（不再使用 kShimC 与 NBD）。

**适用范围**：已解锁 Bootloader 的 TB710FU（小新 Pad Pro GT，SM8650，128G / 256G / 512G 均自适应）。请勿刷到其他机型。

> **v2.0 架构说明**：现行主线已从早期（v1.0–v1.4）的 KDE Plasma 6 + kShimC + NBD 切换至 **GNOME 51 + 原生 UEFI U-Boot + 纯 Fastboot + 精简内核 `7.2.6-tb710fu`**。旧目录（`build/rom/`、`deploy/plasma/`、`deploy/droidloom/` 等）仍保留在仓库中以便历史对照。

---

## 硬件支持状态

| 部件 | 状态 | 说明 |
| --- | --- | --- |
| 内屏 3200×2000 | ✅ | 双 DSI + DSC @ **120 Hz**，Display P3 色域切换，唤醒背光优化与黑屏自愈 |
| 触摸 / 主动手写笔 | ✅ | NT36532 触控 + 联想手写笔（压感/倾斜/侧键）+ 双击亮屏/熄屏 |
| 原装 Pogo 键盘 | ✅ | 原生 3 触点 `lenovo_keyboard.ko`，DT 已并入板级 DTS（`deploy/pogo-pen/`） |
| GPU 与视频硬解 | ✅ | Adreno 750（支持 903 MHz OPP、Vulkan/OpenGL），iris VPU v4l2m2m + VA-API 硬解/硬编 |
| 外接 DP 投屏 | ✅ | USB-C DP Alt-Mode 投屏/镜像与休眠重连修复（`deploy/dp-cast/`）+ 虚拟触控板键鼠（`deploy/dexhid/`） |
| 扬声器与双麦克风 | ✅ | 四扬声器（AW882xx + TDM + ADSP 竞态修复）+ **内置双麦克风**（`wcd939x` `swr2 1` 修复，`deploy/mic/`） |
| 摄像头与闪光灯 | ✅ | 后置（`gc13a2` + `gt9772b` 对焦 + `gc02m1`）与前置（`ov13b10`）走 libcamera/PipeWire + 后置闪光灯手电筒（`deploy/torch/`） |
| 人脸解锁与 PAM | ✅ | 前置摄像头 GNOME 锁屏人脸解锁 + 可选 sudo/polkit PAM 认证（按需拉起，`deploy/face-unlock/`） |
| Wi-Fi 7 与蓝牙 | ✅ | WCN7850（`ath12k` + `mhi` 唤醒加速）+ 蓝牙开关状态记忆（`deploy/bt-state/`） |
| USB3 MTP 存储 | ✅ | 纯 MTP + USB 3.0 SuperSpeed（`umtprd v1.10.2` + MS OS 1.0 + 锁屏自动锁定 + 快捷开关，移除旧 NCM） |
| 传感器与陀螺仪 | ✅ | ADSP 环境光（自动亮度 + GDM 同步 + 快捷开关）、加速度计（防误转阈值/动画）、**陀螺仪**按需 D-Bus 服务（`deploy/gyro/`） |
| 皮套霍尔传感器 | ✅ | GPIO66 唤醒：合盖息屏锁屏挂起，开盖亮屏唤醒（`deploy/cover-suspend/`） |
| 充电、RTC 与休眠 | ✅ | PMIC 电流符号修复、USB-C/eUSB2/UCSI 充电毛刺修复、**RTC SDAM offset**（冷启动不归零 1970）、s2idle 快速唤醒 |
| 系统在线更新（OTA） | ✅ | 原生集成 **设置 → 系统 → 系统更新**，复用隔离 `pacman` 对接 `deinthoedoka/tb710fu-update`（`deploy/system-updater/`） |
| 指纹 | ❌ | 无 Linux 驱动 |
| 144 Hz 刷新率 | ⚠️ | 默认稳定跑 120 Hz；144 Hz 调研与补丁保留在 `deploy/panel-144hz/`、`deploy/dpu-highrefresh/` |
| 蜂窝网络 / GPS | ❌ | 本机型无 modem |

---

## 核心特性（v2.0）

### 引导与精简内核（`build/uboot/`、`build/kernel/`、`build/rom-fastboot/`）

- **原生 UEFI U-Boot**：`boot_a` 仅写入 AVB `SHA256_RSA4096` 签名的 `u-boot.bin`（~1.5 MiB），开机自动扫描 `userdata`（ext4）并引导 `/EFI/BOOT/BOOTAA64.EFI`（`systemd-boot`）→ `/loader/entries/arch.conf` → `/boot/Image` 与 `/boot/sm8650-lenovo-tb710fu.dtb`。开机按住 **音量减** 可进 U-Boot 维护菜单（USB ACM 串口、Fastboot、EDL 9008）。
- **精简内核（`7.2.6-tb710fu #10`）**：`Image` 从 43 MB 精简至 23 MB，模块从 101 MB 精简至 14 MB（ZSTD）；内嵌 `initramfs` 直探 `userdata`（内核阶段 ~0.43 s）。
- **完整板级 DTS 与驱动修复**：涵盖 RTC SDAM、前后摄像头与 `tb_flash_overlay` 闪光灯、原装 Pogo 键盘与主动笔、GPU 903 MHz OPP、DP 外接屏休眠重连、`mhi` 唤醒加速、USB-C/eUSB2/UCSI/WCD939x 充电修复、以及 2026-11-29 打通的双麦克风 `swr2 1` DTS 补丁。
- **纯 Fastboot 刷机**：提供 Windows（`.bat` + PowerShell）与 Linux（`flash.sh`）脚本，只写 `misc`、`boot_a`、`userdata`，绝不触碰 `super` 与底层红线分区。

### GNOME 51 平板桌面生态（`deploy/`）

- **桌面布局与交互**：左侧 Dock + 桌面图标（`ubuntu-desktop`、`add-to-desktop`、`ding-touch-menu`、`app-grid`）、安卓式全面屏触摸手势（`touch-gestures`）、双手握持边缘防误触（`edge-guard`）、顶栏托盘图标（`tray`）、原生音量键方向与右侧竖向音量条（`volume`）、系统「关于」页硬件名称修复（`hw-info`）。
- **快捷设置与原生设置页**：
  - 快捷设置开关：自动亮度（`als-toggle`）、USB 模式 MTP/仅充电（`usb-toggle`）、手电筒（`torch`）、外接投屏（`dp-cast`）。
  - GNOME 设置原生子页：系统更新（`system-updater`）、人脸解锁与 PAM（`face-unlock`）、边缘防误触（`edge-guard`）、双击亮屏/熄屏（`gesture-wake`）。
- **屏幕键盘与输入法**：OSK 编辑工具条（`osk-toolbar`）、IBus 候选栏（`osk-candidates`）、Rime / 九宫格 T9 屏幕键盘（`osk-rime`）、fcitx5/IBus 共存启动（`wowtype`）。
- **性能、内存与稳定性**：`tb-updaterd`、`tb-face-daemon`、`tb-torch`、`tb-gyro`、`tb-dp-mirror`/`dexhid` 全部按需激活以压低常驻内存；触摸 CPU/GPU 抬频与三档电源策略（`power-tuning`、`sched`）；开机/会话/唤醒加速（`boot-speed`、`session-speed`、`resume-speed`、`backlight-dpms`、`initramfs-init`）；`libgvc` 空指针与 `mutter` 触控崩溃修复（`libgvc-patch`、`mutter-touch-fix`、`display-heal`）。

---

## 仓库结构

```text
build/
  uboot/          原生 ARM64 UEFI U-Boot 补丁、板级 DTS/env、配置片段与 AVB 打包脚本
  kernel/         2026-11-29 最新板级 DTS/dtsi、精简内核配置与内核驱动覆盖源码
  patches/        SM8650/TB710FU 基础与 VA-API iris 内核补丁（0001–0006）
  rom-fastboot/   纯 Fastboot 刷机包打包、OOBE 脱敏清理、校验与 Windows/Linux 刷机脚本
  rootfs/         基础根文件系统载荷（音频、Wi-Fi、USB3 MTP + tb-usb-mgr、GNOME 快捷扩展）
  initramfs/      极简 userdata 直探 initramfs 脚本
  rom/            历史 kShimC + NBD 打包脚本（v1.x 归档参考）
deploy/           按功能拆分的设备侧修复、GNOME 51 扩展、守护进程与树外驱动源码
apps/             可选桌面与应用说明（Steam / FEX / QQ / 微信）
packages/         历史参考 pacman 清单（v1.x）
docs/             安装、硬件、特性、已知问题与排错文档（v1.x 基线）
release/          固件注入与镜像打包脚本
third_party/      hexagonrpc 源码与传感器配置
```

各模块详见 [deploy/README.md](deploy/README.md)，U-Boot 构建见 [build/uboot/README.md](build/uboot/README.md)，精简内核与 DTS 见 [build/kernel/README.md](build/kernel/README.md)。

---

## 快速开始

1. **前置准备**：解锁 TB710FU Bootloader，并用 EDL 留存离线全分区备份。
2. **构建 U-Boot（`boot_a`）**：按 [build/uboot/README.md](build/uboot/README.md) 编译并用本机原厂 `boot_a.img` 作为 AVB 头模板打包。
3. **构建精简内核与 DTB**：按 [build/kernel/README.md](build/kernel/README.md) 构建 `/boot/Image`、模块与 `/boot/sm8650-lenovo-tb710fu.dtb`。
4. **纯 Fastboot 刷入**：使用 `build/rom-fastboot/linux/flash.sh`（Linux）或 `build/rom-fastboot/windows/flash.bat`（Windows），步骤详见 [build/rom-fastboot/windows/README.zh-CN.md](build/rom-fastboot/windows/README.zh-CN.md)。
5. **增量更新与模块部署**：可按需通过 SSH 部署 `deploy/` 下对应模块，或在平板 **设置 → 系统 → 系统更新** 中拉取 `deinthoedoka/tb710fu-update` 源的增量更新。

---

## 仓库里不包含的内容

为保证仓库干净与合规，以下内容**未**提交入库：

- SSH 私钥、Wi-Fi 密码、GitHub/账号 Token 与个人用户数据
- 设备序列号、`socinfo/`、EDL 全分区备份、`super.img`
- 厂商固件与传感器注册表（请使用 `build/collect_firmware.sh` 从你自己的设备提取）
- 大体积预编译产物、完整刷机包 `.img`/`.7z`、已编译 `.ko`/`.so`/ELF 二进制、ONNX 模型（下载见 `deploy/face-unlock/README.md`）与超大 Rime 词库
- 闭源应用二进制（Steam / QQ / 微信 / WPS）及已回滚/废弃实验目录

---

## 致谢与许可

上游致谢见 [CREDITS.md](CREDITS.md)。本仓库脚本与文档采用 MIT 许可（[LICENSE](LICENSE)）；内核与 U-Boot 补丁/驱动源码遵循 GPL-2.0；上游组件遵循各自原许可。

## 免责声明

刷机存在风险，本项目不提供任何担保。**绝不**擦写 `persist`、`modemst*`、`fsg`、`fsc`、`devinfo`、`frp`、`keystore`、`ssd`、`secdata`、`uefivarstore`、`cdt`、`ddr`，也不要回滚旧的 Android 原始 `userdata` 镜像（QTEE 防回滚会导致 Android PIN 永久失效）。
