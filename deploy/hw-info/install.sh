#!/bin/sh
# deploy/hw-info — GNOME「设置 → 系统 → 关于」页硬件信息修复（无刷机、可回滚）
#
# 两个症状都来自用户态，与内核/固件无关：
#
# 1) Processor 为空
#    gnome-control-center 51 的 about 页（panels/system/about/cc-about-page.c
#    get_cpu_info()）用 libgtop 的 glibtop_get_sysinfo() 遍历 /proc/cpuinfo，
#    只认 "model name"/"cpu"/"Processor"/"Model Name" 这四个键。aarch64 的
#    cpuinfo 一个都没有（只有 "CPU implementer"/"CPU part"），于是这一行空着。
#    修法：给 libgtop 打补丁，用 MIDR（implementer/part）合成 "model name"。
#
# 2) Graphics 显示 FD750
#    关于页先问 gnome-session 的 Renderer（本机为空），再退回
#    /usr/lib/gnome-control-center-print-renderer（EGL 取 GL_RENDERER）。
#    Mesa 的 freedreno 驱动报的是内部代号 FD750。修法：把帮助程序换成一层
#    wrapper，真程序放到同目录 .orig，只把 FD750 翻成 "Qualcomm Adreno 750"。
#
# 顺带：libgtop 从 2.41.3 升级到 2.41.4 后 soname 变成 libgtop-2.0.so.11.1.1，
# 旧包 deploy/libgtop-cpu-holes 的补丁文件（11.1.0）已失效，系统监视器"只有
# CPU1 有数据"的分核 bug 回来了（实测 ncpu=0）。本包重建同一个库，把
# check_cpu_line() 的洞修复一起带上（见 cpu-holes.patch）。
#
#   ./install.sh             安装（在平板上以 root 运行）
#   DRY_RUN=1 ./install.sh   只打印动作
#   DESKTOP_USER=alarm       指定验证用的桌面用户（默认 alarm）

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR="$PKG_DIR/files"
BACKUP_ROOT=/var/backups/tb710fu-hw-info
STAMP=$(date +%Y%m%d-%H%M%S)
BACKUP_DIR=$BACKUP_ROOT/$STAMP
DRY=${DRY_RUN:-0}
DESKTOP_USER=${DESKTOP_USER:-alarm}

LIB=/usr/lib/libgtop-2.0.so.11.1.1
HELPER=/usr/lib/gnome-control-center-print-renderer
HELPER_ORIG=$HELPER.orig
VERIFY=/usr/local/bin/tb-hwinfo-verify
GRAPH_VERIFY=/usr/local/bin/tb-libgtop-cpu-verify

say() { printf '%s\n' "$*"; }
die() { say "错误: $*"; exit 1; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

[ "$(id -u)" = 0 ] || die "请用 root 运行（ssh root@… 后执行）"

say "== 1/5 校验包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) && say "  SHA256SUMS 全部通过"

say "== 2/5 libgtop（处理器名称 + 分核洞修复） =="
if [ -e "$LIB" ] && cmp -s "$FILES_DIR$LIB" "$LIB"; then
    say "  up-to-date: $LIB"
else
    if [ -e "$LIB" ]; then
        run mkdir -p "$BACKUP_DIR"
        run cp -a "$LIB" "$BACKUP_DIR/"
        say "  backup: $LIB -> $BACKUP_DIR/"
    fi
    run install -Dm755 "$FILES_DIR$LIB" "$LIB"
    run ldconfig
    say "  installed: $LIB (ldconfig done)"
fi

say "== 3/5 print-renderer wrapper（显卡名称） =="
if cmp -s "$FILES_DIR$HELPER" "$HELPER"; then
    say "  up-to-date: $HELPER"
else
    [ -e "$HELPER" ] || die "$HELPER 不存在（gnome-control-center 没装？）"
    run mkdir -p "$BACKUP_DIR"
    run cp -a "$HELPER" "$BACKUP_DIR/gnome-control-center-print-renderer.dist"
    # .orig 缺失、或 pacman 升级后帮助程序变了 → 刷新 .orig
    if [ ! -e "$HELPER_ORIG" ] || ! cmp -s "$HELPER" "$HELPER_ORIG"; then
        run cp -a "$HELPER" "$HELPER_ORIG"
        say "  真帮助程序已保存: $HELPER_ORIG"
    fi
    run install -Dm755 "$FILES_DIR$HELPER" "$HELPER"
    say "  installed: $HELPER (wrapper)"
fi

say "== 4/5 验证工具 =="
run install -Dm755 "$FILES_DIR$VERIFY" "$VERIFY"
run install -Dm755 "$FILES_DIR$GRAPH_VERIFY" "$GRAPH_VERIFY"
say "  installed: $VERIFY"
say "  installed: $GRAPH_VERIFY"

say "== 5/5 验证（按 gnome-control-center 的原算法复现两行） =="
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过验证"
    exit 0
fi

fail=0

# 分核洞修复：ncpu 必须 > 0，且没有无数据的槽位
gout=$("$GRAPH_VERIFY" 2>/dev/null) || fail=1
printf '%s\n' "$gout" | sed 's/^/  /'
printf '%s\n' "$gout" | grep -q "ncpu=[1-9]" || { say "  错误: libgtop ncpu 仍为 0"; fail=1; }
printf '%s\n' "$gout" | grep -q "busy%=-1.0" && { say "  错误: 有槽位无数据"; fail=1; }

# 处理器 / 显卡（需要桌面会话环境才能跑 EGL）
DUID=$(id -u "$DESKTOP_USER" 2>/dev/null || echo 1000)
SESS_ENV="XDG_RUNTIME_DIR=/run/user/$DUID WAYLAND_DISPLAY=wayland-0 DISPLAY=:0 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$DUID/bus"
if [ -S "/run/user/$DUID/bus" ]; then
    hout=$(sudo -u "$DESKTOP_USER" env $SESS_ENV "$VERIFY" 2>/dev/null) || true
    printf '%s\n' "$hout" | sed 's/^/  /'
    printf '%s\n' "$hout" | grep -q "Processor: Cortex-" || { say "  错误: Processor 行没有核心名"; fail=1; }
    case $hout in
    *"Graphics:  Qualcomm Adreno 750"*) : ;;
    *"Graphics:  FD750"*) say "  错误: Graphics 仍是 FD750"; fail=1 ;;
    *) say "  警告: 无法在当前环境验证 Graphics 行（需图形会话）" ;;
    esac
else
    say "  警告: 没找到 /run/user/$DUID/bus，跳过关于页实机验证"
    say "  可稍后在桌面终端运行: $VERIFY"
fi

if [ "$fail" = 1 ]; then
    say ""
    say "存在失败项，见上方输出。"
    exit 1
fi

say ""
say "完成。请完全关闭并重新打开「设置 → 系统 → 关于」查看（旧进程缓存了 libgtop 数据）。"
say "预期："
say "  处理器: Cortex-A720 × 4 Cortex-A520 Cortex-X4（顺序由 GNOME 的哈希决定）"
say "  显卡:   Qualcomm Adreno 750"
say ""
say "回滚："
say "  cp $BACKUP_DIR/libgtop-2.0.so.11.1.1 $LIB && ldconfig"
say "  cp $HELPER_ORIG $HELPER"
say "  （或 pacman -S libgtop gnome-control-center 重装官方包）"
say "  注意：pacman 升级 libgtop/gnome-control-center 会覆盖本修复，之后重跑本安装器。"
