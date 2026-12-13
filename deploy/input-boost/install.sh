#!/bin/sh
# TB710FU 输入加速（触摸抬 CPU+GPU 频率）2026-11-19
#
# 本包取代旧版 tb-gpu-boost（deploy/gpu，只抬 GPU）。服务名保持不变，
# 这样 tb-powerprofiles 的 set_boost（systemctl start/stop tb-gpu-boost）
# 无需改动，power-saver 模式依然能停掉本服务；本服务收到 SIGTERM 会
# 先把 CPU/GPU 频率回滚再退出。
#
#   ./install.sh        安装并校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
BK_ROOT=/var/backups/tb710fu-input-boost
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

say "== 2/4 安装 tb-gpu-boost（CPU+GPU 触摸加速）"
DST=/usr/local/bin/tb-gpu-boost
SRC=$FILES_DIR/usr/local/bin/tb-gpu-boost
if [ -f "$DST" ] && cmp -s "$SRC" "$DST"; then
    say "  未变化：$DST"
else
    if [ -f "$DST" ]; then
        run install -d -m755 "$BK_ROOT/$TS"
        run cp -a "$DST" "$BK_ROOT/$TS/tb-gpu-boost"
        say "  已备份：$DST -> $BK_ROOT/$TS/tb-gpu-boost"
    fi
    run install -D -m755 "$SRC" "$DST"
    say "  已安装：$DST"
fi

say "== 3/4 安装 service（内容不变则跳过）"
SDST=/etc/systemd/system/tb-gpu-boost.service
SSRC=$FILES_DIR/etc/systemd/system/tb-gpu-boost.service
if [ -f "$SDST" ] && cmp -s "$SSRC" "$SDST"; then
    say "  未变化：$SDST"
else
    if [ -f "$SDST" ]; then
        run install -d -m755 "$BK_ROOT/$TS"
        run cp -a "$SDST" "$BK_ROOT/$TS/tb-gpu-boost.service"
    fi
    run install -D -m644 "$SSRC" "$SDST"
    say "  已安装：$SDST"
fi

say "== 4/4 重启服务并校验"
run systemctl daemon-reload
# 旧进程收到 SIGTERM 会回滚频率；新进程启动时再把 GPU 下限收回 231MHz。
run systemctl restart tb-gpu-boost.service
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
    exit 0
fi
sleep 1
fail=0
systemctl is-active --quiet tb-gpu-boost.service \
    && say "  ok  服务 active" \
    || { say "  FAIL 服务未 active"; fail=1; }
if journalctl -b -u tb-gpu-boost.service --no-pager -o cat 2>/dev/null | grep -q "CPU policy"; then
    say "  ok  日志里有 CPU policy 信息"
else
    say "  FAIL 日志里没有 CPU policy 信息（守护可能没起来）"; fail=1
fi
gpu_min=$(cat /sys/class/devfreq/3d00000.gpu/min_freq 2>/dev/null || echo '')
[ "$gpu_min" = "231000000" ] \
    && say "  ok  GPU min_freq 已在最低档" \
    || say "  WARN GPU min_freq=$gpu_min（可能还在回落窗口内，非致命）"
[ -d /sys/devices/system/cpu/cpufreq/policy0 ] \
    && say "  ok  cpufreq policy 可见" \
    || { say "  FAIL 没有 cpufreq policy，无法抬 CPU 频"; fail=1; }
[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say
say "完成。触摸时 CPU 各 policy min_freq -> max、GPU -> 629MHz，松手后回落。"
say "回滚：cp -a $BK_ROOT/$TS/tb-gpu-boost /usr/local/bin/ && systemctl restart tb-gpu-boost"
