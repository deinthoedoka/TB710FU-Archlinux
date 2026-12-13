# bt-state — 蓝牙开关状态记忆（2026-11-17）

## 问题
每次开机蓝牙都自动打开，开关状态不记忆。

## 根因（三层叠加，全部实锤于设备）
1. `/etc/bluetooth/main.conf` `AutoEnable=true`（bluez 默认）→ bluetoothd 每次启动无条件给 hci0 上电。
2. `tb-rfkill-unblock.service` 开机无条件 `rfkill unblock bluetooth`（本意只是清软阻塞，不构成上电，但保留了它的清阻塞职责）。
3. `systemd-rfkill.service/.socket` 被 mask（11-06 修复：它把陈旧的 "WLAN blocked" 写回硬件、打掉在线 Wi-Fi，见 rfkill 软锁记录）。mask 是正确的、保留；被它顺带带走的"射频状态记忆"由本补丁接管。

## 方案（用户拍板：记忆上次状态）
- `AutoEnable=false`。
- `bluetooth.service` drop-in `ExecStop=/usr/local/sbin/tb-bt-state-save`：systemd 先跑 ExecStop 再杀 bluetoothd，此时适配器还在 D-Bus 上，把 `Powered` 写进 `/var/lib/tb-bt-state/power`（on/off）。查询失败（bluetoothd 死/晚关机 D-Bus 已走）→ 不动旧状态。
- `tb-bt-state-restore.service`（boot oneshot，After=bluetooth.service）：状态为 on → `busctl set-property ... Powered b true`，QCA 固件加载慢，最多重试 20s；off / 无状态文件 → 不动（AutoEnable=false 下默认就是关）。
- Wi-Fi 不受影响：NM 自己记忆 Wi-Fi enabled 状态。

## 设备部署
```sh
scp -r deploy/bt-state root@<ip>:/root/tb-bt-state
ssh root@<ip> 'bash /root/tb-bt-state/install.sh'
```
安装器幂等（cmp + /var/backups/tb710fu-bt-state/<stamp> 备份），并当场做一次 stop/start + restore 的全链路演练。

## 边界
- 状态快照只在 bluetooth.service 停止（含关机/重启）时落盘；进程异常死亡等场景回落到"上一次记录"。
- 只记忆 bluez `Powered`；直接用 `rfkill block bluetooth` 软阻塞的路径不经过 bluez，不在此记忆范围内（GNOME 快捷开关走 Powered，无影响）。

## 待办
- 进 ROM 镜像层（与 q6v5-handover、phantomkey-wake 等补丁同批进 image clean-rootfs/安装器），目前仅设备侧部署。
