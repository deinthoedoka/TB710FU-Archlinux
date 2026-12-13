# 联想小新 Pad Pro GT (TB710FU) Arch Linux + GNOME 纯 Fastboot 刷机包

- **构建日期**：2026-11-27
- **适用机型**：Lenovo Xiaoxin Pad Pro GT（TB710FU / SM8650，128G / 256G / 512G 均自适应）
- **刷入方式**：纯 **Fastboot** 刷入（**严禁且完全不使用 NBD**，无需虚拟网卡或防火墙配置）
- **刷机脚本**：Windows 10/11 专用（PowerShell + `.bat` 入口，内置 Android Platform-Tools `fastboot.exe` 37.0.1，支持唯一设备校验与 `logs\` 日志落盘）
- **系统状态**：全新无个人数据，首次开机自动进入 GNOME 欢迎与配置界面（`gnome-initial-setup`），由新用户自行设置语言、输入法、Wi-Fi、时区与账户密码

---

## 一、2026-11-27 版本核心更新与修复

### 引导方式：原生 U-Boot（**不使用 kShimC**）

`boot_a` 写入的是 **U-Boot** 引导程序（`u-boot.bin`，ARM64 EFI，已 AVB `SHA256_RSA4096` 签名），
其启动链路与平板实机当前运行系统完全一致：

```
boot_a (U-Boot)
  ├─ part number scsi N userdata        # 在 UFS 上找名为 userdata 的分区
  ├─ ext4load  /EFI/BOOT/BOOTAA64.EFI   # = systemd-boot（随 systemd 包提供）
  └─ systemd-boot → /loader/entries/arch.conf
          linux      /boot/Image
          devicetree /boot/sm8650-lenovo-tb710fu.dtb
```

因此内核与 DTB **放在 rootfs 的 `/boot` 下**，由 systemd-boot 加载；`boot_a` 里不再包含任何
kShimC / DualBootKernelPatcher / PackedKernel 容器，`arch.conf` 里也**已删除 `tb710fu.nbd`** 参数
（该参数是旧 kShim+NBD 安装器专用，U-Boot 走本地 ext4，不需要也不应该携带）。

### 其余更新

1. **精简内核（随 rootfs 的 `/boot/Image` 交付）**：
   - 基于 2026-11-27 实机验收通过的精简内核 `7.2.6-tb710fu #10`（`Image` 43 MB → 23 MB，模块 101 MB → 14 MB ZSTD 压缩），内嵌 initramfs 仅探测 `userdata`（内核阶段启动约 `0.43s`）；
   - 包含最新 `mhi.ko` 唤醒加速、背光唤醒优化、带线充电毛刺修复及最新 `sm8650-lenovo-tb710fu.dtb`。
2. **后台服务内存优化（A+B 档，常驻净省约 380 MB）**：
   - 系统级屏蔽 `bolt.service`，停用 `systemd-networkd`、`systemd-homed`；
   - 将 `gvfs-afc/gphoto2/goa-volume-monitor`、`evolution-*`、`gsd-PrintNotifications/Sharing/Smartcard/Wwan` 屏蔽规则写入 `/etc/systemd/user/`（所有 OOBE 新用户自动继承）；
   - `tb-dp-mirror` + `dexhid` 改为 DP 外接屏热插拔按需拉起（动态识别主用户）；`tb-torch` 改为 D-Bus 按需激活（60s 空闲退出，`torch@tb710fu` 扩展已迁至系统目录）；`tb-face-daemon` 改为 socket 按需激活（45s 空闲退出）。
3. **MTP 全面升级（MTP-only + USB3 SuperSpeed + 锁屏自动锁定）**：
   - 彻底移除导致 Windows 45 秒反复断连的 `ncm.usb0` 与 `tb-usb-ncm-watch`；
   - `umtprd v1.10.2-tb710fu2` + `tb-usb-mgr` + GNOME 快捷开关 `tb-usb-toggle@tb710fu`，首次创建用户后自动绑定新用户目录。
4. **三大历史问题根治**：
   - **Firefox 无法打开（`Your firefox profile cannot be loaded`）**：预置干净的 `/etc/skel/{.config,.cache,.local}`、`tb-sync-als` 改用 `runuser` 以用户身份读 dconf、`tb-wire-primary-user` 首启自动校准主目录 XDG 权限，并已通过镜像内全新用户无头启动冒烟测试；
   - **输入法系统级持久化（方案 B）**：写入 `/etc/environment.d/99-ibus.conf`、`/etc/dconf/db/local.d/99-tb-input`（`xkb:us` + `ibus:rime`）及干净的 `/etc/skel/.config/ibus/rime/`（简体朙月拼音默认配置，无任何个人词库）；
   - **`geoclue` 90 秒启动超时（方案 A+B）**：启用 `avahi-daemon` 并配置 `geoclue.service.d/10-avahi.conf` 依赖顺序。

---

## 二、系统包含与排除清单

### 已保留的核心内容
- **GNOME 51 桌面与默认程序**：GNOME Shell、GDM、文件管理器、终端、设置、相机（`snapshot`）、文本编辑器、照片、文档查看器、视频、计算器、系统监视器、IBus + Rime 输入法等
- **指定保留工具与扩展**：`Firefox`（零个人数据）、`Shelly`、`btop`、`vim`、`Dexhid`、相机（`snapshot`）、投屏扩展（`tb-dp-cast@tb710fu`）、手电筒（`torch@tb710fu`）、自动亮度开关（`tb-als-toggle@tb710fu`）、USB 模式开关（`tb-usb-toggle@tb710fu`）、人脸解锁（已清模板）、边缘防误触、旋转动画、Dash-to-Dock 等

### 已彻底移除的软件与数据
- **已移除本体、配置及残留**：`WPS Office`、`ZCode`、`Clash Verge`、`GOverlay`（含 MangoHud / Lazarus / FPC）、`Steam`、`LocalSend`、`Watt Toolkit (Steam++)`、`QQ`、`微信 (WeChat)`、`Steamcommunity 302`
- **已清空全部个人数据**：原 `alarm` 账户与 `/home`、Firefox profile/书签/历史/Cookie/密码/缓存、Wi-Fi 密码、蓝牙配对、SSH 密钥与主机密钥、人脸录入模板、ALS 学习档案、系统日志、coredump、`/etc/machine-id`

---

## 三、刷机前置条件、分区方案与风险说明

1. **Bootloader 解锁**：设备必须已解锁 Bootloader（`fastboot getvar unlocked` 为 `yes`），未解锁会被脚本直接拦截。
2. **备份提醒**：刷入 `userdata` 会**彻底清空**平板原有全部用户数据，请务必提前备份。
3. **A/B 槽位与分区边界**：
   - TB710FU 为 A/B 动态分区架构（`super` 为 Android 动态分区容器，本系统**不触碰 `super`**）；
   - 本刷机包仅写入 `boot_a`（A 槽 U-Boot 引导程序）、`misc`（清零 BCB 标志）、`userdata`（ext4 根文件系统），并将活动槽位切至 `a`；
   - **绝对红线（绝不擦写）**：`super`、`persist`、`modemst1/2`、`fsg`、`fsc`、`devinfo`、`frp`、`keystore`、`ssd`、`boot_b`、`vbmeta*`、`dtbo*`、`vendor_boot*`、`init_boot*`。

---

## 四、Windows 10/11 刷机步骤

1. 将整个刷机包完整解压到本地 NTFS 硬盘目录（例如 `D:\tb710fu-arch-fastboot\`，切勿在压缩包内直接双击，也不要放在网络共享路径）。
2. 平板电量 **>= 40%**，彻底关机后长按 **电源键 + 音量减键** 进入 Fastboot / Bootloader 界面，使用支持数据传输的 USB-C 线直连电脑主板 USB 口（并拔掉电脑上其他处于 Fastboot 模式的设备）。
3. （可选）双击 **`check_env.bat`** 检测唯一设备连接、BL 状态与 `userdata` 容量；双击 **`verify_files.bat`** 单独校验 SHA256。
4. 双击 **`flash.bat`**，脚本会自动完成：
   - 必需文件与 `checksums.txt` SHA256 校验；
   - 唯一 Fastboot 设备检查、机型与 `userdata` 分区检查；
   - 输入大写 **`YES`** 二次确认；
   - 按序执行 `set_active a` → `flash misc` → `flash boot_a` → `flash userdata`（任一步骤失败立即中止）→ `fastboot reboot`；
   - 完整过程自动记录至 `logs\flash-YYYYMMDD-HHMMSS.log`。
5. 首次开机约 30~60 秒完成 `tb-growfs` 自动扩容，随后进入 GNOME 欢迎界面自行创建账户与密码即可。
