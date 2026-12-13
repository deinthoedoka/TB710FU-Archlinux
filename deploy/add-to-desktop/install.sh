#!/bin/sh
# TB710FU：应用图标菜单「添加到桌面/从桌面移除」开关（2026-11-19）
#
# 背景：用户要"应用列表里的程序拖到桌面建快捷方式"。排查结论：GNOME 51
# 的 shell DND 是纯合成器内部实现（js/ui/dnd.js 无 mime 载荷、不跨进程），
# 拖拽到不了桌面（DING 是 Wayland 客户端），总览全屏时桌面也不可见；
# 上游 GNOME/DING 均无此功能。桌面快捷方式的真实载体是把 .desktop 拷进
# ~/桌面，DING 自动渲染成启动器。
#
# 做法：装 shell 扩展 add-to-desktop@tb710fu.local，monkey-patch
# AppMenu.prototype.setApp/open，在应用图标菜单（网格长按/右键、Dock 右键）
# 的「固定到快速启动」后面加一个开关项。不改任何系统二进制。
#
# 扩展只在 shell 启动时扫描，装完必须注销重登（GDM 已开 alarm 自动登录）。
# 本脚本不会自己注销。
#
#   ./install.sh                 安装 + 启用（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh       只打印动作
#
# 卸载：./uninstall.sh（同样要注销重登一次）

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
UUID=add-to-desktop@tb710fu.local
EXT_ROOT=/usr/share/gnome-shell/extensions
DST=$EXT_ROOT/$UUID
BK_ROOT=/var/backups/tb710fu-add-to-desktop
TS=$(date +%Y%m%d-%H%M%S)
TUSER=alarm
TUID=1000
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

as_user() {
    runuser -u "$TUSER" -- env \
        XDG_RUNTIME_DIR=/run/user/$TUID \
        DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$TUID/bus \
        "$@"
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行（ssh root@… 后执行）"; exit 1; }

say "== 1/4 校验包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) \
    || { say "  错误: 包校验失败"; exit 1; }
say "  SHA256SUMS 全部通过"

say "== 2/4 确认 shell 版本 =="
ver=$(gnome-shell --version 2>/dev/null || true)
case "$ver" in
    *" 51."*) say "  ok  $ver" ;;
    *) say "  WARN 当前是 '$ver'，本扩展按 GNOME Shell 51 的内部结构编写" ;;
esac

say "== 3/4 安装 shell 扩展 =="
SRC=$FILES_DIR$EXT_ROOT/$UUID
if [ -d "$DST" ]; then
    run install -d -m755 "$BK_ROOT/$TS"
    run cp -a "$DST" "$BK_ROOT/$TS/$UUID"
    run rm -rf "$DST"
    say "  旧扩展已备份到 $BK_ROOT/$TS/$UUID"
fi
run install -d -m755 "$DST"
run cp -a "$SRC/." "$DST/"
say "  已安装到 $DST"

say "== 4/4 启用 + 校验 =="
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过 gsettings 与校验"
    exit 0
fi

cur=$(as_user gsettings get org.gnome.shell enabled-extensions 2>/dev/null || echo "[]")
case "$cur" in
    *"$UUID"*) say "  已启用 $UUID" ;;
    *)
        case "$cur" in
            "@as []"|"[]") cur="['$UUID']" ;;
            *) cur="${cur%]}"; cur="$cur, '$UUID']" ;;
        esac
        as_user gsettings set org.gnome.shell enabled-extensions "$cur"
        say "  加入 enabled-extensions"
        ;;
esac

fail=0
if [ -f "$DST/metadata.json" ] && [ -f "$DST/extension.js" ]; then
    say "  ok  扩展文件已就位"
else
    say "  FAIL 扩展文件缺失"; fail=1
fi
if as_user gsettings get org.gnome.shell enabled-extensions 2>/dev/null | grep -q "$UUID"; then
    say "  ok  enabled-extensions 含 $UUID"
else
    say "  FAIL enabled-extensions 里没有 $UUID"; fail=1
fi
if as_user gsettings get org.gnome.shell disable-user-extensions 2>/dev/null | grep -q false; then
    say "  ok  disable-user-extensions = false"
else
    say "  FAIL disable-user-extensions 不是 false（总闸被关，见 tb710fu-gnome-extensions-all-off 教训）"; fail=1
fi

# 运行中的 shell 是否已经认识这个扩展？GetExtensionInfo 对未知 uuid 返回空字典，
# 退出码是 0，所以只能看输出里有没有 state 字段。
info=$(as_user gdbus call --session -d org.gnome.Shell.Extensions \
    -o /org/gnome/Shell/Extensions \
    -m org.gnome.Shell.Extensions.GetExtensionInfo "$UUID" 2>/dev/null || true)
case "$info" in
    *"'state'"*)
        st=$(printf '%s\n' "$info" | grep -o "'state': <[0-9]*" | grep -o '[0-9]*$' | head -1)
        say "  运行中的 shell 已认识扩展，state=${st:-?}（1=ACTIVE）"
        ;;
    *)
        say "  运行中的 shell 还不认识这个扩展 —— 正常，需要注销重登"
        ;;
esac

[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say ""
say "完成。现在注销重登（或重启）一次，扩展才会被 shell 加载。"
say "之后：应用列表里长按（或右键）任意图标 → 菜单里有「添加到桌面」；"
say "桌面上已有它的快捷方式时同一项变成「从桌面移除」。Dock 右键同样有效。"
