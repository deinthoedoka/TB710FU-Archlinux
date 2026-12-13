#!/bin/sh
# TB710FU：DING 桌面触摸长按 = 右键菜单（2026-11-19）
#
# 背景：DING（桌面图标扩展 51.4.0-1）全部代码没有任何 LongPress 手势，
# 纯触摸设备上本来就没有任何途径打开桌面/图标菜单（右键=鼠标才有）。
# 本包给 desktopIconItem.js（图标）和 desktopGrid.js（空白区）各挂一个
# Gtk.GestureLongPress（touch-only），触发与右键完全相同的处理函数。
# 按住不动才触发；手指移动仍是 DragSource 拖拽（GTK 手势竞争仲裁，
# 同 Nautilus 做法）。
#
# 注意：直接替换 Arch 包 gnome-shell-extension-desktop-icons-ng 的两个
# 文件。DING 升级会覆盖本补丁（JS 无版本兼容层，届时需按新源码重做）。
# 原件备份在 /var/backups/tb710fu-ding-touch/。
#
#   ./install.sh                 安装（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh       只打印动作

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
APP_DIR=/usr/share/gnome-shell/extensions/ding@rastersoft.com/app
BK_ROOT=/var/backups/tb710fu-ding-touch
TS=$(date +%Y%m%d-%H%M%S)
MARKER='TB710FU: 触摸长按'
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行"; exit 1; }

say "== 1/4 校验包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) \
    || { say "  错误: 包校验失败"; exit 1; }
say "  SHA256SUMS 全部通过"

say "== 2/4 确认 DING 存在 =="
[ -d "$APP_DIR" ] || { say "  错误: 找不到 $APP_DIR"; exit 1; }
say "  ok  $APP_DIR"

say "== 3/4 安装修补文件 =="
fail=0
for f in desktopGrid.js desktopIconItem.js; do
    SRC=$PKG_DIR/files$APP_DIR/$f
    DST=$APP_DIR/$f
    if grep -q "$MARKER" "$DST" 2>/dev/null; then
        say "  $f 已打过补丁，跳过"
        continue
    fi
    run install -d -m755 "$BK_ROOT/$TS"
    run cp -a "$DST" "$BK_ROOT/$TS/$f"
    run cp "$SRC" "$DST"
    if grep -q "$MARKER" "$DST" 2>/dev/null; then
        say "  ok  $f（原件 -> $BK_ROOT/$TS/$f）"
    else
        say "  FAIL $f 替换后未见标记"; fail=1
    fi
done
[ "$fail" = 0 ] || { say "安装失败" >&2; exit 1; }

say "== 4/4 语法校验 =="
for f in desktopGrid.js desktopIconItem.js; do
    if gjs -m "$APP_DIR/$f" 2>&1 | grep -q SyntaxError; then
        say "  FAIL $f 语法错误"
        exit 1
    fi
    say "  ok  $f 解析通过（ImportError 属预期：裸 gjs 无 shell 资源）"
done

say ""
say "完成。DING 是 shell 登录时拉起的 gjs 进程，注销重登一次生效。"
