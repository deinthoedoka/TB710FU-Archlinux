# DPU 高刷解锁（deploy/dpu-highrefresh）

`deploy/panel-144hz` 只解决「面板能不能按 144Hz 跑」。真正卡住 144Hz 的第二层在 DPU：
**上游 `dpu_crtc_mode_valid()` 会把 144Hz 的模式整个丢掉**，于是 KMS 里 0 个模式，
mutter 拿不到东西上屏——现象就是 120Hz 一切正常、改成 144Hz 后开机黑屏（有背光无图像），
而 Wi-Fi/SSH 一切正常。

本包只改两处「超过 514 MHz 就拒绝」的判断，在本机型上不再拒绝；**运行时时钟仍然被
`min()` 夹在 514 MHz，不可能超频**。只换 `msm.ko` 一个模块，不刷机、不改 DTB、不改内核。

## 1. 为什么 144Hz 会被丢掉

### 1.1 现场

先在面板侧把 `fps=144` 装上并重启，得到的不是 144Hz，而是：

```
[   39.355103] panel-novatek-nt36532-wqhd ae94000.dsi.0: driving 3200x2000@144
[   39.466746] msm_dpu ae01000.display-controller: [drm] Cannot find any crtc or sizes
[   39.467003] msm_dpu ae01000.display-controller: [drm] Cannot find any crtc or sizes
```

`Cannot find any crtc or sizes` 来自 `drm_fb_helper.c:1487`，含义是「没有任何 connector
带可用模式」。串口/SSH 查看 `modetest -M msm -c` 会直接卡死（连接器对象里已无有效模式），
触摸驱动则因为面板从未 prepare 而 `chip is not identified`。

### 1.2 关节一：`dpu_crtc_mode_valid()`

`drivers/gpu/drm/msm/disp/dpu1/dpu_crtc.c`（7.2.6 原生，非本地补丁）：

```c
	adjusted_mode_clk = dpu_core_perf_adjusted_mode_clk(mode->clock, perf_cfg); /* ×105/100 */
	if (dpu_kms->catalog->caps->has_3d_merge)
		adjusted_mode_clk /= 2;
	if (dpu_kms->perf.max_core_clk_rate < adjusted_mode_clk * 1000)
		return MODE_CLOCK_HIGH;
```

代入本机实测值：

| | 120Hz（现在能用） | 144Hz（被拒） |
| --- | --- | --- |
| `mode->clock` | 955 708 kHz | 1 146 850 kHz |
| `× 1.05 ÷ 2` | **501.7 MHz** | **602.1 MHz** |
| `max_core_clk_rate` | 514.0 MHz | 514.0 MHz |
| 结果 | 通过 | `MODE_CLOCK_HIGH` |

`max_core_clk_rate` 是从 debugfs 直接读的：
`/sys/kernel/debug/dri/ae01000.display-controller/debug/core_perf/max_core_clk_rate = 514000000`
（`disp_cc_mdss_mdp_clk` 也正跑 514 MHz）。

### 1.3 关节二：`_dpu_plane_calc_clk()` 的提交检查

`dpu_plane.c:810` 在 atomic check 里还有一道：

```c
	if (_dpu_plane_calc_clk(mode, pipe_cfg) > kms->perf.max_core_clk_rate)
		return -E2BIG;
```

`_dpu_plane_calc_clk` = `vtotal × 该 pipe 宽 × fps`，本机 3200 宽被拆成 2 条 1600 的 pipe：
`2260 × 1600 × 144 = 520.7 MHz` > 514 MHz → 即使模式过了第一关，提交也会失败。

### 1.4 但硬件真的够：vendor 用同一个 514 MHz 跑 144Hz

stock Android 的 DT（`work/camera/android-tb710fu-stock.dts`，`display-controller@ae01000`
的 `opp-table`）里 MDP OPP 表是 **200 / 325 / 375 / 514 MHz**，和我们的 `sm8650.dtsi`
完全一样。也就是说 vendor 就是靠 514 MHz 跑这块 3200×2000@144 的屏。

原因很简单：DPU 真正要处理的是**有效像素**，消隐期不产生像素：

```
3200 × 2000 × 144 ÷ 2（2 个 LM）= 460.8 MHz  ≤ 514 MHz   （11% 余量）
```

上游那两处公式把消隐期也算进去了（`mode->clock` 含 htotal/vtotal 的前后沿），
144Hz 才被算成 602 / 521 MHz。所以这不是"硬件超频"，是上游的保守门限挡住了 vendor
已经验证过的用法。

## 2. 改了什么（只有 2 个 hunk）

见 `dpu-highrefresh.patch`（对比「本树打完全部本地补丁后的版本」，不是对比原版 7.2.6）：

- `dpu_crtc_mode_valid()`：`of_machine_is_compatible("lenovo,tb710fu")` 时不因
  `max_core_clk_rate` 拒绝模式（3d_merge / mixer 宽度 / 尺寸检查照旧）。
- `dpu_plane` 的 max clk 检查：同一条件跳过（其余 atomic check 照旧）。
- 运行期不变：`dpu_core_perf_crtc_update()` 仍然
  `clk_rate = min(clk_rate, max_core_clk_rate)`，所以 DPU 只会跑 514 MHz。

树里本来就有同机型的特例（`dpu_core_perf.c` 里的 `of_machine_is_compatible("lenovo,tb710fu")`），
所以沿用同一写法。

编译（与运行内核同一棵树、同一工具链；树里已有 `.config`/`Module.symvers`）：

```sh
cd work/rtc-fix/build/linux-7.2.6
PATH=/tmp/fakebin:$PATH make ARCH=arm64 LLVM=1 KBUILD_MODPOST_WARN=1 -j16 \
    drivers/gpu/drm/msm/msm.ko
```

产物 sha256：`0814d9e3f5789a541b5ba700f064b63e7649698f700750b94e455e48ebaf26f7`，
vermagic `7.2.6-tb710fu SMP preempt mod_unload aarch64`。与机上旧 `msm.ko` 对比，
未定义符号集合完全相同（815 个，逐项一致），只多这两处逻辑差异。

## 3. 装 / 验证 / 回退

前置：`deploy/panel-144hz` 的 `/etc/modprobe.d/tb-panel-144hz.conf` 要写成 `fps=144`。

```sh
./install.sh              # root，在平板上；幂等；旧 msm.ko 备份到
                          # /var/backups/tb710fu-dpu-highrefresh/<ts>/
reboot                    # msm 的 DRM 设备只在启动时初始化
```

重启后：

```sh
dmesg | grep 'driving 3200x2000'          # 期望 @144
modetest -M msm -c | grep -A2 DSI-1       # 期望 144.00 / 1146850
grep -E 'dsi0(vco|pll_bit)_clk' /sys/kernel/debug/clk/clk_summary   # 期望 1359xxxxxx
dmesg | grep -c dsi_err_worker            # 和 120Hz 时对比，暴增 = 514MHz 不够
```

回退（两步独立）：

```sh
# 只退 DPU 解锁
cp -a /var/backups/tb710fu-dpu-highrefresh/<ts>/usr/lib/modules/.../msm.ko <目标> \
  && depmod -a $(uname -r) && reboot
# 只退刷新率
sed -i 's/^options .* fps=.*/options panel_nt36532_wqhd_dual_dsi_dsc fps=120/' \
  /etc/modprobe.d/tb-panel-144hz.conf && reboot
```

## 4. 风险与观察点

- **514 MHz 是否够 144Hz**：vendor 用同一张 OPP 表跑，理论余量 11%；但我们的 DPU 代码路径
  和 vendor SDE 不完全相同。判定标准是 `dsi_err_worker: MDP FIFO underflow` 与肉眼
  撕裂/掉帧。若暴增，说明这套 DPU 在 514 MHz 下带不动 144，需要提高 OPP/调 dispcc
  频率表（要改 DTB、刷 boot_a），目前证据不支持。
- **`Cannot find any crtc or sizes` 若再次出现**：说明模式仍被过滤。此时不要再跑
  `modetest`（上次在坏状态上读 modes 把 connector 摸成了悬空指针，导致内核 oops、关机卡死），
  直接 SSH 改 `fps=120` 重启。
- 不改 DSC（8bpc/8bpp/slice 800×2）、不改 DSI 时钟公式、不改面板上电序列。

## 5. 2026-11-18 追加：PHY 时序与机器名两个坑

补丁里现在还有第三处（`dsi_phy_7nm.c`）：

- 我们树里把 DSI PHY 的时序**硬编码**成 vendor 的一组常量（`clk_zero=0x27, hs_exit=0x1b,
  hs_zero=0x19 ...`，来自 stock DT 唯一那条 `panel-phy-timings`）。这些是 UI 计数，
  只对采集它们时的 bit rate 成立。现在改成 `bitclk_rate < 1.25 GHz` 时才用 vendor 常量，
  更高（144Hz）用驱动按实际 bit rate 实算的值。
- 第一次改 DPU 闸门时用了 `of_machine_is_compatible("lenovo,baldur")`——**本机根节点是
  `lenovo,tb710fu` / `qcom,sm8650`**，条件永不成立，模块等于没改（现象：144 仍然被过滤，
  `Cannot find any crtc or sizes`）。注意树里 `dpu_core_perf.c` 那个 `baldur` 特例在这台
  机器上其实也是死代码。

改完 PHY 后实测：144Hz 时日志出现
`TBPHTAG ae97000.phy using calculated timings (bitclk 1437630488)`，
`clk_zero` 从 39 变成 46 等，DSI VCO 1.4376 GHz（与 vendor 的 144 位时钟一致）。

## 6. 结论（与 deploy/panel-144hz 的实验矩阵配套）

本包解决的**只是“144 的模式能不能被 KMS 接受”**：能。模式、时钟、DPU 闸门全部通过，
`modetest` 显示 `3200x2000 144.00`，DPU core clock 仍是 514 MHz（无超频）。

但画面仍然是像素级花屏，且 **90Hz 也花屏**（DPU 负载只有 56%），所以不是吞吐、不是速率、
不是 PHY 时序、不是 DSC 位深。唯一相关量是面板 `b2=0x80` 高刷族寄存器，见
`deploy/panel-144hz/README.md` §4 的完整实验矩阵。

**因此当前默认仍是 120Hz**（`/etc/modprobe.d/tb-panel-144hz.conf` 写 `fps=120`）。
本包的 msm.ko 对 120Hz 无行为变化（只有 >120Hz 的模式才会走到放开的那两处），装上无害。
