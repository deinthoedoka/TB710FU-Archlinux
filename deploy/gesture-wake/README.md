# tb710fu-gesture-wake — 双击亮屏 / 双击熄屏

2026-11-22。通过 `[tb710fu]` pacman 源（github.com/deinthoedoka/tb710fu-update
Releases `repo-aarch64`）分发，安装路径：
**设置 → 鼠标和触摸板 → 双击手势**。

## 行为

- **双击熄屏**：在桌面（没有被应用窗口遮住的区域）双击 → 锁屏 +
  mutter `PowerSaveMode=1` 熄屏。顶栏 / Dock / 虚拟键盘 / 应用窗口上的
  双击不触发。
- **双击亮屏**：屏幕熄灭（DPMS off）或系统挂起（s2idle）后，在屏幕上
  双击 → 内核触屏驱动上报 `KEY_WAKEUP` → mutter 视为输入活动原生解除
  DPMS → 面板 prepare（保电路径）点亮。

## 组件

| 文件 | 作用 |
| --- | --- |
| `kernel/source/NT36XXX_SPI/nt36xxx.c` | 触屏驱动：手势上报只认双击（GESTURE_DOUBLE_CLICK=15），键值 KEY_POWER → **KEY_WAKEUP**（logind 不处理 KEY_WAKEUP，见 systemd `logind-button.c`；mutter 把它当输入活动）。驱动已有的 `WAKEUP_GESTURE` 挂起路径不动：`nvt_gesture_flag=1` 时挂起发 0x13 手势模式 + `enable_irq_wake`（TLMM summary 线作 GIC 唤醒源，PDC 已弃用不影响）。 |
| `kernel/source/panel/panel-nt36532-wqhd-dual-dsi-dsc.c` | 面板驱动：新增模块参数 **`gesture_keepalive`**（默认 N，0644）。置 1 后 `unprepare()` 不再拉 reset/断 5 路电轨（触片吃面板轨，断电即丢固件 RAM），面板停在 DSI sleep；`prepare()` 检测 `panel_kept_alive` 走轻量唤醒（exit-sleep + display-on + POWER_ON 通知触屏回刷固件 ~220ms）。参数关闭时行为与历史完全一致。 |
| `files/usr/local/bin/tb-gesture-wake` | root 守护进程：①wake 开关落到 `/proc/gesture_control` + 面板参数（面板模块晚于服务加载时定时重试）；②控制套接字 `/run/tb-gesture-wake/control.sock`（`GET` / `SET wake 0|1` / `SLEEP`）；③`SLEEP` 复刻 tb-power-key：`ScreenSaver.Lock`（失败回退 `loginctl lock-sessions`）→ 等锁屏完成 → `PowerSaveMode=1`（熄屏插进锁屏动画会把 `_lockDialogGroup` 冻住 → 转屏解锁假死，tb-power-key 当年踩过）；④唤醒兜底：监听触屏 evdev 的 KEY_WAKEUP，1s 后 `PowerSaveMode` 仍是 1 就用 uinput 虚拟设备（tb-gesture-wake-wake）再注入一次。 |
| `files/usr/share/gnome-shell/extensions/tb-double-tap@tb710fu/` | shell 扩展（session-modes 仅 `user`）：stage `captured-event` 观察触摸（不拦截，mutter 把触摸先交给客户端、captured-event 只是旁听；顶栏/Dock/键盘上的手势动作会 claim 序列导致只能看到 BEGIN，所以这些位置黑名单拒绝）；分指记账用 `ClutterSprite`；两次点按 ≤300ms 且间距 ≤60px 判双击（gsettings 可调）；落点窗口类型非 DESKTOP 的窗口覆盖即拒绝。触发后向守护进程发 `SLEEP`。 |
| `files/usr/local/lib/libtb-settings-gesture.so` | GNOME 设置注入（LD_PRELOAD 链，与 face/edge/updater 共存）：钩 `CcMousePanel`，注入「双击手势」组：双击亮屏开关（gsettings + socket SET wake）、双击熄屏开关（gsettings）、状态行（守护进程 / 内核参数探测）。 |
| `files/usr/share/glib-2.0/schemas/org.gnome.shell.extensions.tb-double-tap.gschema.xml` | 全局 schema（install 时 `glib-compile-schemas`）：sleep-enabled / wake-enabled / window-ms / tap-max-ms / move-tolerance / tap-distance / debug-log。 |
| `files/usr/share/tb710fu/gesture-wake/modules/.../*.ko` | 两驱动的重编译产物（LLVM=1 clang 交叉，vermagic `7.2.6-tb710fu SMP preempt mod_unload aarch64`，无 MODVERSIONS）。**以载荷形式随包**，由 `.INSTALL` 部署到 `/usr/lib/modules/...` + depmod——不直接放 `lib/modules` 包路径：①Arch merged-/usr 打包禁止顶层 `lib/` 目录条目（1.0-1 翻车点，`/lib` 属 `filesystem` 包）；②平板上的 .ko 历来是裸装机文件，直接同路径安装会撞 "exists in filesystem"（updaterd r2 的 `usr/lib/modules/*` glob 只对升级到 r2 的设备生效，载荷方案对旧版 updaterd 零门槛）。 |
| `gesture-wake.install` | pre_upgrade/pre_remove 备份当前模块到 `/var/backups/tb710fu-gesture/`（*.pre-gesture）；post_* 部署载荷 + depmod + glib-compile-schemas + enable --now 守护进程。 |

## 状态机（为什么这样设计）

| 屏幕状态 | 面板/触片 | 双击行为 |
| --- | --- | --- |
| 亮屏 | 正常模式 | 双击（桌面）→ 熄屏 |
| 熄屏（keepalive=1） | 面板 sleep、触片手势模式、IRQ wake armed | 双击 → KEY_WAKEUP → 点亮（GNOME 自家 idle 熄屏同样适用） |
| 挂起 s2idle（keepalive=1） | 同上，轨不断 | 双击 → TLMM 唤醒 → 同上 |
| 熄屏/挂起（keepalive=0，wake 开关关） | 面板断轨、触片死 | 与历史行为一致：电源键 / 开盖唤醒 |

## 风险与回滚

- **固件手势支持未实测**：双击检测在 NT36532 固件里，原厂 FW 是否启用
  gesture 引擎要装上后重启实测。不支持则双击亮屏静默无效（无副作用）。
- **面板保电唤醒未实测**：keepalive 唤醒路径（DSI sleep 直接 exit-sleep）
  是按 MIPI 规范写的，未经硬件验证。若唤醒黑屏：电源键长按走关机菜单
  （shell 仍活着），或回滚模块（见下）。
- **模块回滚**：`/var/backups/tb710fu-gesture/*.pre-gesture` 拷回
  `/lib/modules/7.2.6-tb710fu/` 对应路径（NT36XXX_SPI / drm/panel），
  `depmod -a 7.2.6-tb710fu`，重启。启动不受影响（老模块兼容加载，
  只是没有新手势）。
- **旧内核上装本包（重启前）**：运行中内核还是旧模块，守护进程写不进
  面板参数会静默重试；`/proc/gesture_control=1` 无效（面板断电触片即死，
  手势标志无处生效），零行为变化。
- **桌面图标取舍**：DING 的窗口盖着整个桌面，shell 分不清图标和空白，
  图标上双击会同时触发 DING 打开文件和熄屏（DING 无图标级 D-Bus API，
  已 introspect `com.rastersoft.ding` 确认）。设置里可关闭或调窄判定窗口。

## 构建

```sh
# 内核模块（树 work/rtc-fix/build/linux-7.2.6，需 bc shim ~/tb710fu-build-tools/bc）
PATH=~/tb710fu-build-tools:$PATH make -j8 LLVM=1 ARCH=arm64 KBUILD_MODPOST_WARN=1 \
    drivers/input/touchscreen/NT36XXX_SPI/nvt_36xxx.ko \
    drivers/gpu/drm/panel/panel-nt36532-wqhd-dual-dsi-dsc.ko
# 设置库：源码在平板 /root scratch 用平板 gcc 编译（已拉回并清理）
# 发版
tb-publish patch --name tb710fu-gesture-wake --version 1.0 \
    --root files/ --install gesture-wake.install --reboot-required \
    --desc "TB710FU double-tap wake & sleep gestures" \
    --notes "双击亮屏/双击熄屏；含触屏与面板内核模块，安装后重启生效"
```

## 测试清单（装上重启后）

1. `cat /proc/gesture_control`（应为 1）、`cat /sys/module/panel_nt36532_wqhd_dual_dsi_dsc/parameters/gesture_keepalive`（应为 1）。
2. 桌面空白处双击 → 锁屏+熄屏；再双击屏幕任意处 → 点亮到锁屏界面。
3. 应用窗口上双击 → 不熄屏；dock/顶栏上双击 → 不熄屏。
4. 电源键短按熄屏 → 双击点亮（tb-power-key 的自家熄屏路径同样吃到 keepalive）。
5. GNOME 自动熄屏/自动挂起后 → 双击点亮。
6. 设置 → 鼠标和触摸板 → 双击手势：两个开关切换即时生效；关闭双击亮屏后熄屏再双击应无效（保持旧行为）。
