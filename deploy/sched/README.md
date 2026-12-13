# tb710fu-sched — CPU 调度优化包（1+4+1 阉割版 8 Gen 3）

2026-11-18。针对"一核有难，多核围观"的观感做用户态调度调优，**无刷机、可回滚**。

## 硬件背景（实锤）

- 骁龙 8 Gen 3 阉割版：完整版 1×X4 + 5×A720 + 2×A520；本机固件把一个 A520（cpu1）
  和一个 A720（cpu2）熔断 —— PSCI `cpu_on` 返回 `-22`，**救不回来**；频率同样被
  speedbin 限档（cpu7 OPP 表含 3302.4MHz，策略封顶 3052.8MHz）。
- 现役 6 核 = **1 小核 cpu0（cap 216）+ 4 中核 cpu3-6（cap 803）+ 1 超大核 cpu7（cap 1024）**。

## 诊断结论

- 内核负载均衡健康：12 个忙循环压测 6 核全部拉满，"一核围观"不是均衡坏了。
- 真因是**唯一的小核身兼数职**：最热的中断全在 cpu0（单次开机计数：ipcc 482 万、
  ipcc_0 460 万、arm-smmu 287 万、dsi_isr×2 共 540 万），而小核容量只有中核的 1/4。
  当时判断 EAS 会把小任务打包到 cpu0；**2026-11-19 用探针复测推翻了这一半**——按 EM
  功耗表算，cpu0 单位算力能耗比中核高，EAS 实际上几乎不用它（详见下面 "EAS 现状"）。
- 交互进程（gnome-shell/pipewire）当时无任何 uclamp/权重优待；schedutil 提频跟手性差。
  （2026-11-19 复核：uclamp 这条路在 systemd 下走不通，见"为什么不再设 uclamp"。）

## 包内容

| 文件 | 作用 |
|---|---|
| `usr/local/sbin/tb-irq-affinity` | 把高频但非延迟敏感的 IRQ（SMMU context fault / ufshcd / smp2p-adsp）从 cpu0 迁到中核 3-6；按 handler 名解析 IRQ 号，幂等。**apps_rsc 刻意不迁**（rpmh 调频/总线投票路径，迁走有延迟风险） |
| `etc/systemd/system/tb-irq-affinity.service` | 上述脚本的 boot oneshot（After=multi-user.target） |
| `usr/local/sbin/tb-sched-cpuset` | 把 background.slice 的 `cpuset.cpus` 钉到 `0,3-6`（后台任务永远不上超大核 cpu7）；作为 user@.service 的 ExecStartPost 在每次登录后自动重挂；恒 exit 0 不拖累 unit |
| `etc/systemd/system/user@.service.d/tb-sched.conf` | `Delegate=cpu cpuset io memory pids` + 挂载上面的 ExecStartPost |
| `etc/systemd/user/session.slice.d/tb-sched.conf` | session.slice `CPUWeight=300` |
| `etc/systemd/user/background.slice.d/tb-sched.conf` | background.slice `AllowedCPUs=0 3-6`（后台任务禁用超大核 cpu7） |
| `usr/local/sbin/tb-sched-latency` | 写 `base_slice_ns=500000`（EEVDF 基础时间片 2.1ms → 0.5ms）；`/etc/default/tb-sched-latency` 可覆盖 |
| `etc/systemd/system/tb-sched-latency.service` | 上述脚本的 boot oneshot（`After=sys-kernel-debug.mount`） |

## EAS 现状（2026-11-19 复核，结论：已经在跑，不需要"切"）

这台内核本来就是 EAS：

- `CONFIG_ENERGY_MODEL=y`、`CONFIG_CPU_FREQ_DEFAULT_GOV_SCHEDUTIL=y`，四个 cpufreq policy
  全是 schedutil。
- `/sys/kernel/debug/energy_model/` 有 4 个 perf domain（cpu0/cpu3/cpu5/cpu7），功率表来自
  DT `dynamic-power-coefficient`（小核 100 / 中核 238 / 大核 588），flags 只有
  "毫瓦 + 跳过低效档"，**没有 artificial 标志**（不是造假表）。
- `/proc/sys/kernel/sched_energy_aware = 1`，且**能读能写**。这本身就是门槛证据：
  `kernel/sched/topology.c:sched_is_eas_possible()` 若有一条不满足（非对称容量 / SMT /
  频率不变性 / cpufreq ready），该 sysctl 读出来是空的、写返回 `EOPNOTSUPP`。

但 EAS 在这台 1+4+1 机器上**几乎不用小核**，这是数据决定的，不是 bug：

1. `fits_capacity()` 要求 `util < 0.8 × capacity`。cpu0 容量 216 → **util 超过约 173（16.9%）
   的任务对 cpu0 就不合格**，EAS 直接跳过。
2. `find_energy_efficient_cpu()` 开头有 `if (!task_util_est(p) && p_util_min == 0) return
   prev_cpu;` —— 刚唤醒、还没有 util 估计的任务不参与能量决策。
3. 最关键：按 DT 功耗系数算，**小核单位算力的能耗反而比中核高**。EM 表（`power/performance`，
   单位算力能耗）：cpu0@364.8MHz = 298、cpu3@499.2MHz = 260、cpu5@499.2MHz = **249**、
   cpu7@480MHz = 564。所以 EAS 把轻任务留给中核是照表算出来的"最优解"。

实测（临时探针，uclamp + 占空比控制）：`uclamp.min=1024` 时 98.8% 落 cpu7。小核占全机
总算力只有 `216/(216+4×803+1024) ≈ 4.8%`，少用它是可以接受的。
（**2026-11-19 更正**：本文早期版本写过"util≈25 的任务在 EAS 开/关下都不会被搬进 cpu0"，
那次测的是延迟分布、不是落核，结论是错的。换内核后的落核 A/B 见下一节：关掉 EAS 后轻任务
会落到 cpu0 20% / cpu7 36%。）

## 2026-11-19 换内核 #3（`7.2.6-tb710fu #3`）后复核：EAS 仍然现役，而且确实在起作用

新内核（18:45 编）上逐项复验：

- **门槛照旧全过**：`CONFIG_ENERGY_MODEL=y`、`CPU_FREQ_DEFAULT_GOV_SCHEDUTIL=y`、四个
  policy 全 schedutil、`/proc/sys/kernel/sched_energy_aware = 1` 且**写入成功**
  （`sched_is_eas_possible()` 的四条门槛都满足才会允许写）、EM 四个 perf domain
  cpu0/3/5/7 都在，flags 0x1/0x3（无 ARTIFICIAL）。
- EM 数值有小幅漂移：cpu5@499.2MHz = 33108/135 = **245**（旧 249）、
  cpu7@480MHz = 82301/148 = **556**（旧 564）；cpu0 = 298、cpu3 = 260 不变。
  **单位算力能耗的排序没变**（小核最费），所以"EAS 少用 cpu0"的结论仍然成立。
- **落核 A/B（4 线程 × 5% 占空、20ms 周期、每次唤醒记 `sched_getcpu()`）**：

  | 配置 | cpu0 | cpu3 | cpu4 | cpu5 | cpu6 | cpu7 |
  |---|---|---|---|---|---|---|
  | EAS=1 | 0.1% | 0.6% | 1.4% | 24.9% | 73.0% | 0% |
  | EAS=0 | 20.1% | 10.9% | 0% | 6.1% | 27.1% | 35.8% |

  关掉 EAS 后轻任务会散到 cpu0（20%）和 cpu7（36%），也就是**用小核和超大核跑 5% 的活**；
  打开后它们全被压到中核 c5/c6。这就是 EAS 的价值，和 EM 表算出来的一致。
- 满载 6 线程：6 核各钉一个（cpu0 2.2656GHz 到 cpu7 3.0528GHz 全用上），均衡没坏。
- 桌面空闲 3s 采样（`/proc/stat` 差分）：cpu0 2.6% / cpu3 0.3% / cpu4 0.7% /
  cpu5 3.9% / cpu6 2.0% / **cpu7 0.0%** —— 空闲时超大核完全不用，正是 EAS 想要的样子。
- 本包其它调优在换内核后仍然生效：`base_slice_ns=500000`、ufshcd irq 160 → `3-6`、
  `background.slice/cpuset.cpus = 0,3-6`，`tb-irq-affinity` / `tb-sched-latency` 两个
  unit 都 active + enabled。


## EEVDF 基础时间片（本包唯一的新增调优）

内核默认值不是 2.1ms，而是 `0.70ms × (1 + ilog2(ncpus))`（`kernel/sched/fair.c` 注释），
本机 6 核 → 2.1ms。这个放大在"可运行线程数 > 核数"时会直接变成交互线程的等待时间。

测量方法：一个 UI 线程按 16.6ms 绝对时钟唤醒、每次干 1.5ms 活，N 个忙线程做背景负载，
记录"实际被调度到 − 期望唤醒时刻"。2026-11-19 实测（EAS=1，session uclamp 20%）：

| 背景线程 | 时间片 | p50 | p99 | >1ms 占比 | 平均 |
|---|---|---|---|---|---|
| 6（超订 7 线程 / 6 核） | 2.1ms | 55µs | 4030µs | **20.0%** | 700µs |
| 6 | 1.0ms | 55µs | 3646µs | 14.4% | 524µs |
| 6 | 0.75ms | 55µs | 3913µs | 9.6% | 360µs |
| 6 | **0.5ms** | 55µs | 1389µs | **1.1%** | 83µs |
| 3（不超订） | 2.1ms | 179µs | 201µs | 0% | 129µs |
| 3（不超订） | 0.5ms | 84µs | 309µs | 0% | 130µs |

吞吐量代价：`openssl speed -multi 6` 和 `-multi 12`（超订）在 2.1/1.0/0.75/0.5ms 四档
都是 12.19 GB/s，**测不出差别**。

顺带测过的、**没有采纳**的选项：

- `sched_energy_aware` 0/1：三轮交替 A/B，UI 延迟分布没有系统性差异（p50 都在 60-80µs）。
- session uclamp 20% → 25%：超订时反而更容易把 UI 线程挤到已被占满的中核，尾延迟变差。


## 为什么不再设 uclamp（2026-11-19 删除，勿重新加回）

11-18 版本给 session.slice 写 `cpu.uclamp.min=20.00`、app.slice 写 `10.00`，指望给
交互线程一个 schedutil 频率下限。**实测从第一天起就是空转。**

证据：`session.slice/cpu.uclamp.min` 读出来是 `20.00`，但 gnome-shell 的
`/proc/<pid>/sched` 里 `effective uclamp.min` 是 `0`；把 session.slice 临时改成
`100.00`（本该把所有任务钉死到 cpu7）再跑探针，任务照样待在中核。

原因在内核（`kernel/sched/core.c:cpu_util_update_eff()`）：子 cgroup 的 effective 值
= `min(自己的 request, 所有祖先的 effective)`。systemd 建的 `user.slice` /
`user-1000.slice` / `user@1000.service` 全在默认值 `0.00`，于是叶子上的 20% 被削成 0。
把这三层临时设成 `100.00` 后，新进程立刻显示 `effective uclamp.min = 205`——机制验证
通过，数值已恢复。

而且就算能生效也没收益：用 `sched_setattr` 直接设 per-task uclamp 做 A/B，20% 与 0
无差别，25% 在超订时反而更容易把 UI 线程挤到已占满的中核（p99 更差）。

结论：**删掉。** 真要给交互线程提优先级，方向是 cpuset/CPUWeight（这两个实测有效），
不是 uclamp。

## 安装

```sh
scp -r deploy/sched/ root@<tablet>:/tmp/tb-sched
ssh root@<tablet> -- /tmp/tb-sched/install.sh
```

支持 `DRY_RUN=1` 预览；替换的文件备份在 `/var/backups/tb710fu-sched/<时间戳>/`。

## 回滚

```sh
systemctl disable --now tb-irq-affinity.service tb-sched-latency.service
rm /etc/systemd/system/tb-irq-affinity.service /etc/systemd/system/tb-sched-latency.service
rm /etc/systemd/system/user@.service.d/tb-sched.conf
rm -r /etc/systemd/user/session.slice.d /etc/systemd/user/background.slice.d   # 若目录为本包所建
systemctl daemon-reload
# uclamp 残留值重启后自动消失（cgroupfs 不持久；install.sh 会主动清成 0.00）
# base_slice_ns 同理，重启回到 2.1ms（= 0.7ms × (1 + ilog2(6))）
```

## 已知边界

- SMMU context fault 灌水（282 万次/开机）本身是驱动 bug，IRQ 迁移只减半小核代价，
  根因另查（用户拍板 2026-11-18 暂缓）。
- thermal 只配了 110°C critical，无被动限温档；满载 73°C 会一路热下去。被动限温
  属 DTB 改动（需刷 boot），不在本包范围。
- apps_rsc（331 万次）留在 cpu0：迁走有调频投票延迟风险，收益存疑。
