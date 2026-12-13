# 面板刷新率（deploy/panel-144hz）

这块屏硬件支持 144Hz，我们的固件原本只跑 120Hz。本包把**面板侧**的 144（以及 90）
配置完整补齐，并给出诊断开关；**当前默认仍是 120Hz**，因为 144/90 在我们的链路上会出现
像素级花屏（见 §4 的实验矩阵，结论：面板进入 `b2=0x80` 高刷族后画面必坏，原因未定）。

面板驱动是模块：**不刷机、不改内核、不改 cmdline**。

## 1. 为什么原来只有 120Hz

### 1.1 vendor 固件里 144/90 是明确支持的（真值来源）

stock Android 的 dtbo 里，这块屏的真实节点是
`qcom,mdss_dsi_nt36532_wqhd_dual_dsi_dsc_vid`（解包副本：
`work/camera/dtbo-extract/ovl/04.dts`，搜节点名即可定位）：

```
qcom,dsi-supported-dfps-list = <0x78 0x90 0x5a 0x3c 0x1e>;   /* 120 144 90 60 30 */
qcom,mdss-dsi-panel-framerate = <0x78>;                        /* 默认 120 */
qcom,mdss-dsi-fps-to-144hz-command = ... ff 10 fb 01 b2 80 b3 00
qcom,mdss-dsi-fps-to-120hz-command = ... ff 10 fb 01 b2 91 b3 40
qcom,mdss-dsi-dispparam-pen-144hz-power-on-command = ... b2 80 b3 00 11 29
qcom,mdss-dsi-panel-clockrate = <0x47686d10>;                  /* = 1198026000 */
```

`0x47686d10 = 1198026000` 正好是 vendor 120Hz 的 DSI 位时钟（30bpp / DSC 8bpp / 10bpc），
144Hz 需要 `× 1.2 = 1437631200`。

### 1.2 我们的驱动只暴露了一个模式

`drivers/gpu/drm/panel/panel-nt36532-wqhd-dual-dsi-dsc.c`（改之前）只有一个
`3200x2000@120`，初始化序列结尾写死 `b2 = 0x91, b3 = 0x40`。

### 1.3 144 需要同时改三件事

1. DRM 模式（clock = htotal × vtotal × 144）；
2. 面板寄存器 `b2/b3`（144 = `0x80/0x00`，90 = `0x80/0x80`）；
3. DSI 时钟按模式自动缩放（主线负责），144/8bpc 时 VCO 1.359 GHz、144/10bpc 时 1.4376 GHz。

另外 vendor 的 144/90 上电序列比 120 多了四个寄存器写入（在 page 0x24 之后、page 0x10
之前再写一遍 page 0xF0 的 `FA=05, 76=16`），本包也复刻了（开关 `extra=`）。

## 2. 改了什么

`src/panel-nt36532-wqhd-dual-dsi-dsc.c`（完整源）+ `panel-144hz.patch`（对 r25 版本的 diff）：

- 模式表：144 / 120 / 90 三个速率（porch 不变，只按速率算 clock）；
- `nt36532_rates[]`：每个速率的 `b2/b3`，与模式表同序；
- 模块参数 `fps`（默认 120）、`regs`、`extra`、`late`、`bpc`；
- `get_modes()` 只返回选中的那一个模式（不做运行时切模式：`drm_panel_funcs.prepare()`
  拿不到 mode，切模式会面板/主机速率不一致——`deploy/refresh-mode` 记的“切模式花屏”就是这个）；
- 初始化序列按 `b2 = 0x80` 判断是否属于 vendor 高刷族，决定是否写额外 page 0xF0 块。

编译（与运行内核同一棵树）：

```sh
cd work/rtc-fix/build/linux-7.2.6
PATH=/tmp/fakebin:$PATH make ARCH=arm64 LLVM=1 KBUILD_MODPOST_WARN=1 -j16 \
    drivers/gpu/drm/panel/panel-nt36532-wqhd-dual-dsi-dsc.ko
```

`/tmp/fakebin/bc` 是复刻 `kernel/time/timeconst.bc` 的 Python 垫片（宿主机没有 bc）；
`KBUILD_MODPOST_WARN=1` 是因为单模块 modpost 会把 `drm_dsc_pps_payload_pack`
（由 `drm_display_helper.ko` 导出）报成 undefined。

## 3. 装 / 验证 / 回退

```sh
./install.sh              # root，平板上；幂等；旧模块备份到
                          # /var/backups/tb710fu-panel-144hz/<ts>/
reboot                    # 面板驱动只在 probe 时初始化
```

验证（120Hz 基准）：

```sh
modetest -M msm -c | grep -A2 DSI-1     # #0 3200x2000 120.00 ... 955708
grep -E 'dsi0vco_clk' /sys/kernel/debug/clk/clk_summary   # 1132530175
```

回退：把 `/etc/modprobe.d/tb-panel-144hz.conf` 改回 `fps=120` 重启即可；彻底回退 r25
原模块用备份路径。

## 4. 144Hz 现状与实验矩阵（2026-11-18）

**144 能完整建立起来**：KMS 有 `144.00` 模式、DSI VCO 1.4376 GHz、byte clock 179.7 MHz、
DPU 仍跑 514 MHz（`deploy/dpu-highrefresh` 放开了上游的模式过滤），但**画面是色块/斜纹/马赛克**。

逐项排除（每个都是实机重启验证，`fps`/`regs`/`bpc`/`extra`/`late` 都是本包的参数）：

| # | 主机模式 | 面板寄存器 | 其他 | 画面 |
| --- | --- | --- | --- | --- |
| 1 | 120 | 91/40 | 基准（bpc=8） | **干净** |
| 2 | 144 | 80/00 | bpc=8 | 花屏 |
| 3 | 144 | 80/00 | bpc=8，无额外 page 0xF0 块 | 花屏 |
| 4 | 120 | 80/00 | 仅换寄存器 | 花屏 |
| 5 | 144 | 91/40 | 仅换主机速率 | 花屏（面板/主机速率不匹配） |
| 6 | 144 | 80/00 | bpc=10 + DSI RGB101010（**vendor 完全一致**，VCO 1.4376GHz） | 花屏（形态变化） |
| 7 | 144 | 80/00 | #6 + PHY 时序不再用 120 硬编码常量、按 bitrate 实算 | 花屏 |
| 8 | 90 | 80/80 | bpc=10（vendor 90 配置） | 花屏 |
| 9 | 144 | 80/00 | #6 + 显示打开后才写 b2/b3（vendor fps-to 顺序） | 花屏 |

结论：

- 主机侧一切能调的（模式、时钟、DSC 位深、链路格式、PHY 时序、写入时机、DPU 闸门）
  都对 vendor 了，仍然花屏；
- **90Hz 也花屏**，而 90Hz 时 DPU 负载只有 56%、链路时钟只有 898 MHz——所以不是速率、
  不是吞吐、不是模拟余量；
- 唯一稳定的相关量是 **面板 `b2 = 0x80` 这一族寄存器值**：只要面板进这一族（90/144），
  画面必坏；`b2 = 0x91`（120）在任何主机速率下若匹配则干净。

也就是说，vendor 的 90/144 路径里**还有我们没拿到的面板命令/条件**（vendor 是运行期
用 `fps-to-*` 切换，且 `dispparam-pen-*` 命名暗示与笔模式有关），单靠 DT 里这几条
`b2/b3` 无法复现。

### 4.1 解包 vendor_dlkm 后补上的两块（2026-11-18 晚）

`vendor_dlkm_a.img` 其实是标准 ext4（之前误判为私有封装），`msm_drm.ko` 带完整符号表，
把 vendor 的 `qcom,mdss-dsi-on-command` 按 QCOM 的 7 字节命令头解析出 **95 条命令**、
`pen-144hz-power-on` **99 条**，逐条 diff 后确认：144 与 120 的差异**只有**
「多一遍 page 0xF0 `fa 05 / 76 16`」和 `b2/b3` —— 命令模型已经完全复刻，DT 里没有别的。

但我们的驱动比 vendor **少发两条**（在 `90 03` DSC enable 之后，参考树里被注释掉了）：

```
39 01 00 00 00 00 11 91 ab a8 00 14 d2 00 00 00 02 2b 00 0b 05 7a 03 68
39 01 00 00 00 00 03 92 10 e0
```

同代 TB323FU（NT36523+DSC）是发的，`0x14` 正好等于我们的 slice height，属于面板侧
DSC 配置块。本包新增两个开关：

| 参数 | 默认 | 说明 |
| --- | --- | --- |
| `dscregs=1` | **1** | 发 vendor 的 `0x91`/`0x92`（=0 回到老行为，便于 A/B） |
| `dscver=12` | 11 | PPS 里声明 DSC 1.2（vendor `qcom,mdss-dsc-version = <0x12>`） |

另外两条代码级结论（详见报告 §8）：

- **vendor 的 90/144 不可能走 dfps**：`dsi_display_dfps_calc_front_porch` 算 120→144 得
  `vfp = -426` 直接返回 -22，所以 144 只能整段重上电 —— 与 DT 只有一个 timing 节点吻合。
- **PHY 时序彻底排除**：vendor 的 v5.2 PHY ops 指向 `dsi_phy_hw_timing_val_v5_0()`，
  它要求数组恰好 14 项并**原样**写进寄存器；也就是说 vendor 在 90/120/144 上用的是
  同一组常量、不按位率重算。我们 90Hz 那轮用的正是这套常量，照样花屏。


## 5. 风险与回退

- 144/90 花屏是**纯视觉**问题：系统、触摸、SSH 都正常，改回 `fps=120` 重启即恢复。
- 不要在坏状态下跑 `modetest` 读 modes：2026-11-18 曾在 DRM 状态错乱时读到悬空面板对象，
  内核 oops、关机卡死（需要长按 10 秒断电）。
- 面板 DSC 仍 8bpp；bpc / 链路格式只影响时钟与 PPS（`bpc=10` 时同时切 30bpp）。

## 6. 文件

| 路径 | 说明 |
| --- | --- |
| `files/usr/lib/modules/.../panel-nt36532-wqhd-dual-dsi-dsc.ko` | 新面板模块（默认 120，带 144/90 与诊断开关） |
| `files/etc/modprobe.d/tb-panel-144hz.conf` | `options ... fps=120` + 开关说明 |
| `src/panel-nt36532-wqhd-dual-dsi-dsc.c` | 改动后的完整源码 |
| `panel-144hz.patch` | 对 r25 版本的 diff |
| `install.sh` | 安装/校验（sha256、vermagic、fps 参数） |
| `SHA256SUMS` | 校验清单 |
