# 开机黑屏自愈（deploy/display-heal）

开机后**背光在、屏幕全黑**（或桌面出现一下就没），按两次电源键（关屏再开屏）
就能看到锁屏。本包在检测到**扫描输出确实是全黑**时自动做一次 DPMS 关/开，
等价于手动按两次电源键；另带一个**一次性**的 DRM 调试窗口，用来抓 DRM 侧的现场。

## 1. 根因（2026-11-18 两次坏开机实机取证）

两次黑屏是同一个病根的两个表现：**开机那次 modeset 之后的第一批帧丢了，
mutter 没有重画，一直把清屏后的黑 buffer 扫出去**。

### 1.1 表现 A：原子提交被 EINVAL 拒绝（第一次坏开机）

| 时间 | 现象 |
| --- | --- |
| 会话启动后 1–3 s | 内核日志：面板 `disable` → `unprepare` → `prepare`（一次完整 modeset）|
| 同一时刻 | gnome-shell 记 `Page flip failed: drmModeAtomicCommit: 无效的参数`（EINVAL）|
| 之后 | 面板已 prepare、背光 `bl_power=0`、`dpms=On`，但屏幕一直黑 |
| 按电源两次 | `gsd-power` 做 DPMS 关/开 → 完整 modeset → 画面回来 |

mutter 提交失败后不会回落到一次完整 modeset，CRTC 保持不亮。

### 1.2 表现 B：没有任何报错，扫出去的就是黑帧（第二次坏开机）

这次 `Page flip failed` **一次都没有**（自愈服务按日志判断，正确选择不动手），
但屏幕确实黑。用 DPU layer-mixer CRC（`/sys/kernel/debug/dri/1/crtc-0/crc/data`，
debugfs 直读，不需要 DRM master）拿到了决定性证据：

| 状态 | 混合器 CRC（每帧） | CRTC 扫描的 fb |
| --- | --- | --- |
| 黑屏时 | `0x00000000 0x00000000` + 帧号持续自增 | 一直同一个 fb（266/267 不交替）|
| DPMS 关/开之后 | `0x6b77524e 0x0da8fd7e`（桌面真实内容）| 重新分配并整屏重画 |

其它同期的健康指标（说明**不是**面板/DSI 的问题）：
`dpms=On`、`enabled`、`bl_power=0`、亮度 2164、`intf_mode=2`（video）、
`dsi0vco_clk=1132530175`（120Hz）、`dsi0 pclk=188755030`、byte clock=141566271，
DSI 错误只有 unprepare 时的已知 underflow。

也就是说：**主机一直在扫一张全黑的 framebuffer**。mutter 认为这张 buffer 已是最新，
不再重画（桌面是静态的，没有 damage），所以按一次电源键制造 damage / 一次完整
modeset 才恢复。

**共性**：开机会有一次或多次 modeset（boot→GDM 的 DPMS 循环、tb-rotate-anim 的
prewarm），第一批帧在 modeset 窗口里丢了，mutter 不补画。

## 2. 装了什么

### 2.1 `tb-display-heal.service`（自愈）

`/usr/local/sbin/tb-display-heal`：

1. 等 `/run/user/1000/bus` 和 `gnome-shell` 进程出现；
2. 在 shell 起来后约 10 s / 20 s / 35 s 各查一次**真实扫描内容**：
   打开 `crtc-0/crc/control` 的 `lm` 源，读 6 帧 CRC（≥3 帧才算数），
   全部是 `0x00000000 0x00000000` 就判定为黑屏；
3. 判定黑屏后等 1 s，用 `org.gnome.Mutter.DisplayConfig.PowerSaveMode`
   做一次 `1 → 0`（关屏再开屏）——实测这条通路会让面板
   `disable/unprepare/prepare`、背光 `bl_power 1→0`，和手动按电源完全一致；
4. 治愈后再读一次 CRC，确认内容回来（写进日志），前后各抓一份 DRM 现场；
5. 每次开机只治愈一次（`/run/tb-display-heal.done`）；
6. CRC 读不到（合成器完全空闲）时才退回看 journal 里的 `Page flip failed`。

画面正常时不动作，**不会闪屏**（三次检查都读到非零 CRC）。

### 2.2 `tb-drm-debug.service`（一次性取证）

**现状（2026-11-19 21:10）：取证已完成，单元是 disabled，`install.sh` 默认也不再
装它（要复用得 `DRM_DEBUG=1 ./install.sh`，否则会重新生成 display-manager.wants
软链并在下次开机刷满内核日志）。**

`/usr/local/sbin/tb-drm-debug 90`：在 `display-manager` 起来前把
`/sys/module/drm/parameters/debug` 设为 `0x14`（KMS|ATOMIC），90 s 后关掉，并把
内核日志存成 `/var/log/tb-drm-debug.log`。覆盖“GDM 起来 → 自动登录 → 会话启动”
这段窗口。

抓够现场后关掉它：

```sh
systemctl disable --now tb-drm-debug.service
```

## 3. 安装 / 验证 / 卸载

```sh
./install.sh              # root，在平板上；幂等；旧文件备份到
                          # /var/backups/tb710fu-display-heal/<ts>/
DRM_DEBUG=1 ./install.sh  # 额外装那个一次性取证服务（默认不装，取证任务已完成）
```

装完**不用立即重启**也能验证脚本语法和 journal 游标；服务在下次开机生效。

下次开机后：

```sh
cat /var/log/tb-display-heal.log     # 有没有触发、触发前后现场
systemctl status tb-display-heal     # 正常开机应显示 "display looks fine"
cat /var/log/tb-drm-debug.log        # 取证窗口的内核日志（含 DRM_DEBUG_ATOMIC）
```

判读自愈日志：

- `scanout ok: 0x...... 0x......` + `display looks fine` → 这次开机正常；
- `scanout is all black after startup (...)` + `content back after the DPMS cycle`
  → 这次是坏开机，已自动恢复（屏幕会自己闪一下）；
- `could not read the CRC` → 合成器完全空闲，退回看 journal 的 `Page flip failed`。

卸载：

```sh
systemctl disable --now tb-display-heal.service tb-drm-debug.service
rm -f /usr/local/sbin/tb-display-heal /usr/local/sbin/tb-drm-debug
rm -f /etc/systemd/system/tb-display-heal.service /etc/systemd/system/tb-drm-debug.service
systemctl daemon-reload
```

## 4. 验证结论（2026-11-18 晚）

A/B 对照（自愈服务的 CRC 记录作证）：

| 配置 | 开机 | 结果 |
| --- | --- | --- |
| prewarm 开（原状） | 12 次（22:13 前） | 7 次记 `Page flip failed`，用户实测其中多次黑屏 |
| prewarm 开 | 22:42 这次 | 0 条 flip failed 但 CRC 全零（表现 B，实锤扫黑帧） |
| **prewarm 关**（`~/.config/tb-rotate-anim.json`） | 22:56 / 22:58 两次 | **两次全部 `scanout ok`，无黑屏** |

结论：**黑屏的触发器就是 `tb-rotate-anim` 的启动 prewarm**（shell 刚起来时那一次
transform modeset，压在第一帧的提交窗口上）。关掉后两次开机干净，其中一次还出现了
一条无害的 flip failed（63 s，屏幕正常）—— 说明单独的 EINVAL 不致命，
致命的是 prewarm 的 modeset 和第一帧的竞争。

维持现状：
- prewarm 保持关闭（代价：开机后第一次转屏可能闪 ~0.4 s 黑；随时删掉
  `~/.config/tb-rotate-anim.json` 恢复）；
- `tb-display-heal` 保留作为保底 + 长期统计（每次开机 10/20/35 s 各记一行 CRC）；
- `tb-drm-debug` 已卸载（取证已完成）。

## 5. 已知限制

- 判据是 DPU 混合器 CRC 全零，等价于“扫出去的是纯黑帧”。如果哪天黑屏其实是
  全黑桌面（真的一点内容都没有），会被误判成故障并闪一下 —— 日志里能看出来。
- 3 次检查都在 shell 起来后 35 s 内。如果坏状态出现得更晚（例如解锁之后），
  本服务已经退出；把 `for delay in 10 20 35` 改大即可。
- 自愈依赖 mutter 的 D-Bus 还能响应；mutter 完全卡死时无效（那种情况本来也不
  是这个问题）。
- 自愈是**治标**：真因是开机 modeset 之后 mutter 丢帧且不补画，还没修。下一步
  实验是延迟/去掉启动时的 prewarm（`tb-rotate-anim` 的那次 modeset），看黑屏
  是否消失；服务日志里的 CRC 记录可以直接用来统计。

## 6. 2026-11-19 注销 / 重登也会黑屏（新增会话级看护）

用户报：**注销后重新登录有概率黑屏（背光还在）**，GDM 界面和输密码进桌面后都
可能遇到，必须"关屏再开屏"才恢复。

### 6.1 当天现场（journal）

```
19:39:51  gnome-shell[4528] SIGSEGV（与 12:29 同签名的 libshell 重定位丢失，见 shell-watch）
20:02:55  用户注销；20:03:08 greeter 的 gnome-shell 起来
20:03:10  gnome-shell[38322]: Page flip failed: drmModeAtomicCommit: 无效的参数   ← 每个新会话都有这一条
20:04:43  systemd-logind: Power key pressed short.
20:04:43  systemd-logind: suspend requested from client ... 'gsd-media-keys' (user@60580.service)
20:04:48  systemd[1]: Starting System Suspend...   ← 在 GDM 界面按电源键 = 挂起
20:04:58  按键唤醒 → 完整 modeset → 画面回来 → 用户登录
20:05:17  新用户会话的第一个提交同样记一条 Page flip failed（这次画面正常）
```

两个结论：

1. **`Page flip failed`（EINVAL）本身不致命**——20:05 那次也有，屏幕正常；
   它只是每个新 mutter 会话第一次提交的常规现象。
2. **黑屏时用户按电源键，在 GDM 里走的是 `gsd-media-keys` 的挂起**（greeter
   会话的 dconf 没有我们的设置，power-button-action 默认 suspend），在用户
   会话里走的是 tb-power-key 的锁屏+DPMS。两者都是完整 modeset，所以都能恢复。

所以这次是 §1 同一个病根（会话启动的 modeset 之后第一批帧丢了、mutter 不补画）
在**每次新会话**（greeter / 登录）上的复现；开机由 `tb-display-heal` 覆盖，
注销/重登没有覆盖。prewarm 已关闭，所以这次不是 prewarm，另一个 modeset 来源
还没定位（下一个候选：会话启动时 gsd-power 的 PowerSaveMode=0 会触发 mutter
`queue_modes_reset`，即又一次完整 modeset）。

### 6.2 新增 `tb-display-watch.service`（常驻）

`/usr/local/sbin/tb-display-watch`：跟踪**每个新出现的 gnome-shell**（greeter 和
用户会话都算），在启动后 2/4/6/…/70 s 采样 DPU 混合器 CRC，并把每次采样的
CRC、DPMS、bl_power、`total_framecount` 写进 `/var/log/tb-display-watch.log`。

判据与动作：

- 连续 **3 次**采样都是全零 CRC，且 `dpms=On`、`bl_power=0`（背光在、屏幕该亮）、
  至少读到 1 帧，才判定黑屏；
- 判定后用**那个会话自己的** Mutter 做 `PowerSaveMode 1→0`（`setpriv` 切到该
  uid，走 `/run/user/<uid>/bus`），等价于按两次电源键；
- 治愈后 4 s 再采一次 CRC 写日志；
- 开机后 90 s 内不动手（交给 `tb-display-heal`，避免两个服务同时 DPMS）；
- 另一个 shell 刚起 15 s 内不动手（避免登录时把 greeter 的显示打掉）；
- DPMS 关着 / 背光关着 / 读不到帧时**不动作**——正常熄屏、挂起不会误触发。

`tb-display-watch --check` 可以立刻采一次当前会话作为人工校验。

#### 6.2.1 盲区与修法（2026-11-20，greeter 黑屏漏治）

2026-11-20 07:27 注销后 greeter 黑屏，看护**全程没有动手**：黑屏期间 CRC
一条都读不到（第二成因=合成器画黑帧后主平面冻结，只有 cursor 平面在翻，
CRC 引擎捕获不到任何帧），而「读不到」被当成健康放行。且**健康空闲桌面
同样读不到**（06:55 的正常会话从头到尾也是读不到）——CRC 在原理上区分不了
「冻结黑」和「健康空闲」，检测路线走不通。

修法：**不再依赖检测**。每个新 gnome-shell 出现 10 s 后无条件做一次
`PowerSaveMode 1→0`（等价于用户手按电源键，完整 modeset 必治第二成因），
一个会话只做一次；跳过条件：开机 90 s 内（归 tb-display-heal）、响应式治愈
已做过、DPMS 已 Off 或背光没亮、另一个 shell 刚起 15 s 内、服务启动时已存在
的会话（避免服务重启给它们白白闪屏）。代价：每次注销→greeter、登录→会话
开始后约 10 s 屏幕闪一下（用户本来就要手动按电源键，现在自动化了）。

**资源开销（2026-11-19 21:10 实测 + 优化）**：第一版每轮都盲扫 `/proc`（本机 349
个进程，每个 open+read 一次 comm）来发现新 shell，1 Hz 下白白吃掉
**~2.4 % 的一个核**（60 s 里 147 个 tick）。现在改成**只探本轮新出现的 PID**、
已确认的 shell 信息缓存复用、每 30 s 做一次全量重扫兜底 PID 复用，实测降到
**0.2–0.3 % 一个核**（八核合计约 0.04 %）、RSS 约 19 MB、每秒 1 次唤醒。
采样窗口（新会话前 70 s）之外它只做这件事，不碰 DRM/debugfs。

### 6.3 实测复现 + 自动治愈（2026-11-19 20:12，注销实测）

按用户同意做了真实注销测试（GNOME SessionManager.Logout），greeter 这一轮
**确定性地黑屏**，看护在 5 秒内自动治好了：

```
20:12:51  新 shell: pid=44670 uid=60581 mode=gdm          ← gdm-greeter 的 uid 每个会话都变
20:12:53  t=2s  CRC 0x000155dd 0x00000000 0x00000000（1 帧 全黑） dpms=On bl_power=0
20:12:55  t=4s  CRC 0x000155e2 0x00000000 0x00000000（1 帧 全黑） dpms=On bl_power=0
20:12:57  t=6s  CRC 0x000155e7 0x00000000 0x00000000（1 帧 全黑） dpms=On bl_power=0
20:12:57  mode=gdm 连续 3 次全黑（背光在、DPMS On）→ 做 DPMS 循环
20:12:59  DPMS 1→0 结果：off=True on=True
20:13:02  治愈后：CRC 0xd1d8ab39 0xab6e33d5（1 帧） → 画面已恢复
```

同一时刻 gnome-shell[44670] 在 20:12:53 记 `Page flip failed: drmModeAtomicCommit:
无效的参数`，之后 CRC 全是零——**greeter 的第一次提交失败后，扫出去的就是黑帧，
没有任何后续重画**；DPMS 关/开（完整 modeset）立刻恢复。登录后的用户会话
（pid=46023）同一轮 t=2s 起 CRC 就非零，没有再黑。

结论：§1 的病根在**每个新会话**上都会出现，greeter 这次是 100% 复现；
会话级看护是有效的（greeter 的 `/run/user/60581/bus` 也能做 PowerSaveMode）。
根因（第一个原子提交为什么 EINVAL、mutter 失败后为什么不重排 modeset）仍未定位，
需要 `drm.debug=0x14` 或 mutter 补丁，属于下一步。

### 6.5 根因（2026-11-19 20:35 用 LD_PRELOAD 抓到失败提交的原文）

用 `tools/tb-drm-dump.c`（hook `ioctl(DRM_IOCTL_MODE_ATOMIC)`，只在 gnome-shell 里、
只在 ioctl 返回 EINVAL 时打印）挂到 greeter 会话上，抓到了被拒绝的提交：

```
[drm-dump] ATOMIC FAIL errno=22 (Invalid argument) flags=0x201 NONBLOCK FLIP_EVENT objs=2
[drm-dump]   obj=43  props=12: ... 18=259 21=253 48=1     ← 主 plane（FB 259 → CRTC 253）
[drm-dump]   obj=253 props=1:  29=260                     ← CRTC 253 的 prop 29 = GAMMA_LUT，blob 260
gnome-shell: Page flip failed: drmModeAtomicCommit: 无效的参数
```

即：**mutter 把 CRTC 的 gamma LUT 和会话第一帧的 page flip 打在同一个提交里，
但没有带 `DRM_MODE_ATOMIC_ALLOW_MODESET`（flags=0x201）**。内核侧：

- `msm_atomic_check()` → `dpu_kms_check_mode_changed()` →
  `dpu_crtc_check_mode_changed()`：DPU 的 DSPP（颜色管理 LUT 所在硬件块）
  **只在 modeset 时加入拓扑**，所以 `dpu_crtc_state_needs_dspp(old) != new`
  （旧状态没有 LUT、新状态有 LUT）时置 `new_crtc_state->mode_changed = true`；
- `drm_atomic_check_only()` 最后检查 `!state->allow_modeset` 且 CRTC 需要 modeset，
  直接返回 `-EINVAL`，日志 `[CRTC:253:crtc-0] requires full modeset`；
- mutter 的 `swap_buffer_result_feedback()` 只记警告、把这一帧标记 discarded
  并 `clear_posted_fb()`，**不会重排 modeset**，也不会重发这一帧。

为什么有的会话黑了有的没黑：被丢掉的是"第一帧内容 + 首次 LUT 应用"那个提交时，
屏幕上最后扫出去的还是黑 buffer；如果场景之后没有 damage（greeter 是静态的），
mutter 不再渲染 → 一直黑；用户会话有登录动画/持续 damage，通常还能画回来。
这也解释了"单条 flip failed 不一定黑"（20:33 的 greeter 就失败了但画面正常）。

触发 LUT 的源头是会话侧的颜色管理（gsd-color/shell 给 CRTC 下发 gamma），
每次新 mutter 会话都会发生；内核在上一会话退出后 CRTC 的 LUT 已归 0，
所以新会话第一次 LUT 一定是 0→有，必然触发这个 DPU 规则。

**可直接复现**：在任意运行的会话里用
`DisplayConfig.SetCrtcGamma` 设一个 LUT（见下面的 `tb-set-gamma.py` 思路），
下一次原子提交立刻报 `Cursor update failed: ... 无效的参数`，且 `GAMMA_LUT` 保持 0。

### 6.6 修法选项

| 方案 | 做法 | 代价 |
| --- | --- | --- |
| A. 内核（msm/dpu）| `msm_atomic_check()` 在 `check_mode_changed()` 之后，若 DPU 因 DSPP 拓扑变化置了 `mode_changed`，就同步置 `state->allow_modeset = true`（与现有 CTM 特例同一位置），让这次提交做一次真 modeset | 需要重编 msm 模块并重启；LUT 首次下发时会闪一下（本就等价于一次 modeset） |
| B. mutter | 含 CRTC gamma/CTM 的 KMS update 以 ALLOW_MODESET 提交 | 需要重编 mutter，升级会被覆盖 |
| C. 现状 | 保留 `tb-display-watch`：greeter 黑屏约 5 s 后自动 DPMS 治愈 | 治标，每次注销都会黑一下再自己亮 |

方案 A 是唯一能同时修掉 greeter 和用户会话、且不依赖补丁维护的根因修法；
落地前需要按内核构建流程先把树里的 144Hz 板级补丁反向 apply（见内核笔记），
再 `make LLVM=1 ARCH=arm64 modules` 只换 msm 模块。

### 6.8 内核补丁 A 已实施（2026-11-19 20:39），以及它没解决的部分

按方案 A 打了 `patches/0001-dpu-allow-modeset-for-forced-modeset.patch`：
`dpu_kms_check_mode_changed()` 里若 `dpu_crtc_check_mode_changed()` 把 CRTC 置成
需要 modeset，就同步 `state->allow_modeset = true`。重编 `msm.ko`（vermagic
`7.2.6-tb710fu SMP preempt mod_unload aarch64`，旧模块备份在
`/var/backups/tb710fu-msm-20261119-203845/`），`depmod -a` 后重启。

**验证到的效果**：

- 会话启动不再有 `Page flip failed: ... 无效的参数`（本 boot 0 条）；
- CRTC `GAMMA_LUT` 正常落地（`0x102`→`0x107`），颜色管理不再被静默丢弃；
- 正常会话里手动 `SetCrtcGamma` 不再报错。

**没有解决的部分（重要）**：黑屏还在，而且和 EINVAL 无关。打补丁后实测：

| 场景 | EINVAL | 结果 |
| --- | --- | --- |
| 开机自动登录（20:39）| 无 | 正常 |
| shell 崩溃后的 greeter（20:40）| 无 | 黑（CRC 全零）|
| `systemctl restart gdm` + 自动登录（20:41）| 无 | 用户会话黑 |
| 干净注销后的 greeter（20:44）| 无 | 黑 |
| 手动登录（20:46）| 无 | 黑 |

即：**即使提交不再被拒，会话启动后 mutter 仍会先扫出全黑帧，然后帧计数冻住
（`total_framecount` 不再增长），只有一次完整 modeset（DPMS 1→0）才恢复**。
黑屏期间 CRTC 的 mixer/plane/fb 配置与恢复后完全一样（只是 fb id 不同），
说明不是扫描卡住、也不是 mixer 配置错，而是**合成器画出来的就是黑帧**，
随后帧时钟停摆。这条和 EINVAL 是两件事，根因仍未定位。

**下一次取证建议**：给 shell 单元加 `Environment=MUTTER_DEBUG=frame-clock,kms`
再注销一次，看帧时钟在启动时停在哪个状态（是等 flip 完成，还是 damage 为空）。
补丁本身可以保留（它修的是真实存在的信息丢失），也可以按需回滚：

```sh
cp /var/backups/tb710fu-msm-20261119-203845/msm.ko \
   /usr/lib/modules/7.2.6-tb710fu/kernel/drivers/gpu/drm/msm/msm.ko
depmod -a 7.2.6-tb710fu
```

已知 mutter 51 的另一个坑（本次测试踩到）：`DisplayConfig.SetCrtcGamma` 传**空**
数组会段错误（`meta_gamma_lut_copy_to_size`），所以别用空 LUT "清空 gamma"。

### 6.9 2026-11-19 晚：继续排查黑屏本身（排除了多个方向）

打完内核补丁后，用 `MUTTER_DEBUG=kms`（release 版可用，但非常啰嗦：约 2.6 万行/分钟）
+ DPU CRC 继续追黑屏，逐个排除：

| 假设 | 试验 | 结论 |
| --- | --- | --- |
| EINVAL 丢帧导致 | 补丁后 5 次会话启动 | 排除，无 EINVAL 照样黑 |
| tb-* 扩展（rotate/als/volume/osd…）| 移走全部 tb-* 扩展后重启 greeter | 排除，照样黑 |
| gamma LUT 内容（黑表）导致 | 下 identity 1024 项 LUT、读回 CRTC 状态 | 排除；DSPP 根本不在当前拓扑里，LUT 未被硬件使用 |
| 扫描卡在旧 fb / mixer 配置错 | 黑屏与恢复后的 `crtc-0/status` 对比 | 排除；mixer/plane/ctl 完全一样，只有 fb id 不同 |
| GPU hang / ECC | dmesg | 无 GPU/fault 记录 |

现在的证据指向：**黑屏期间 mutter 明明在读、在提交**（`MUTTER_DEBUG=kms` 能看到
damage clip、`Posting primary plane composite update`、page flip callback），
但扫出来的每一帧 CRC 都是 0，连它自己重画的顶栏/时钟区域也是 0 —— 也就是
**合成器画进 buffer 的内容就是黑的（渲染/缓冲交接失败，但没有报错）**；
一次完整 modeset 会重建 buffer，之后就正常。属于 mutter/EGL-GBM 或 DPU 缓冲
交接层面的问题，不是 GNOME 逻辑。要继续需要给 mutter 加渲染/帧时钟侧日志
（或重编 mutter），已超出本包范围。

**顺带发现两个 bug**（未修）：

1. mutter 51 在会话启动时下发的是 **33 项（264 字节）的 gamma LUT**，而 CRTC 的
   `GAMMA_LUT_SIZE=1024`（`MUTTER_DEBUG=kms` 里写的是 `size: 1024`，实际 blob 只有
   264 字节）；
2. 内核 `drm_property_replace_blob_from_id()` 对 GAMMA_LUT 只检查 **max_size**
   （`elem_size * lut_size`），不检查精确长度，所以 264 字节的 blob 被接受；
   一旦 DSPP 进入拓扑，DPU 会按 1024 项去读这个 264 字节的 blob（越界读 7.7KB）。
   建议内核改成 `expected_size` 精确校验（或 DPU 侧检查）。

### 6.10 验证方法

注销一次，然后：

```sh
cat /var/log/tb-display-watch.log
```

正常应看到 greeter 的 pid/uid、若干条非零 CRC（`t=2s … 70s`）、
`shell pid=… 退出`，再是登录后用户会话的一组。若某次黑屏，日志会是
`CRC 0x00000000 0x00000000 0x00000000 全黑` 连续三行，紧跟
`→ 做 DPMS 循环` 和 `治愈后：…`。

## 7. 文件

| 路径 | 说明 |
| --- | --- |
| `files/usr/local/sbin/tb-display-heal` | 自愈脚本（开机）|
| `files/etc/systemd/system/tb-display-heal.service` | 自愈服务（oneshot，开机跑一次）|
| `files/usr/local/sbin/tb-display-watch` | 会话级看护（greeter / 登录，常驻）|
| `files/etc/systemd/system/tb-display-watch.service` | 会话级看护服务 |
| `tools/tb-drm-dump.c` | 诊断用 LD_PRELOAD：只打印被内核 EINVAL 拒绝的原子提交（flags + 每个 obj/prop/value），`cc -O2 -fPIC -shared -o /usr/local/lib/libtb-drm-dump.so tools/tb-drm-dump.c -ldl`，临时加进 shell 的 `LD_PRELOAD` 使用 |
| `files/usr/local/sbin/tb-drm-debug` | 取证窗口脚本 |
| `files/etc/systemd/system/tb-drm-debug.service` | 取证服务（临时）|
| `install.sh` | 安装/校验（sha256、语法、enable 状态、journal 游标）|
| `SHA256SUMS` | 校验清单 |
