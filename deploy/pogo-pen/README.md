# TB710FU 原装 Pogo 键盘 + 手写笔整合驱动包（方案 A）

针对联想小新 Pad Pro GT（TB710FU / SM8650）Arch Linux ARM `7.2.6-tb710fu` 内核，整合原装 3 触点 Pogo 键盘驱动与 NT36532 主动手写笔驱动，并把原运行时 DT overlay 彻底并入板级 DTS。

## 整合内容与改进

### 1. 原装 Pogo 键盘（`lenovo_keyboard.ko`）
- **上游基线**：基于本地 `tb710fu-pogo-keyboard-contribution` 与 `fakerUZI/tb710fu-repair-catalog` PR #38 正式版 `source/`（已内置 `vreg_l1b_1p8` 1.8V / `vreg_l8b_1p8` 3.296V 调压、`serial@a9c000` 自动定位、以及 `{0x7e,0x7e,0x7e,0x7e}` 唤醒探测）。
- **本机适配补丁**（`kernel/patches/0001-lenovo-keyboard-dynamic-dsi-dpms.patch`）：
  - 修复原代码硬编码 `/sys/class/drm/card1-DSI-1/dpms` 导致本机（`card0-DSI-1`）`KB_LCD_STATUS` 永不置位的问题，改为动态扫描 `card{0,1,2}-DSI-{1,0}/dpms` 并缓存命中路径。
  - 移除 `tb_pogo_overlay.o`，支持树外独立编译（`CONFIG_LENOVO_KEYBOARD ?= m`）。
- **彻底告别运行时 hack**：不再需要 `uartov.ko`、`rpmhmain.ko`、`voltset.ko`、开机 `gpio-keys` unbind/rebind 及外部唤醒脚本。

### 2. NT36532 手写笔（`nvt_36xxx.ko`）
- **上游基线**：本机现役 `7.2.6-tb710fu` `NT36XXX_SPI` 驱动（完整保留 gesture-wake / 双击亮屏逻辑）。
- **本机适配补丁**（`kernel/patches/0002-nt36xxx-pen-default-on-and-resolution.patch`）：
  - 在 `nvt_pen_input_config()` 内置 `input_abs_set_res(ABS_X/Y, 117)`（12.7" 16:10 屏 273.5×171mm → 117 units/mm），libinput 开箱即认，不再强依赖 hwdb。
  - 在 `nvt_parse_dt()` 检测到 `novatek,pen-support` 时默认初始化 `ts->pen_state = 1`，并修复 `Boot_Update_Firmware()` 刷完固件后硬编码 `nvt_support_pen_set(0)` 关笔的坑，改为 `nvt_support_pen_set(ts->pen_state)`（`/proc/support_pen` 仍可随时手动开关）。
  - 同时保留 `61-tb710fu-pen.hwdb` 与 `61-tb710fu-pen.rules` 作为用户态兜底。

### 3. 板级 DTS 合并（`dts/sm8650-lenovo-tb710fu-pogo-pen.dtsi`）
- 新增 `lenovo_kb` 节点（`plug-gpios`=gpio81、`uart-wake-gpios`=gpio137、`tx-en-gpios`=gpio100、`vreg_l1b_1p8-supply`/`vreg_l8b_1p8-supply`）。
- 在 `&qupv3_id_0` 新增 `uart7: serial@a9c000`（`qcom,geni-uart`，gpio62/63 `qup1_se7`）与 `hsuart7` alias。
- 禁用原 `gpio-keys/event-hall-sensor`（gpio81 为键盘插入检测而非合盖），**刻意不添加 `hall-lid-66`**，保留平板现有 `tb-cover-daemon` 对 `gpio66` 的独占所有权。
- `kb_hall_pins` 剔除 egpio `gpio200`，零 TLMM pinmux 告警。
- 显式声明 `&spi4/touchscreen@0 { novatek,pen-support; };`（补齐板级 `.dts` 源码此前遗漏的该属性，且保留全部 3 颗摄像头节点）。

## 目录结构

```
deploy/pogo-pen/
├── dts/
│   ├── sm8650-lenovo-tb710fu-pogo-pen.dtsi
│   ├── 0001-dts-tb710fu-add-pogo-keyboard-and-pen.patch
│   └── sm8650-lenovo-tb710fu.dtb
├── kernel/
│   ├── patches/
│   │   ├── 0001-lenovo-keyboard-dynamic-dsi-dpms.patch
│   │   └── 0002-nt36xxx-pen-default-on-and-resolution.patch
│   ├── source/{lenovo_keyboard,NT36XXX_SPI}/
│   └── modules/{lenovo_keyboard.ko,nvt_36xxx.ko}
├── rootfs/
│   ├── etc/modules-load.d/lenovo-keyboard.conf
│   └── usr/lib/udev/{hwdb.d/61-tb710fu-pen.hwdb,rules.d/61-tb710fu-pen.rules}
├── install.sh
├── rollback.sh
└── SHA256SUMS
```

## 编译与静态验证结果（2026-11-24）

- `lenovo_keyboard.ko`：`7.2.6-tb710fu SMP preempt mod_unload aarch64`，零 error / 零 warning。
- `nvt_36xxx.ko`：`7.2.6-tb710fu SMP preempt mod_unload aarch64`，依赖 `panel-nt36532-wqhd-dual-dsi-dsc`，零 error。
- `sm8650-lenovo-tb710fu.dtb`（141,781 B）：内核 `dtc` 零 error / 零告警通过；反编译核验 `lenovo,lenovo_keyboard`、`serial@a9c000`、`hsuart7`、`event-hall-sensor (disabled)`、`novatek,pen-support` 及三摄（`ov13b10`/`gc13a2`/`gc02m1`）全部到位。
- **未实测项**：因手头暂无原装键盘与手写笔，真机物理连接、按键/触控板事件、合盖协同与笔压感/悬停需待硬件到位后在平板验证。

## 部署与回滚（后续拿到硬件后在平板执行）

```bash
# 安装（自动备份原 DTB 与 nvt_36xxx.ko 至 /var/backups/tb710fu-pogo-pen/）
sudo ./install.sh && sudo reboot

# 验证
dmesg | grep -iE 'lenovo_kb|pogo|nvt.*pen'
ls /dev/ttyHS*
cat /proc/support_pen        # 预期为 1
libinput list-devices | grep -A 12 -E 'NVTCapacitivePen|Lenovo'

# 一键回滚
sudo ./rollback.sh && sudo reboot
```

> 备忘：TB710FU 的磁吸笔无线充硬件为独立 I2C 芯片 `cps,wls-charger-cps8601 @ 0x41`（共用 `vreg_l1b_1p8`），目前上游尚无 Linux 7.x 驱动，本包暂未包含无线充驱动。
