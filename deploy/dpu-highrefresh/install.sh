#!/bin/sh
# TB710FU 高刷解锁：让 DPU 接受 144Hz 模式（msm.ko 的两处时钟闸门）
#
# 面板侧（deploy/panel-144hz）已经能让面板按 144Hz 上电，但 KMS 里还是拿不到
# 144 的模式：上游 dpu_crtc_mode_valid() 用「mode->clock（含消隐）× 1.05 ÷ 2
# ≤ max_core_clk_rate」筛模式，144Hz 算出来 602 MHz，而本机 max_core_clk_rate
# 是 514 MHz（debugfs core_perf/max_core_clk_rate），模式被整个丢掉 → 连接器 0
# 个模式 → fbdev 报 "Cannot find any crtc or sizes"、mutter 没东西可上屏。
#
# 但 stock Android 的 DT 里 MDP OPP 表也是 200/325/375/514 MHz，vendor 就是用
# 这 514 MHz 跑 144Hz 的（有效像素需求 3200×2000×144÷2 = 460.8 MHz，11% 余量）。
# 本包只把这两处「超了就拒绝」在本机型上关掉，运行时时钟仍被 min() 夹在 514 MHz。
#
#   ./install.sh              安装/刷新（root，在平板上跑）
#   DRY_RUN=1 ./install.sh    只打印动作
#
# 幂等：内容相同不动；被覆盖的文件备份到 /var/backups/tb710fu-dpu-highrefresh/<ts>/
# 装完必须重启生效（msm 是模块，但 DRM 设备只在启动时 init）。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
MODREL=usr/lib/modules/$(uname -r)/kernel/drivers/gpu/drm/msm
MODNAME=msm.ko
MODDST=/$MODREL/$MODNAME
PANEL_CONF=/etc/modprobe.d/tb-panel-144hz.conf
BK_ROOT=/var/backups/tb710fu-dpu-highrefresh
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

say "== 1/4 校验 payload sha256"
if [ -f "$PKG_DIR/SHA256SUMS" ]; then
    run sh -c "cd '$PKG_DIR' && sha256sum -c SHA256SUMS --quiet"
else
    say "  没有 SHA256SUMS，拒绝安装" >&2
    exit 1
fi

say "== 2/4 安装文件"
install_file() {
    src=$1
    dst=$2
    mode=$3
    if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
        say "  未变化：$dst"
        return 0
    fi
    if [ -f "$dst" ]; then
        run install -d -m755 "$BK_ROOT/$TS$(dirname "$dst")"
        run cp -a "$dst" "$BK_ROOT/$TS$dst"
        say "  已备份：$dst -> $BK_ROOT/$TS$dst"
    fi
    run install -D -m"$mode" "$src" "$dst"
    say "  已安装：$dst"
}

install_file "$FILES_DIR/$MODREL/$MODNAME" "$MODDST" 644

say "== 3/4 depmod（$(uname -r)）"
run depmod -a "$(uname -r)"

say "== 4/4 校验"
problems=0
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
else
    vermagic=$(modinfo -F vermagic "$MODDST" 2>/dev/null | awk '{print $1}')
    if [ "$vermagic" = "$(uname -r)" ]; then
        say "  ok  vermagic = $vermagic"
    else
        say "  FAIL vermagic = '$vermagic'，内核是 $(uname -r)"
        problems=$((problems + 1))
    fi

    if cmp -s "$FILES_DIR/$MODREL/$MODNAME" "$MODDST"; then
        say "  ok  已安装模块与 payload 一致"
    else
        say "  FAIL 已安装模块与 payload 不一致"
        problems=$((problems + 1))
    fi

    say "  info 面板当前速率：$(awk -F'[= ]' '/^options/ {print $NF}' "$PANEL_CONF" 2>/dev/null)（来自 $PANEL_CONF）"
    say "       本包只放开 DPU 的模式过滤；默认 120Hz 下行为无变化"

    say "  --- 当前（未重启，仍是旧 msm.ko） ---"
    say "      max_core_clk_rate = $(cat /sys/kernel/debug/dri/*/debug/core_perf/max_core_clk_rate 2>/dev/null || echo '?')"
fi

if [ "$problems" -gt 0 ]; then
    say "完成，但有 $problems 个问题，先别重启，人工看一眼。"
    exit 1
fi

say ""
say "完成。重启后生效："
say "  reboot"
say ""
say "重启后验证："
say "  dmesg | grep 'driving 3200x2000'         # 当前速率（默认 120）"
say "  modetest -M msm -c | grep -A2 DSI-1      # 当前模式"
say "  grep -E 'dsi0(vco|pll_bit)_clk' /sys/kernel/debug/clk/clk_summary"
say "  dmesg | grep -c 'dsi_err_worker'         # 若 underflow 暴增说明 514MHz 不够"
say ""
say "回退："
say "  cp -a $BK_ROOT/$TS$MODDST $MODDST && depmod -a $(uname -r) && reboot"
say "  （要一起退刷新率，再把 $PANEL_CONF 改回 fps=120）"
