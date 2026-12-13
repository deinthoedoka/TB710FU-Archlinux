#!/bin/sh
# TB710FU 开机提速（userspace 关键路径）
#
# 2026-11-18 实测：graphical.target @9.35s 被 iio-sensor-proxy（tb-wait-sensors
# 前置等待 ~7.3s）和 tb-wifi（~4.4s）挡住。本包：
#   1. iio-sensor-proxy 去掉 ExecStartPre 前置等待，改 Restart=always 重试梯子
#      （tb-als-claim 监听 name owner，代理回来会重新 claim，不丢传感器 claim）；
#   2. tb-wifi 从 multi-user.target.wants 挪到 NetworkManager.service.wants
#      （After=NetworkManager 保持不变，NM 热插拔兜底）。
#
#   ./install.sh        安装并校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh
#
# 立即生效（无需重启）：下次开机 graphical.target 预计 9.3s -> ~6s。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
BK_ROOT=/var/backups/tb710fu-boot-speed
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }
run() {
    if [ "$DRY" = "1" ]; then say "  [dry-run] $*"; else "$@"; fi
}

say "== 1/4 校验 payload sha256"
if [ -f "$PKG_DIR/SHA256SUMS" ]; then
    run sh -c "cd '$PKG_DIR' && sha256sum -c SHA256SUMS --quiet"
else
    say "  没有 SHA256SUMS，拒绝安装" >&2
    exit 1
fi

say "== 2/4 安装 iio-sensor-proxy drop-in（去掉前置等待）"
DST=/etc/systemd/system/iio-sensor-proxy.service.d/tb-ordering.conf
if [ -f "$DST" ] && cmp -s "$FILES_DIR/etc/systemd/system/iio-sensor-proxy.service.d/tb-ordering.conf" "$DST"; then
    say "  未变化：$DST"
else
    if [ -f "$DST" ]; then
        run install -d -m755 "$BK_ROOT/$TS/etc/systemd/system/iio-sensor-proxy.service.d"
        run cp -a "$DST" "$BK_ROOT/$TS$DST"
        say "  已备份：$DST -> $BK_ROOT/$TS$DST"
    fi
    run install -D -m644 "$FILES_DIR/etc/systemd/system/iio-sensor-proxy.service.d/tb-ordering.conf" "$DST"
    say "  已安装：$DST"
fi

say "== 3/4 tb-wifi 移出 multi-user 关键路径"
OLD_WANT=/etc/systemd/system/multi-user.target.wants/tb-wifi.service
NEW_WANT=/etc/systemd/system/NetworkManager.service.wants/tb-wifi.service
UNIT_SRC=/etc/systemd/system/tb-wifi.service
if [ ! -e "$UNIT_SRC" ]; then
    UNIT_SRC=/usr/lib/systemd/system/tb-wifi.service
fi
if [ -e "$OLD_WANT" ]; then
    run rm -f "$OLD_WANT"
    say "  已移除：$OLD_WANT"
fi
if [ ! -e "$NEW_WANT" ]; then
    run install -d -m755 /etc/systemd/system/NetworkManager.service.wants
    run ln -s "$UNIT_SRC" "$NEW_WANT"
    say "  已建立：$NEW_WANT -> $UNIT_SRC"
else
    say "  未变化：$NEW_WANT"
fi

say "== 4/4 systemd reload + 校验"
run systemctl daemon-reload
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
    exit 0
fi
fail=0
if [ -r "$DST" ] && ! grep -q "^ExecStartPre=/usr/local/bin/tb-wait-sensors" "$DST"; then
    say "  ok  tb-ordering.conf 无前置等待"
else
    say "  FAIL tb-ordering.conf 仍含前置等待或缺文件"; fail=1
fi
sec=$(systemctl show -p RestartUSec --value iio-sensor-proxy.service 2>/dev/null)
[ "$sec" = "3s" ] && say "  ok  iio RestartUSec=$sec" || { say "  FAIL iio RestartUSec=$sec（期望 3s）"; fail=1; }
[ -e "$NEW_WANT" ] && say "  ok  tb-wifi -> NetworkManager.service.wants" || { say "  FAIL 缺 $NEW_WANT"; fail=1; }
[ ! -e "$OLD_WANT" ] && say "  ok  multi-user.target.wants 已无 tb-wifi" || { say "  FAIL $OLD_WANT 仍在"; fail=1; }
systemctl is-enabled tb-wifi.service >/dev/null 2>&1 && say "  ok  tb-wifi 单元仍启用" || say "  WARN tb-wifi is-enabled 异常（依赖 symlink，可忽略）"
[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say
say "完成。下次开机生效（graphical.target 预计 ~6s）。"
say "回滚：恢复 $BK_ROOT/$TS 里的备份 + ln -s tb-wifi 回 multi-user.target.wants"
