#!/bin/sh
# TB710FU Bluetooth power-state memory fix (2026-11-17) — no-reflash installer.
#
# Problem: Bluetooth was ON at every boot. Three layers forced it on:
#   1. bluez default AutoEnable=true — bluetoothd powers every adapter up at
#      startup unconditionally.
#   2. tb-rfkill-unblock.service unblocks bluetooth at boot (intended for the
#      systemd-rfkill soft-lock mitigation, not meant to force power-on, but
#      it clears any soft block that could keep the adapter down).
#   3. systemd-rfkill (the usual radio-state memory) is masked on this
#      device — deliberately: it re-applied a stale "WLAN blocked" state and
#      killed a live Wi-Fi link mid-session. The mask stays; its memory job
#      is replaced by this package.
#
# Fix: bluez AutoEnable=false + a small state store:
#   - bluetooth.service drop-in ExecStop -> tb-bt-state-save records the
#     adapter's Powered state to /var/lib/tb-bt-state/power at every stop
#     (incl. system shutdown, while bluetoothd is still alive).
#   - tb-bt-state-restore.service (boot oneshot) powers the adapter back on
#     when the saved state says "on". "off"/first boot stay off.
#   - tb-rfkill-unblock.service is left untouched: clearing soft blocks at
#     boot is still correct, and rfkill unblock does not power the adapter.
#
# Wi-Fi is unaffected: NetworkManager remembers its own enabled state.
#
# Baseline-agnostic like the other deploy/* packages: every target file is
# compared (cmp) first, only missing or differing files are replaced, and
# replaced ones are backed up under /var/backups/tb710fu-bt-state/<stamp>/.
# Safe to re-run.
#
#   ./install.sh              install (needs root, run on the tablet)
#   DRY_RUN=1 ./install.sh    print the actions without touching anything

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR="$PKG_DIR/files"
BACKUP_ROOT=/var/backups/tb710fu-bt-state
STAMP=$(date +%Y%m%d-%H%M%S)
BACKUP_DIR=$BACKUP_ROOT/$STAMP
STATE_FILE=/var/lib/tb-bt-state/power
MAIN_CONF=/etc/bluetooth/main.conf
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

place() {
    pkg=$1; target=$2; mode=$3
    if [ -e "$target" ] && cmp -s "$pkg" "$target"; then
        say "  up-to-date: $target"
        return 0
    fi
    if [ -e "$target" ]; then
        run mkdir -p "$BACKUP_DIR$(dirname "$target")"
        run cp -a "$target" "$BACKUP_DIR$target"
        say "  backup: $target"
    fi
    run install -Dm"$mode" "$pkg" "$target"
    say "  installed: $target"
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行（ssh root@… 后执行）"; exit 1; }

say "== 1/5 校验补丁包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) && say "  SHA256SUMS 全部通过"

say "== 2/5 安装文件（仅替换有差异的） =="
place "$FILES_DIR/usr/local/sbin/tb-bt-state-save" \
      /usr/local/sbin/tb-bt-state-save 755
place "$FILES_DIR/usr/local/sbin/tb-bt-state-restore" \
      /usr/local/sbin/tb-bt-state-restore 755
place "$FILES_DIR/etc/systemd/system/tb-bt-state-restore.service" \
      /etc/systemd/system/tb-bt-state-restore.service 644
place "$FILES_DIR/etc/systemd/system/bluetooth.service.d/tb-bt-state.conf" \
      /etc/systemd/system/bluetooth.service.d/tb-bt-state.conf 644

say "== 3/5 main.conf: AutoEnable=true -> false =="
if [ -e "$MAIN_CONF" ] && grep -q '^AutoEnable=true' "$MAIN_CONF"; then
    run mkdir -p "$BACKUP_DIR$(dirname "$MAIN_CONF")"
    run cp -a "$MAIN_CONF" "$BACKUP_DIR$MAIN_CONF"
    run sed -i 's/^AutoEnable=true$/AutoEnable=false/' "$MAIN_CONF"
    say "  backup + AutoEnable=false: done"
else
    say "  AutoEnable 已是 false 或 main.conf 缺失，跳过（安装器幂等）"
fi

say "== 4/5 激活 =="
run systemctl daemon-reload
if ! systemctl is-enabled --quiet tb-bt-state-restore.service 2>/dev/null; then
    run systemctl enable tb-bt-state-restore.service
fi
# Seed the state store from the current adapter state, so behaviour is
# continuous across this install (today's "on" survives the next reboot).
# Only when no state exists yet — never clobber a state the user toggled.
if [ ! -f "$STATE_FILE" ]; then
    if busctl get-property org.bluez /org/bluez/hci0 org.bluez.Adapter1 Powered 2>/dev/null | grep -q "^b true$"; then
        run mkdir -p /var/lib/tb-bt-state
        run printf 'on\n' > "$STATE_FILE"
        say "  seeded state: on (adapter is currently powered)"
    else
        say "  未发现已上电的适配器，不 seed —— 下次开机蓝牙保持关闭，开一次即开始记忆"
    fi
else
    say "  state file 已存在: $(cat "$STATE_FILE")，不覆盖"
fi
# restart (not start): bluetoothd must re-read main.conf (AutoEnable) and
# the drop-in. stop 会先跑 ExecStop 保存当前状态（第一次真实演练），
# start 后 AutoEnable=false 生效、适配器不自动上电。
run systemctl restart bluetooth.service
# 然后按刚保存的状态恢复 —— 等价于下次开机 restore 服务的完整路径。
run systemctl restart tb-bt-state-restore.service

say "== 5/5 验证 =="
AE=$(grep '^AutoEnable=' "$MAIN_CONF" || echo missing)
say "  main.conf: $AE"
[ "$AE" = "AutoEnable=false" ] || { say "  错误: AutoEnable 未变为 false"; exit 1; }
say "  保存的状态: $(cat "$STATE_FILE" 2>/dev/null || echo missing)"
NOW=$(busctl get-property org.bluez /org/bluez/hci0 org.bluez.Adapter1 Powered 2>/dev/null || echo unavailable)
say "  适配器 Powered: $NOW"
# 断言的是"状态记忆链路自洽"（文件记录与适配器实际状态一致），而不是具体的 on/off：
# 安装时蓝牙恰好是关的，ExecStop 正确地记成 off 同样是修复生效的证据。
case "$(cat "$STATE_FILE" 2>/dev/null)" in
    on)  [ "$NOW" = "b true" ]  || { say "  错误: 状态文件 on 但 Powered=$NOW"; exit 1; } ;;
    off) [ "$NOW" = "b false" ] || { say "  错误: 状态文件 off 但 Powered=$NOW"; exit 1; } ;;
    *)   say "  错误: 状态文件内容异常（ExecStop 演练失败）"; exit 1 ;;
esac
say "  tb-bt-state-restore: $(systemctl is-active tb-bt-state-restore.service) / $(systemctl is-enabled tb-bt-state-restore.service)"

say ""
say "完成。行为语义："
say "  关机/重启时记录蓝牙当前开关状态，下次开机自动恢复"
say "  异常场景：bluetoothd 查不到 -> 保留上一次记录的状态；首次无记录 -> 开机保持关闭"
say "  Wi-Fi 不受影响（NetworkManager 自己记忆 Wi-Fi 开关）"
