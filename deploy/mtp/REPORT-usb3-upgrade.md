# TB710FU MTP 档位 1~3 全面升级记录（2026-11-27）

基于 GitHub 调研结论，保留 `Viveris/uMTP-Responder` 路线（主线 Linux FunctionFS 上唯一同时支持 USB3、≥4 GiB、且零重依赖的实现），吸收 AOSP `MtpDescriptors` / `UBports` 锁屏保护思路，一次性落地档位 1、2、3 并同步镜像仓库。

---

## 一、档位 1：核心性能与兼容升级

1. **`umtprd` 升级至 `v1.10.2-tb710fu2`**（上游 `8f20c6f` + `tb710fu-v1.10.2-usb3-msos.patch`，平板本地 `make -j6` 零 warning，sha256 `3c731a26f250a9ce...`）：
   - 开启 `CONFIG_USB_SS_SUPPORT`（USB 3.0 SuperSpeed 描述符）
   - 照抄 AOSP：Bulk SS companion `bMaxBurst = 6`，Int SS companion `wBytesPerInterval = 28`
   - `FUNCTIONFS_ENABLE` 时调用 `ioctl(FUNCTIONFS_ENDPOINT_DESC)` 动态读取协商包长（USB2=512 / USB3=1024），通吃 USB2/USB3 且无多余 ZLP
   - 完整实现 MS OS 1.0 Extended Compat ID (`FUNCTIONFS_HAS_MS_OS_DESC` + `CompatibleID="MTP"`)
   - 保留早上全部 4 处稳定性补丁（`ep_handles=-1`、`usb_device<0` 守卫、`select` EINTR/EBADF/timeout、`read` EINTR/EAGAIN）
   - 新增 `.d/*.conf` drop-in 配置支持（v1.10.2 上游特性）
2. **USB3 + MS OS 1.0 Gadget 配置（`/usr/local/sbin/tb-mtp-gadget`）**：
   - `bcdUSB = 0x0320`、`bDeviceClass/SubClass/Protocol = 0x00`
   - `os_desc/use = 1`、`b_vendor_code = 0x1`、`qw_sign = MSFT100`、`os_desc/c.1 -> configs/c.1`
3. **缓冲区调优（`/etc/umtprd/umtprd.conf` & `custom_buildconf.h`）**：
   - USB TX/RX 缓冲：8 KiB → **128 KiB** (`0x20000`)
   - 读文件缓存：1 MiB → **4 MiB** (`0x400000`)

---

## 二、档位 2：安全与日常体验

1. **精简暴露目录（`/etc/umtprd/umtprd.conf`）**：
   - 不再裸奔整个 `/home/alarm`（原 57,438 个文件，99.7% 是 `.cache/.local/.ssh/.steam/.xwechat` 等隐藏目录）
   - 改为仅暴露 7 个用户目录：`下载`、`文档`、`图片`、`视频`、`音乐`、`桌面`、`项目`（合计 ~149 个文件），且 `show_hidden_files 0x0`
   - 支持 `/etc/umtprd/umtprd.conf.d/*.conf` 随时扩展
2. **锁屏自动加/解锁 MTP（`/usr/local/sbin/tb-usb-mgr` + `tb-usb-mgr.service`）**：
   - 所有 storage 启用 `rw,locked,uid=1000,gid=1000`
   - `tb-usb-mgr` 监听 `org.freedesktop.login1` 的 `seat0` 会话 `LockedHint` / `Lock` / `Unlock` 信号，锁屏瞬间自动发 `umtprd -cmd:lock`，解锁瞬间发 `umtprd -cmd:unlock`（`umtprd` 重启后亦自动同步）
3. **休眠/唤醒 UDC 钩子升级（`/usr/lib/systemd/system-sleep/tb-usb-suspend-role`）**：
   - 清理残留旧 NCM (`usb0`/`172.16.42.1`) 代码
   - 挂起前 (`pre`) 无论是否 `configured` 一律解绑 UDC（保护充电握手 + 避免 `FUNCTIONFS_SUSPEND` 导致唤醒后 MTP 僵死）
   - 唤醒后 (`post+5s`) 检查非 `charge` 模式、`tb-mtp` 活跃、且 `ffs.mtp/ready == 1` 再重绑

---

## 三、档位 3：GNOME 快捷设置 USB 模式开关

1. **System D-Bus 接口 `org.tb710fu.UsbMode`**（由 `tb-usb-mgr` 托管，策略 `/etc/dbus-1/system.d/org.tb710fu.UsbMode.conf` 允许 `alarm` / `wheel` 免密调用）：
   - `GetStatus() -> (mode, state, speed, locked)`
   - `SetMode("mtp" | "charge") -> (ok, message)`，持久化写入 `/var/lib/tb-usb-mode/mode`
   - `StatusChanged` 信号实时推送
2. **GNOME 51.1 快捷开关扩展 `tb-usb-toggle@tb710fu`**：
   - 源码在 `deploy/usb-toggle/`，已安装到平板 `/usr/share/gnome-shell/extensions/tb-usb-toggle@tb710fu/` 并加入 `alarm` 的 `enabled-extensions`
   - 副标题实时显示：`仅充电` / `MTP 待连接` / `已锁定` / `USB3 10G` / `USB3 5G` / `USB2`
   - 注：GNOME Wayland 下新安装到系统目录的扩展会在下次注销重登/重启后出现在快捷设置面板中

---

## 四、验收与回滚

- **验收**：
  - `umtprd` = `v1.10.2-tb710fu2`，`bcdUSB = 0x0320`，`os_desc/use = 1 (MSFT100)`，`ffs.mtp/ready = 1`
  - `tb-mtp` / `tb-usb-mtp` / `tb-usb-mgr` 全部 `active / enabled`
  - 以 `alarm` 用户实测 `SetMode("charge")` → UDC 清空、`tb-mtp` 干净 `inactive`；`SetMode("mtp")` → UDC 重绑、`ffs_ready=1`、自动 `applied -cmd:unlock`
  - GNOME 扩展 mock 运行时测试全绿
- **镜像同步**：全部二进制、配置、脚本、D-Bus 策略、休眠钩子、GNOME 扩展及 `install_payload.sh`（加入 `tb-usb-mgr`）均已同步至 `distro-arch/tb710fu-archlinux/build/rootfs/`
- **备份**：平板 `/var/backups/tb710fu-mtp-upgrade-20261127/`（保留升级前全部原文件）
