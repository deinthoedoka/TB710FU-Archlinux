# 唤醒慢：实测定位与修复

2026-11-27 00:10–00:25。开机慢已修（内核阶段 33.7s → 528ms），本文件只处理唤醒。

## 一、先说结论

**唤醒本身不慢。** 内核 s2idle resume 只要 **13ms**，systemd-sleep 整个 post 钩子链
**101–116ms**。11-24 做的那轮优化（3.8s → 0.2s）现在仍然有效。

慢的是**恢复动画之后的最后一段**：内核 28.666s 就 resume 完成，背光却到 29.262s 才亮
—— 中间 **596ms**，用户感知成「按了电源键要等一下才亮」。

## 二、实测时间线（同一次唤醒）

| 时刻 | 事件 | 与上一行的差 |
|---|---|---|
| 28.661611 | `System returned from sleep` | — |
| 28.666220 | `PM: suspend exit`（内核 resume 完成） | 5ms |
| 28.772475 | `Successfully thawed unit 'user.slice'` | 106ms |
| 28.948071 | `panel: prepare (gesture keep-alive wake)` 开始 | **176ms 空档** |
| 29.156515 | `nvt_ts_resume`（面板 init 完成） | 208ms |
| 29.262820 | `tb-backlight-dpms: dpms On -> bl_power=0`（**背光真亮**） | 106ms |

从内核 resume 到背光亮：**596ms**。

## 三、596ms 的构成

### 3.1 `tb-backlight-dpms` 每次固定吃 ~400ms

```python
POLL_S   = 0.1     # 每 100ms 轮询一次 dpms
WARMUP_S = 0.30    # 看到 dpms On 后再等 300ms 才开背光
```

- 轮询粒度平均白等 50ms（最坏 100ms）
- 300ms 预热是**固定值**，但按驱动源码注释，它要盖住的是
  `init_sequence` 的 120ms（0x11 掉 sleep）+ 20ms（0x29 开显示）
  = **约 140ms**，外加留余量

→ 0.30s 的余量是 2 倍多，这部分可以按实测收紧。

### 3.2 面板 `nt36532_reset()` 无条件 4×10ms

```c
gpiod_set_value_cansleep(reset, 1);  usleep_range(10000, 11000);
gpiod_set_value_cansleep(reset, 0);  usleep_range(10000, 11000);
gpiod_set_value_cansleep(reset, 1);  usleep_range(10000, 11000);
gpiod_set_value_cansleep(reset, 0);  usleep_range(10000, 11000);
```

**每次** prepare 都跑，包括保活快速唤醒。实测保活唤醒 prepare 全程 208ms，
其中 40ms（19%）纯睡在这四个 delay 上。`usleep_range(10000, 11000)` 在
非原子上下文其实可以压到 `usleep_range(2000, 3000)`——手册写的 reset pulse
最小宽度是 10µs 级，10ms 是极度保守。

### 3.3 `prepare()` 里的 500ms 硬阈值 —— 一个真实的 bug

```c
} else if (pinfo->last_unprepare &&
	   ktime_ms_delta(ktime_get(), pinfo->last_unprepare) < 500) {
	dev_info(panel->dev,
		 "prepare (re-enabled %lldms after unprepare, forcing full power-cycle)\n", ...);
	force_cycle = true;      /* 断轨 + msleep(30) + 重新上电 */
}
```

注释说明它服务的是「注销时 `msm_master_drop()` 关管线、fbdev 客户端 ~80ms 后
重新 modeset」这个场景（防止 NT36532 在轨还热时被重新初始化、锁存出花帧）。

**问题**：它无法区分「注销重登」和「用户熄屏后快速唤醒」。只要 `<500ms` 一律
断电重上电。实测触发过一次：

```
[   10.180389] panel: unprepare
[   10.284336] panel: prepare (re-enabled 103ms after unprepare, forcing full power-cycle)
```

代价 = 30ms msleep + 5 路电轨放电/上电 + 再跑一次完整 reset 与 init_sequence。

**正确的判据不是时间，而是「哪一次 unprepare」**：注销场景的 unprepare 来自
`msm_master_drop()`，此时 DRM 要整体关闭；而熄屏唤醒的 unprepare 来自 DPMS off。
两者在 `prepare()` 里能看到的唯一区别是 `last_vrefresh` 那条分支已经先被 fps
变化拦掉了 —— 剩下的时间判据只能靠时间。所以更稳的改法是把窗口从 500ms 收到
一个「只够覆盖 master_drop 那次 80ms 重提交」的值（例如 200ms），既保住注销防护，
又不再误伤几百毫秒级的快速唤醒。

## 四、修复方案（按风险从低到高）

### 方案 1（低风险，用户态，可立即回滚）：收紧 `tb-backlight-dpms`

- `POLL_S` 0.1 → 0.02（轮询更细，平均省 40ms）
- `WARMUP_S` 0.30 → 0.16（盖住实测 140ms 的 init，留 20ms 余量）
- 预期收益：**约 180ms**

`dpms=On` 期间持续校验 `bl_power` 的自愈逻辑保持不变，不影响「背光卡死」防护。

### 方案 2（中风险，内核模块）：`nt36532_reset` 的 delay 收紧

- 4×`usleep_range(10000, 11000)` → `usleep_range(2000, 3000)`
- 预期收益：**约 32ms**

需要重编 panel 模块（`panel_nt36532_wqhd_dual_dsi_dsc.ko`），走
`distro-arch/tb710fu-archlinux/deploy/gesture-wake/` 的构建流程。
⚠️ 风险：reset pulse 若真的需要 10ms，会导致面板初始化失败（黑屏）。
必须先确认 NT36532 手册或做实验。

### 方案 3（修 bug，内核模块）：把 500ms 收到 200ms

- 保住注销防护，不再误伤快速唤醒
- 每次误触发省 **约 70ms**（30ms msleep + 轨放电 + reset 重跑）
- 风险：若注销时的重提交间隔实测 >200ms，防护会失效（花帧重现）

## 五、还没查清的

- 28.772（thaw 完成）到 28.948（面板 prepare）之间的 **176ms 空档**是谁花的
  —— 在 mutter / gsd-power 用户态，没有细分日志。要定位需要开
  `MUTTER_DEBUG` 或用 `perf` 抓。
- 每次挂起**第一次尝试必被 `early wake event` 中止**（0.1–0.2s），然后立刻重试。
  历史每个 boot 都这样。原因未查明，但它只是让「挂起」多花 0.15s，不影响唤醒。

## 六、已实施（方案 1）与实测结果

**已部署**：`tb-backlight-dpms` 只改 `WARMUP_S` 0.30 → 0.16（`POLL_S` 保持 0.1）。
备份 `/var/backups/tb710fu-wake-20261127/tb-backlight-dpms.bak`。

| 场景 | 改前 | 改后 |
|---|---|---|
| s2idle 唤醒：内核 resume 完成 → 背光真亮 | 596ms | **412ms** |
| 熄屏点亮（PowerSaveMode 0→1→0） | ~380ms | **232–291ms** |

### 一个被我自己踩掉的坑（别重犯）

第一版把 `POLL_S` 一起从 0.1 → 0.02（想省轮询粒度那 50ms），结果常驻 CPU
从 **0.9% 涨到 3.3~5%**（50Hz 轮询 `/sys` + glob）。已经回退到 0.1，
实测下 CPU **1.0%**。**为几十毫秒的延迟付 4 倍 CPU 不值得。**

也试过用 inotify 监听 `dpms` —— 能注册成功，但 sysfs 属性**不产生事件**（实测
3 秒无事件），这条路走不通。udev 的 drm 子系统是否发 DPMS change 事件，测到一半
因故中止，未验证。

## 七、剩下的 412ms 与后续方向

拆解（内核 resume 完成 = 0）：
- 0 → 106ms：systemd-sleep 钩子链（`tb-ufs-recover` 74ms，11-24 已优化）
- 106 → 176ms：thaw 完成
- 176 → 283ms：面板 `prepare()`（保活快速路径，含 `nt36532_reset` 的 40ms 无谓 delay）
- 283 → 412ms：`tb-backlight-dpms` 的轮询粒度 + 160ms 预热

**方案 2 / 3 都还没做**（需要重编 panel 模块，风险更高）：
- 方案 2：`nt36532_reset` 的 4×`usleep_range(10000,11000)` 收到 2000~3000 → 省约 32ms
- 方案 3：`prepare()` 的 500ms 硬阈值收到 200ms → 修掉误伤快速唤醒的 bug，省约 70ms

## 八、验证方法

```sh
# 用户态改动不需要重启
systemctl restart tb-backlight-dpms

# 挂起→唤醒一次，看这几个时间点
journalctl -o short-monotonic --no-pager | \
  grep -E "PM: suspend exit|panel-novatek.*prepare|tb-backlight-dpms: dpms On" | tail -5
```

或者直接量熄屏点亮（不挂起）：

```sh
# setpriv --reuid=1000 ... busctl --user set-property ... PowerSaveMode i 1
# 再设回 0，同时每 10ms 采样 /sys/class/backlight/*/bl_power
```
