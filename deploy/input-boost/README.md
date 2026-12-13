# 输入加速 · 触摸抬 CPU+GPU 频率（deploy/input-boost）

2026-11-19。用户症状：**平板闲置一会儿再触控会有一点卡顿，持续使用就不掉帧。**

## 定位过程（都是设备上实测）

用 uinput 注入"真实触摸屏"（`INPUT_PROP_DIRECT`，否则 libinput 当触摸板，只动指针不触发合成），
配合 ftrace 抓 `drm_msm_gpu/msm_gpu_submit`、`drm_vblank_event`、`sched_switch`，
测"触摸 → 首个 GPU 提交 → 首帧上屏"的延迟（屏是 3200×2000 @120Hz，vblank 间隔 7.9ms）：

| 场景 | 首个 GPU submit | 首帧上屏 |
| --- | --- | --- |
| 闲置 40s 后首次 tap | 57.9 ms | 79.2 ms |
| 闲置 10s 后 tap | 61.1 ms | 90.7 ms |
| 闲置 5s 后 tap | 47.3 ms | 70.3 ms |
| 连续 tap（间隔 0.4s） | 26-45 ms | 49-66 ms |
| **CPU min_freq 锁到最高 + 闲置 40s** | **17.0 ms** | **26.5 ms** |

结论链：
1. 输入链路本身很快：触摸 → gnome-shell 主线程上核只要 1.3ms（Mutter Input Thread 0.2ms 内唤醒）。
2. 延迟**与 GPU 频率无关**：热状态 GPU 已 903MHz，首帧照样 86ms；tb-gpu-boost 抬频 1.5ms 内就到 629MHz。
3. **闲置越久越慢，CPU 锁高频后快 3 倍** → 瓶颈是 CPU 频率爬升。
4. `session.slice` 的 `cpu.uclamp.min` 从 20% 提到 80% **无效**（60.5ms vs 基线 57.9ms）：
   uclamp 只是给 schedutil 的软建议，闲置后 PELT 时间常数（~32ms）决定了爬频速度，
   必须直接写 `scaling_min_freq` 才能一次到位。

## 修复

扩展现有的 `tb-gpu-boost`（服务名不变，tb-powerprofiles 的
`set_boost` 无需改动）：

- **CPU**：触摸时把每个 cpufreq policy（policy0/3/5/7）的
  `scaling_min_freq` 钉到当前 `scaling_max_freq`；**松手 1.5s 后写回触摸前的值**。
  抬起前记录原值，所以 power-profiles-daemon 在 performance 模式设的
  35% 下限不会被抹掉。
- **GPU**：维持原逻辑（触摸 629MHz / 松手 1.2s 422MHz / 4s 后 231MHz）。
- **SIGTERM/SIGINT 先回滚再退出**：power-saver 模式下 tb-powerprofiles 会
  `systemctl stop tb-gpu-boost`，不能让 CPU 留在最高频。

## 2026-11-19 部署后实测（同一套注入+ftrace 方法）

| 场景 | 修复前 submit | 修复后 submit | 修复前首帧上屏 | 修复后首帧上屏 |
| --- | --- | --- | --- | --- |
| 闲置 40s 首触 | 57.9 ms | **18.8 ms** | 79.2 ms | **31.0 ms** |
| 连续 tap | 31.3 / 38.6 ms | **8.0 / 8.8 ms** | 49 / 61 ms | **20.6 / 18.9 ms** |
| 闲置 5s | 47.3 ms | **16.5 ms** | 70.3 ms | **30.5 ms** |

CPU 频率在触摸后约 12ms 全部到位（policy3/5 → 2956800、policy7 → 3052800）。
守护自身响应实测：闲置后 9.6ms、热态 0.1ms（select 唤醒 → 写完 sysfs）。

## 部署时踩的坑（记下来省时间）

1. **uinput 测试设备必须带 `INPUT_PROP_DIRECT`**（`UI_SET_PROPBIT`=0x4004556e），
   否则 libinput 当触摸板，滑动只动指针、不触发合成，测出来"没有 GPU 提交"。
2. **tracefs 的 trace_marker 不能用 `open(path, 'w')` / `'a'`**（Python 报 EBADF），
   要用 `os.open(path, os.O_WRONLY)` 再 `os.write`。
3. 用 heredoc 给设备上的 Python 脚本打临时补丁会把长字符串截断，
   造成 `SyntaxError` 让守护崩在 restart 循环里——**只通过 install.sh 部署**，
   不要在设备上手工 sed/heredoc 改。
4. uinput 设备是热插拔的，守护 `RESCAN_SECONDS=2` 轮询发现；测试时设备要在
   触摸前先建好并留 3-4s 等扫描，否则测到的是"守护还没监听"。真实触摸屏
   一直在，没有这个问题。

## 安装 / 回滚

```sh
./install.sh            # root，在平板上跑；幂等；无需重启即生效
DRY_RUN=1 ./install.sh
```

回滚（install.sh 会把旧版备份到 `/var/backups/tb710fu-input-boost/<ts>/`）：

```sh
cp -a /var/backups/tb710fu-input-boost/<ts>/tb-gpu-boost /usr/local/bin/
systemctl restart tb-gpu-boost
```

## 验证

```sh
systemctl status tb-gpu-boost            # active，日志有 "CPU policy 4 个"
journalctl -b -u tb-gpu-boost -o cat | tail
# 触摸屏幕时应出现：CPU min_freq -> max（触摸加速） / GPU 最低频率 -> 629 MHz
# 松手 1.5s 后：CPU min_freq 已恢复；4s 后：GPU 最低频率 -> 231 MHz
cat /sys/devices/system/cpu/cpufreq/policy3/scaling_min_freq   # 静止时应回到 499200
```

复测首帧延迟（可选，需要 root 和 tracefs）：

```sh
# 抓 msm_gpu_submit + drm_vblank_event，注入触摸后看首个事件的时间差；
# 参考 2026-11-19 的实测脚本（uinput 必须带 INPUT_PROP_DIRECT）。
```

## 已知边界

- **功耗**：触摸期间 CPU 全程最高频。屏幕亮着时 CPU 不是耗电大头，实测温度无异常；
  若要更保守，可把 `CpuBooster.boost()` 里的 `scaling_max_freq` 改成 70% 档。
- **不持久化 min_freq**：本守护只在触摸窗口内改，静止时一定回落到原值；
  重启后 schedutil 默认行为不变。
- **GPU 侧仍有 26-45ms 基础延迟**（连续触摸时）：这是 mutter 帧时钟的固有调度，
  不在本包范围。
