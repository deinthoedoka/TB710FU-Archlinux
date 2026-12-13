# 开机提速（deploy/boot-speed）

2026-11-18 实测开机全链路（6 次开机一致，RTC/audit 双锚点校准；注意
`systemd-analyze` 的 "kernel 37s" 是 ramoops 续算的单调钟基线假象，实际内核
+initramfs 只有 ~1.2s）：

| 阶段 | 耗时 | 说明 |
| --- | --- | --- |
| 关机收尾 | ~1.5s | 正常 |
| 关机结束→上电 | **~34.6s** | 仅影响重启；嫌疑 systemd-shutdown 尾部或内核重启路径挂住被看门狗兜底（待 sysrq-b 实验分解） |
| 上电→内核入口 | **~37.4s** | XBL 仅 0.83s，其余在 ABL/ZUXOS/shim（KShim 菜单倒计时实测 1s，不是它） |
| 内核+initramfs | ~1.2s | 健康 |
| systemd→graphical.target | 9.3s | iio-sensor-proxy 等传感器 7.3s / tb-native-display 5.2s / tb-wifi 4.4s 串行挡路 |
| graphical→桌面可用 | ~11.7s | 自动登录 + shell/扩展（gnome-shell 3.4s，其余为 gnome-session 相位串行） |

本包处理的是 graphical.target 关键路径（第 5 段）：

1. **iio-sensor-proxy**：去掉 `ExecStartPre=/usr/local/bin/tb-wait-sensors`
   （ssccli 单次探测 ~1.3s，整个前置等待 ~7.3s，是 graphical.target 的头号
   挡路者）。改用 `Restart=always`（retry.conf）+ `RestartSec=3` 重试梯子：
   传感器未就绪时代理以 "No sensors" 毫秒级退出、每 3s 重试，DSP 注册好
   传感器后即成功。
2. **tb-wifi**：`multi-user.target.wants` → `NetworkManager.service.wants`
   （单元的 `After=NetworkManager.service` 不变；ath12k 起来后 NM 热插拔接管，
   行为不变，只是不再挡 multi-user.target）。

**claim 安全性**：`tb-als-claim`（常驻 claim 持有者）监听 SensorProxy 的
name owner，代理每次重新出现都换新连接重新 claim 并确认 `Has*=true`——
代理重启不丢 claim，这是它本来就设计好的场景。

不动的东西（有意保留）：
- `tb-native-display`（5.2s 成为新的 gate）：它必须在合成器前完成面板
  bring-up，而且是刚修好的黑屏链路的一部分，不碰。
- `tb-als-claim` / 音频单元：不在 graphical 关键路径上。

## 安装 / 回滚

```sh
./install.sh            # root，在平板上跑；幂等；无需重启即生效
DRY_RUN=1 ./install.sh  # 只打印动作
```

回滚：从 `/var/backups/tb710fu-boot-speed/<ts>/` 恢复 tb-ordering.conf，
再把 tb-wifi 软链回 `multi-user.target.wants`：

```sh
ln -s /etc/systemd/system/tb-wifi.service /etc/systemd/system/multi-user.target.wants/
systemctl daemon-reload
```

## 预期与验证（2026-11-19 实测）

```sh
systemd-analyze critical-chain graphical.target   # 实测 graphical @ 7.2s（原 9.3s）
systemctl is-active iio-sensor-proxy tb-als-claim  # 都 active
journalctl -b -u iio-sensor-proxy -o short-monotonic | head   # 90ms 直起，零重启
```

实测两次开机（sysrq-b + 普通重启）：iio-sensor-proxy 在 userspace ~0.7s 就成功
拉起、零重启——旧前置等待的 7.3s 几乎全是 ssccli 自身 1.3s/次的探测开销，
DSP 传感器实际注册得非常早。graphical 9.3s → **7.2s**，内核入口→桌面 ~20.5s
→ **~19.2s**（session 段 gnome-session 相位是新的长杆，shell 本身 3.4s）。

## 已确认不可修的部分（2026-11-19 sysrq-b 实验 + 内核源码核对）

**关机结束→上电 ~35s 不在 Linux 里**：
- sysrq-b（跳过 systemd-shutdown、直接 `echo b > /proc/sysrq-trigger`）后内核
  入口照样在 T0+71.3s（RTC 锚点 23:58:06−1.03s；T0=23:56:53.65）——去掉
  systemd-shutdown 只省 ~1.2s。
- 内核 7.2.6-tb710fu 的重启路径：`register_restart_handler` 只有 PSCI 一个
  （ath12k/q6v5/qcom-pon 都没注册），reboot notifier 链里也没有本机驱动——
  内核侧从 sysrq 到 PSCI SYSTEM_RESET SMC 之间没有任何可卡 34s 的东西。
- 结论：~35s 在 **Lenovo 固件的 PSCI→PSHOLD Hard Reset 序列内部**
  （XBL 日志实锤 `Reset by PSHOLD / Hard Reset` + `ddr_init = 1 cold boot`），
  每次重启 = 全断电冷启动，Linux 侧无解。

**上电→内核 ~37.4s 的窗口**：XBL 只占 0.83s（XBL 日志 B-戳），其余 ~36.6s 在
ABL/ZUXOS/shim 内部；KShim 菜单倒计时实测 manifest timeout_ms=1000（1s），
不是它。XBL 合并日志区（0x81a00000，安全读法见 sleep-sentinel 的
tb-xbl-reason.py）只记录到 0.83s，SMEM（0x81d00000）里没有 ABL/ZUXOS 日志。
分解 ABL/ZUXOS/shim 各占多少目前只能靠屏幕观察（Lenovo logo→KShim 菜单→内核
滚动的时刻）；若 shim 占大头才值得重建 shim（KSHIM_BOOT_TIMING）+ 重打包刷
boot_a。

**注意**：`/proc/uptime` 与 systemd-analyze 的 "kernel 37s" 都被内核把
CLOCK_MONOTONIC/BOOTTIME 播种到固件计数器值的做法污染（uptime 比真实多
~37.4s；systemd-analyze 的 kernel 阶段 = 该基线的假象）。真实时间锚点用
RTC 设钟行（`journalctl -k -b | grep "setting system clock"`，约在内核入口
+1s）和 audit epoch。

## 未做（后续方向）

- 固件 ~72s（35+37.4）：等待一次屏幕观察分解 36.6s 归属；可选 kexec 快速
  重启（绕过整个固件，重启 ~103s → ~25s，冷开机不受影响，未试验）。
- 用户会话 ~11.7s：gnome-session 相位串行，涉及扩展，收益/风险比不高。
