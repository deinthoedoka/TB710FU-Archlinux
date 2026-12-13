# TB710FU MTP 反复掉线 + umtprd 缺陷修复（2026-11-27）

依据：`~/桌面/umtprd-bug-report.md`（他人报告，终结版）+ `~/桌面/mtp-final-report.md`（11-23 结案报告）。

结论先行：**两份报告的核心判断都对，但都漏了一个更关键的层面 —— 修复没法持久化。**
11-23 那次 `disable tb-usb-ncm-watch` 之所以"没活过重启"，根因在镜像构建脚本里：
`build/install_payload.sh` 每次刷机都把这个看门狗重新 enable 一遍。只修平板＝下次刷机必然复发。

---

## 一、真机复现（不是纸上推演）

在平板 + 本机（Linux 主机）上做的 A/B：

| 步骤 | 操作 | 结果 |
|---|---|---|
| 基线 | `carrier=1`（Linux 有 cdc_ncm） | UDC `configured` 稳定，`mtp-detect` 正常 |
| 制造无载波 | `ip link set usb0 down`（模拟 Windows 无 NCM 驱动） | — |
| 46 秒后 | 看门狗开火 | journal: `08:10:49 usb0 no carrier while a600000.usb configured -> rebinding UDC` |
| 同一时刻 | umtprd | `08:10:49 incoming_packet : Read Error (-1)` |

**因果链实锤。** 这也解释了为什么在 Linux 主机上怎么测都没事、只有 Windows 会疯：
Linux 有 `cdc_ncm`，`carrier=1`，看门狗不进分支。

另外确认：`tb-usb-ncm-watch.service` 当时是 **enabled 且正在跑（PID 636）** ——
11-23 报告里的 `disable` 确实没生效（重启后复活）。

---

## 二、三个缺陷（第三个是本次新发现的）

| # | 缺陷 | 来源 | 是否在本机发作 |
|---|---|---|---|
| 1 | `deinit_usb_mtp_gadget()` 关闭端点后不把 `ep_handles[]` 置 `-1` | 报告 | 潜伏 |
| 2 | `select()` 返回 0（超时）被当成 disconnect | 报告 | 潜伏（该分支走不到，因为 `FUNCTIONFS_DISABLE` 会先把 `timeout` 清零） |
| 3 | **`SIGTERM` 优雅退出会卡死在 `futex_wait`，`systemctl stop` 永久挂住** | **本次现场抓到** | 实测触发过一次 |

### 缺陷 3 的现场证据

```
$ systemctl stop tb-mtp
  （60 秒后仍然）tb-mtp=deactivating   umtprd=632 仍在
$ ps -o stat,wchan -p 632
  Ssl   futex_wait
$ cat /proc/632/stack
  __futex_wait ← 主线程
$ ls /proc/632/task/
  632 umtprd(__futex_wait)   638 inotify_thread   （io_thread 已消失）
$ kill -9 632   # 只有 SIGKILL 解得掉
```

`deinit_usb_mtp_gadget()` 已经走完了（日志有 `uMTP Responder : Disconnected`），
卡在后面 `mtp_deinit_responder()` → `msgqueue_handler_deinit()` / `inotify_handler_deinit()`
里的 `pthread_join`，等一个已经自行退出的 worker。
**触发条件不确定**（后续连续 6 次 `systemctl stop` 都是 1 秒内干净退出），
所以不重构上游线程模型，改用 `KillSignal=SIGKILL` 绕开。

---

## 三、改了什么

### 3.1 umtprd 补丁（`tb710fu-ffs-ep0.patch`，基于 v1.10.1 = 平板当前版本）

只改 `src/usb_gadget.c`，4 处：

1. `deinit_usb_mtp_gadget()`：`close()` 后 `ep_handles[i] = -1`
2. `handle_ffs_ep0()` 循环开头：`usb_device < 0` 直接退出（堵死 EBADF 空转）
3. `select()` 返回 -1 时区分 `EINTR`（重试）/ `EBADF`（退出）/ 其他（记日志重试）
4. `select()` 返回 0：不再 `return`，改成继续等（超时 ≠ 断开）

顺手补了 `read()` 返回 -1 时区分 `EINTR`/`EAGAIN`（报告里提到但没列进"建议修复"的那条）。

版本串标成 `v1.10.1-tb710fu1`，一眼能认出装的是哪个。

编译：平板本地 `make -j6`（gcc 16.1.1），零 warning。
sha256 `40433ebf3927232011e87388187bdc03eb5d62a4e6c93b36ff4ce3340013ae8b`
（旧：`7710ddb4580765b016a5d905ea9f1a2d3f911c0c73e5e7f6f369719dd4d99778`）

### 3.2 gadget 改成 MTP-only

`configs/c.1` 里摘掉 `ncm.usb0`，只留 `ffs.mtp`；`functions/ncm.usb0` 一并 rmdir。
主机侧现在只剩 1 个接口（Imaging/MTP），NCM 彻底消失。

代价：**SSH 只剩 Wi-Fi**（本机走 `wlp1s0`，不受影响）。
收益：Windows 侧再没有任何"永远无载波"的接口，看门狗失去存在理由。

### 3.3 看门狗：三重下架

1. `systemctl disable --now tb-usb-ncm-watch`
2. 单元文件加 `ConditionPathExists=/etc/tb-usb-ncm-watch.allow`
   —— 即使有人手动 `systemctl start` 也会被拦住（实测：
   `skipped, unmet condition check ConditionPathExists=/etc/tb-usb-ncm-watch.allow`）
3. `install_payload.sh` 的 enable 列表里删掉它（**这是复发的真正源头**）

看门狗脚本本身保留（回滚用），但不再有任何路径能启动它。

### 3.4 开机竞态：等描述符就绪再绑 UDC

新单元 `tb-usb-mtp.service`（`Type=oneshot`）：
- 等 `/sys/class/udc` 出现（最多 30s）
- 轮询 `functions/ffs.mtp/ready == 1`（最多 30s）——**这是内核自己的"描述符已写入"标志**
- 只有 ready=1 才写 UDC

验证过的两个场景：

| 场景 | 期望 | 实测 |
|---|---|---|
| 已绑定 | 幂等退出 0，不动现场 | `gadget already bound to a600000.usb, leaving it alone`，rc=0 ✅ |
| ready=0（umtprd 没写描述符） | 拒绝绑定，返回 1，UDC 保持空 | `NOT binding the UDC`，rc=1，UDC 为空 ✅ |

补充：`PartOf=tb-mtp.service` —— umtprd 重启时连带重绑 UDC。
没有它会踩坑：oneshot + `RemainAfterExit` 在 tb-mtp 重启后仍是 active，
`systemctl start` 变 no-op，新的 umtprd 永远拿不到 UDC，主机什么都看不到。

实测 `systemctl restart tb-mtp`：PID 8453→8720，`tb-usb-mtp` 走 activating→active，
3 秒内 UDC 重新 `configured`，主机侧 MTP 可正常枚举。

---

## 四、验收

| 项 | 结果 |
|---|---|
| `umtprd` 版本 | `v1.10.1-tb710fu1` |
| UDC | `a600000.usb`，`state=configured` |
| `ffs.mtp ready` | 1 |
| config 内容 | `MaxPower bmAttributes ffs.mtp strings`（**无 ncm.usb0**） |
| functions | `ffs.mtp`（**无 ncm.usb0**） |
| ep0 持有 | 1 |
| CPU | **0.00%**（20 秒 0 tick 精确测量） |
| `wchan` | `do_select`（阻塞正常，非忙等） |
| 2.5 分钟稳定采样 | UDC 零跳变、PID 不变、`Disconnected` 零增长 |
| 看门狗 | `disabled` / `inactive`，手动 start 被 Condition 拦住 |
| 主机侧 | `bNumInterfaces=1`，仅 Imaging；`mtp-files` 枚举 **57438** 个文件 |
| `tb-mtp` 重启 | 自动重绑 UDC，MTP 恢复 |

⚠️ 注意：`ps -o pcpu` 显示 12~30%，那是**累计平均值**（含我枚举 5.7 万文件的开销），
会随时间单调稀释。真实瞬时占用用 `/proc/PID/stat` 的 tick 差测，是 0.00%。

---

## 五、回滚

备份全在平板 `/var/backups/tb710fu-mtp-20261127/`：

```
umtprd.orig          旧二进制 (sha 7710ddb4…)
tb-usb-ncm           旧 NCM 脚本
tb-usb-ncm-watch     旧看门狗脚本
tb-mtp-gadget        旧 gadget 准备脚本
tb-mtp.service       旧单元
tb-usb-ncm.service   旧单元
tb-usb-ncm-watch.service  旧单元
umtprd.conf          配置
enabled-state.txt    原始 enable 状态
```

回滚步骤：

```sh
B=/var/backups/tb710fu-mtp-20261127
systemctl disable --now tb-usb-mtp tb-mtp
pkill -9 -x umtprd
install -m755 $B/umtprd.orig  /usr/local/bin/umtprd
install -m755 $B/tb-usb-ncm   /usr/local/sbin/tb-usb-ncm
install -m755 $B/tb-mtp-gadget /usr/local/sbin/tb-mtp-gadget
install -m644 $B/tb-mtp.service /etc/systemd/system/
install -m644 $B/tb-usb-ncm.service /etc/systemd/system/
install -m644 $B/tb-usb-ncm-watch.service /etc/systemd/system/
install -m644 $B/umtprd.conf /etc/umtprd/
# 重建 gadget（含 ncm.usb0）
rm -f /sys/kernel/config/usb_gadget/g1/configs/c.1/ffs.mtp
rmdir /sys/kernel/config/usb_gadget/g1/functions/ffs.mtp
systemctl enable --now tb-usb-ncm tb-usb-ncm-watch
systemctl daemon-reload && reboot
```

⚠️ 回滚后 45 秒掉线会回来 —— 那是原设计行为。

---

## 六、改动的文件

平板（已生效）：
- `/usr/local/bin/umtprd` — 补丁版
- `/usr/local/sbin/tb-usb-mtp` — 新增，等就绪绑 UDC
- `/usr/local/sbin/tb-usb-mtp-unbind` — 新增，ExecStop 解绑
- `/usr/local/sbin/tb-mtp-gadget` — 改写，MTP-only
- `/etc/systemd/system/tb-mtp.service` — 改，`KillSignal=SIGKILL`
- `/etc/systemd/system/tb-usb-mtp.service` — 新增
- `/etc/systemd/system/tb-usb-ncm-watch.service` — 加 Condition 封死

镜像仓库（下次刷机不复发）：
- `distro-arch/tb710fu-archlinux/build/install_payload.sh` — enable 列表改为
  `tb-mtp tb-usb-mtp`，移除两个 ncm 单元
- `distro-arch/tb710fu-archlinux/build/rootfs/usr/local/bin/umtprd` — 新增 aarch64 补丁版
- `distro-arch/tb710fu-archlinux/build/rootfs/etc/umtprd/umtprd.conf` — 新增
- `distro-arch/tb710fu-archlinux/build/rootfs/usr/local/sbin/tb-{usb-mtp,usb-mtp-unbind,mtp-gadget}`
- `distro-arch/tb710fu-archlinux/build/rootfs/etc/systemd/system/tb-{mtp,usb-mtp}.service`
- `distro-arch/tb710fu-archlinux/build/rootfs/etc/systemd/system/tb-usb-ncm-watch.service` — 加 Condition

---

## 七、遗留（没做，需要时再说）

1. **上游缺陷 3（SIGTERM 卡死）没修代码**，只用 `KillSignal=SIGKILL` 绕开。
   真要修得看 `msgqueue_handler_deinit` / `inotify_handler_deinit` 的
   `pthread_join` 与 worker 取消状态——触发条件没复现，不值得盲改。
2. 两个上游缺陷值得报给 Viveris（补丁可直接用 `tb710fu-ffs-ep0.patch`）。
3. 若以后要恢复 USB 网络（NCM），必须同时：
   恢复 `ncm.usb0` in gadget + 恢复看门狗 + 给它加"曾经有过 carrier 才重绑"的智能判据。
   单纯 enable 看门狗会立刻复发 45 秒掉线。

---

## 八、复现补丁

`tb710fu-ffs-ep0.patch`（本目录）可直接套到上游 v1.10.1：

```sh
git clone https://github.com/Viveris/uMTP-Responder.git
cd uMTP-Responder && git checkout 85a26f4   # v1.10.1 基线
git apply /path/to/tb710fu-ffs-ep0.patch
make -j$(nproc)
```

补丁只改 `src/usb_gadget.c`，`git diff --stat` = `1 file changed, 52 insertions(+), 4 deletions(-)`。
