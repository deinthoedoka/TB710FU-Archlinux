# TB710FU 自动旋转阈值与防抖补丁（iio-sensor-proxy 3.9）

## 解决的问题
- 上游 `iio-sensor-proxy 3.9` 的 `orientation_calc()` 使用 35° 反向门槛 + Z 轴稀释，竖直 55° 即切屏，30°–35° 斜持时 46°–49° 就误触发旋转。
- `drv-ssc-accel.c` 将 `m/s²` 浮点直接截断为 `int`（仅 0..9 十档），引入约 ±6° 量化误差。
- 24 Hz 连续推流单帧即切，无低通滤波和持续确认时间。
- 上游 `send_dbus_event()` 未向未 claim 观察者广播 `Has*` 状态变化，导致 `iio-sensor-proxy` 重启后 mutter 丢失 `PanelOrientationManaged`。
- 上游退出时 `client_vanished_cb()` 撞 `g_assert(ht)` 触发 coredump。

## 补丁内容
见 `patches/0001-tb710fu-rotate-threshold-and-debounce.patch`：
1. `drv-ssc-accel.c`：乘 1000 四舍五入 + `scale=0.001`，保留 `0.001 m/s²` 精度。
2. `orientation.c`：改用纯平面内方位角 `atan2(ax, -ay)`（与 Z 仰角脱钩），默认需转过 `68°`（距目标 ≤ `22°`，滞回死区 `46°`）才切换；仰角 > `65°`（接近平放）锁定方向；总加速度不在 `5.5..14.5 m/s²` 范围时忽略瞬时晃动。
3. `iio-sensor-proxy.c`：加入 EMA 低通滤波（`ema_alpha=0.35`）与 `settle_ms=250` 连续稳定确认；支持 `/etc/tb-rotate-threshold.conf` 与 `SIGHUP` 热重载；广播 `PROP_HAS_*` 修复 mutter 重启失联；修复退出 `client_vanished_cb` 崩溃。
4. `orientation.c` 首帧方向锁定：`flat_lock_deg` 现在**也作用于第一帧**（`prev == ORIENTATION_UNDEFINED`）。详见下节。
   `test-orientation.c` 新增 `boot-flat` 用例覆盖该行为。

## 开机方向反了（180°）—— 根因与修复（2026-11-24）

**现象**：每次开机后 UI 方向与平板原生横屏相反（上下颠倒 / 180° 翻转），拿起转动才恢复。

**根因**：开机时机身平放，平面内重力分量极小，`orientation_calc()` 的首帧锁定没有 flat 保护：
- 旧代码 flat_lock 条件是 `prev != ORIENTATION_UNDEFINED && flat_angle > flat_lock_deg`
  → 首帧（`prev == UNDEFINED`）被跳过，唯一的护栏是 `xy_mag < 0.5`。
- 平放时平面内重力只有零点几 m/s²，实测矩阵后读数 `ax=0.10, ay=0.47, az=9.64` → `xy_mag = 0.483`，
  **刚好卡在 0.5 门槛之下**，于是 `atan2(ax, -ay)` 的分桶结果完全由桌面几度的倾斜决定：
  - 桌面前低 3.9° → `deg = 171.6°` → **BOTTOM_UP（180°，即用户看到的反向）**
  - 桌面前高 3.9° → `deg = 8.4°` → NORMAL
- 一旦首帧锁成 BOTTOM_UP，`flat_lock` 会在平放期间把它冻结，直到拿起平板才纠正。

**为什么不是传感器/矩阵问题**：mount matrix、SSC 上报、mutter 映射都已实测正确。横握时
`ay = -g → NORMAL`，竖握 `ax = +g → LEFT_UP`，四方向都对。错的只是"平放那一下"的初值。

**修复**：让 `flat_lock_deg` 无条件生效（包括首帧）。平放时首帧返回 `ORIENTATION_UNDEFINED`，
mutter 把 `undefined` 映射成 `MTK_MONITOR_TRANSFORM_NORMAL`（原生横屏），于是不会锁错方向；
真正拿起来后第一帧就有足够大的平面内重力，正常立即锁定。

**验证**：
- 单元测试 `boot-flat`：平放各倾斜方向 → `UNDEFINED`；横/竖握 → 立即正确锁定。
  该用例在旧代码上**必定失败**（返回 `2` = BOTTOM_UP），新代码通过。
- 真机：平板平放在桌上连续重启 `iio-sensor-proxy` 5 次，`AccelerometerOrientation`
  稳定为 `undefined`，不再出现 180°。

## 构建（必须显式开启 SSC）

```bash
meson setup build --prefix=/usr --buildtype=release -Dssc-support=enabled
ninja -C build
```
**`-Dssc-support=enabled` 不能省。** 它默认是 `auto`，而 `auto` 在 meson 的 `feature` 语义下
不等于开启——漏掉这一项会编出一个**不链接 libssc** 的二进制，表现为 `iio-sensor-proxy`
启动即 `No sensors or missing kernel drivers for the sensors. Exiting`（DSP 侧 `ssccli` 却完全正常）。
自查：`ldd build/src/iio-sensor-proxy | grep ssc` 必须有输出。

补丁用 `patch -p4` 应用（路径前缀为 `/tmp/tb-iio-3.9/{orig,patched}` 绝对路径形式）。


## 参数热调（无需重启服务）
编辑 `/etc/tb-rotate-threshold.conf` 后执行：
```bash
sudo systemctl kill -s HUP iio-sensor-proxy
journalctl -u iio-sensor-proxy -n 3
```
