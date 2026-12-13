# 睡眠哨兵（deploy/sleep-sentinel）

平板「挂起后有概率变成关机状态」这件事，现场一直在丢：内核在 `PM: suspend entry (s2idle)`
之后打印的所有东西都随复位一起消失，而 `ramoops` 在 DDR 里，热复位会被 PBL/XBL 重新初始化
（每次都是 `ramoops: uncorrectable error in header`，`/sys/fs/pstore` 恒空）。所以这个包
只做一件事：**在系统还活着的时候，把状态 fsync 到磁盘**，下次开机再接上另一半。

## 为什么需要它（2026-11-18 那次的可查证据）

| 时间 | 证据 |
| --- | --- |
| 17:09:03 | 内核最后一行 `PM: suspend entry (s2idle)`，此后无 `suspend exit`、无 `Shutting down` |
| 17:09:03 | `systemd-sleep: Performing sleep operation 'suspend'`、`tb-ufs-recover: hook: pre` 之后正常进入冻结 |
| 18:49:58 | 下一次真正的内核启动（monotonic 校准：journald 起于 40.4 s，RTC 于 41.7 s 设钟） |
| 开机 | `EXT4-fs (sda14): 12 orphan inodes deleted / recovery complete` → 非正常断电 |
| 开机 | 启动器日志区 `xbl-dt-log-merged@81a00000`：`PM: Reset by PSHOLD` / `Reset Type: Warm Reset` / `Warm reset count: 0x1` |
| 16:58 → 18:51 | 电量 71% → 70%（1 h 53 min），平均功耗 ~0.1–0.2 W → 这期间系统没在跑 |
| 17:04:49 | 死前 4 分钟唯一异常：`ath12k: failed to flush transmit queue, data pkts pending 2` → `Connection to AP 00:00:00:00:00:00 lost` → 连续认证超时（整个 boot 仅此 1 次，前一个 boot 0 次） |

已经排除的：电池（69%、4.05 V）、温度（21.5 °C）、OOM、磁盘、用户态关机（`HandlePowerKey=ignore`，
没有任何进程调用 poweroff/reboot，日志没有 shutdown 序列）、panic/oops（`panic=0`、`panic_on_oops=0`，
也没有 panic 记录）、DSI（每 boot 几十条 `dsi_err_worker: status=c`，是常态噪音）。
`0x81c00000` 之后的启动器日志页读会 SIGBUS，`0x81c80000`（AOP 日志）在本机有读死前科，都不碰。

## 装了什么

| 路径 | 作用 |
| --- | --- |
| `/usr/local/bin/tb-sleep-sentinel` | `pre`/`post`/`test` 三种调用，采集状态并 fsync |
| `/usr/local/bin/tb-boot-marker` | 每次开机追加：上一次 pre/post 是否配对、启动器复位原因、上一个 boot 的 journal 尾巴 |
| `/usr/local/bin/tb-xbl-reason.py` | 只读 `0x81a00000` 前两页，解析 `PM: Reset by …` / `Reset Type: …` |
| `/usr/lib/systemd/system-sleep/tb-sleep-sentinel` | systemd-sleep 钩子（与 `tb-ufs-recover` 同目录） |
| `/etc/systemd/system/tb-boot-marker.service` | oneshot，`After=local-fs.target systemd-journald.service` |
| `/var/log/tb-sleep/sentinel.log` | 全部记录，超过 512 KiB 轮转成 `.1` |

每条 `pre`/`post` 记录包含：时间、monotonic、boot_id、电量/电压/电流、充电器在线、`wlp1s0`
operstate、`pm_wakeup_irq`（post 时解析成中断名）、本 boot 的挂起进入/退出次数、ath12k
TX flush 失败次数、认证超时次数、**最后一条 Wi-Fi 相关日志**（`wlan_last|`），以及过滤掉
audit/充电轮询噪音后的 25 行 dmesg 尾巴（`post` 记录里因此能看到本次挂起进入和恢复时的
设备日志，例如 PCIe 重新枚举、MHI 固件重载）。

## 装 / 看 / 卸

```sh
./install.sh              # root，在平板上；幂等，改动过的文件备份到
                          # /var/backups/tb710fu-sleep-sentinel/<ts>/
DRY_RUN=1 ./install.sh    # 只打印动作

tail -n 80 /var/log/tb-sleep/sentinel.log
grep -n -B2 -A12 'tag=pre' /var/log/tb-sleep/sentinel.log   # 找死亡现场
```

## 下次复现怎么读（判定表）

| 日志形态 | 结论 |
| --- | --- |
| `tag=pre` 之后没有 `tag=post`，下一个 `=== BOOT` 的 `verdict` 是 `previous suspend never returned` | 确实是「进去没回来」，与我们判断一致 |
| 下一个 BOOT 的 `bootloader|` 是 `Reset Type: Shutdown` | 被**下令关机**（11-10 那次就是这个） |
| 是 `Reset Type: Warm Reset` / `Hard Reset` | 是**复位**，不是关机；要结合 `ddr_init = 1 cold boot` 一起看 |
| `tag=pre` 里 `wflush=` 或 `wauth=` 非 0 | Wi-Fi 死前已异常 → ath12k/PCIe 挂起路径嫌疑上升 |
| `tag=pre` 里 `sent=` 很小 / 很大 | 是「本次开机第几次挂起」规律（越靠后越容易死？） |
| 连续多次 BOOT 且 `prev_sentinel` 都是 `post` | 中间没有死亡，只是正常重启 |

## 已知假设（按证据强度）

1. **s2idle 平台路径偶发挂死/断电**：进 `PM: suspend entry` 后没有任何进展，复位分类是
   PSHOLD；11-08 的 AOP 日志曾把同类复位归为 `wdog or kernel error suspected`。
2. **ath12k（WCN7850/PCIe）在固件异常状态下进入挂起**：本次死前唯一异常就是它 TX flush 失败 +
   连接丢失 + 连续认证超时。可用「挂起前 unbind ath12k」做对照实验验证。
3. **UFS 挂起**：历史上有 resume 不回来的前科（`tb-ufs-recover` 就是为此存在），但本次
   UFS 无任何错误日志（`PM Suspend/Resume errors: 0`）。
4. **PMIC/安全侧**：复位来自 PSHOLD 而非 OS 关机请求；`prevent_cx_collapse` /
   `prevent_ddr_collapse`（`/sys/kernel/debug/qcom_aoss/`）可作为「不让 SoC 塌陷」的对照实验旋钮。

## 刻意没做

- 不在挂起路径里跑 `iw`/`nmcli` 这类可能阻塞的命令（钩子必须几十毫秒内返回）。
- 不读 `0x81c00000` 之后的启动器日志页（SIGBUS），不读 `0x81c80000`（AOP，有楔死前科）。
- 不改内核、不改 cmdline、不改任何电源策略；纯用户态记录，随时可卸。
