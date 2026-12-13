#!/bin/sh
# TB710FU 面板模块：144Hz（默认，可一条 modprobe 选项退回 120Hz）
#
# 为什么只换一个 .ko：这块屏（Novatek NT36532 方案，3200x2000 双 DSI + DSC）
# 在 vendor 固件里本来就支持 144Hz（stock dtbo 的 qcom,dsi-supported-dfps-list
# = <120 144 90 60 30>，并且有 144Hz 专用的上电序列），只是我们的面板驱动
# 只写死了一个 120Hz 模式。刷新率由面板 page 0x10 的 b2/b3 决定，只能在上电
# 序列里设置，所以做成模块参数 + 单一模式，运行中不切模式。
#
#   ./install.sh              安装/刷新（root，在平板上跑）
#   DRY_RUN=1 ./install.sh    只打印动作
#
# 幂等：内容相同的文件不动；被覆盖的文件备份到
# /var/backups/tb710fu-panel-144hz/<时间戳>/。
# 装完必须重启才生效（面板驱动只在 probe 时初始化）。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
MODREL=usr/lib/modules/$(uname -r)/kernel/drivers/gpu/drm/panel
MODNAME=panel-nt36532-wqhd-dual-dsi-dsc.ko
MODDST=/$MODREL/$MODNAME
CONF=/etc/modprobe.d/tb-panel-144hz.conf
BK_ROOT=/var/backups/tb710fu-panel-144hz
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
install_file "$FILES_DIR/etc/modprobe.d/tb-panel-144hz.conf" "$CONF" 644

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

    if modinfo -F parm "$MODDST" 2>/dev/null | grep -q '^fps:'; then
        say "  ok  模块带 fps 参数（当前选项：$(awk -F'[= ]' '/^options/ {print $NF}' "$CONF" 2>/dev/null)）"
    else
        say "  FAIL 模块没有 fps 参数（装错文件了？）"
        problems=$((problems + 1))
    fi

    if grep -q '^options panel_nt36532_wqhd_dual_dsi_dsc fps=' "$CONF" 2>/dev/null; then
        say "  ok  $CONF 已写好"
    else
        say "  FAIL $CONF 缺少 fps 选项"
        problems=$((problems + 1))
    fi

    # 模块哈希与 payload 一致（防止 install 中途被打断）
    if cmp -s "$FILES_DIR/$MODREL/$MODNAME" "$MODDST"; then
        say "  ok  已安装模块与 payload 一致"
    else
        say "  FAIL 已安装模块与 payload 不一致"
        problems=$((problems + 1))
    fi

    say "  --- 当前（未重启，仍是旧模块） ---"
    say "      $(modetest -M msm -c 2>/dev/null | awk '/DSI-1/{f=1} f && /#0/{print "modetest: " $2 " " $3 "Hz"; exit}')"
fi

if [ "$problems" -gt 0 ]; then
    say "完成，但有 $problems 个问题，先别重启，人工看一眼。"
    exit 1
fi

say ""
say "完成。重启后生效（面板驱动只在 probe 时初始化）："
say "  reboot"
say ""
say "重启后验证（默认 120）："
say "  modetest -M msm -c | grep -A2 DSI-1        # 应为 120.00"
say "  dmesg | grep 'driving 3200x2000'          # 面板驱动自报本次速率"
say "  grep -E 'dsi0(vco|pll_bit)_clk' /sys/kernel/debug/clk/clk_summary"
say "                                            # 120Hz 是 1132530175，144Hz 约 1359036xxx"
say ""
say "要试 144Hz（会花屏，见 README §4）："
say "  sed -i 's/^options .* fps=.*/options panel_nt36532_wqhd_dual_dsi_dsc fps=144 bpc=10/' $CONF"
say "  reboot"
say ""
say "回退到 120Hz（不用重装模块）："
say "  sed -i 's/^options .* fps=.*/options panel_nt36532_wqhd_dual_dsi_dsc fps=120/' $CONF"
say "  reboot"
say "彻底回退到 r25 原模块："
say "  cp -a $BK_ROOT/$TS$MODDST $MODDST && depmod -a $(uname -r) && reboot"
