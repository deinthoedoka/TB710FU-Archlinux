#!/bin/sh
# TB710FU Ubuntu-style GNOME desktop (2026-11-18) — left dock + desktop icons.
#
# Two pieces, both optional on stock GNOME:
#
# 1. Desktop icons — Ubuntu uses Desktop Icons NG (DING). Arch ships it as
#    gnome-shell-extension-desktop-icons-ng (51.4.0-1, matching Shell 51.1),
#    so this installer just pulls it from extra and turns off the special
#    icons (Home / Trash / mounted volumes) so the desktop shows exactly what
#    is in ~/桌面.
#
# 2. Left dock — Arch has no dash-to-dock package (only dash-to-panel, which
#    is a Windows-style taskbar).  Ubuntu's own ubuntu-dock@ubuntu.com entry
#    on extensions.gnome.org is a mock that does nothing when installed, so
#    this package ships upstream Dash to Dock v110 (declared compatible with
#    GNOME 45..51) and configures it with Ubuntu's defaults:
#      LEFT, full height, always visible (dock-fixed), 48 px icons,
#      Show Applications button at the bottom, running dots, dynamic
#      transparency, click = minimize-or-previews, no trash/mounts.
#    Dash to Dock's own schema defaults are bottom + autohide, hence every
#    key below is set explicitly.
#
# The extension and its GSettings schema are installed system-wide under
# /usr/share (same layout distro packages use), not into the user profile.
#
# IMPORTANT: GNOME Shell builds its extension list at startup and does not
# rescan.  Both extensions therefore only start working after a logout/login
# (GDM autologin is on, so it comes back by itself).  This installer reports
# whether the running shell already sees them and never logs you out.
#
#   ./install.sh              install + configure + report (root, on tablet)
#   DRY_RUN=1 ./install.sh    print actions only

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR="$PKG_DIR/files"
UUID=dash-to-dock@micxgx.gmail.com
DING=ding@rastersoft.com
EXT_ROOT=/usr/share/gnome-shell/extensions
SCHEMA_DIR=/usr/share/glib-2.0/schemas
DING_PKG=gnome-shell-extension-desktop-icons-ng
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

setk() {   # schema key value
    run as_user gsettings set "$1" "$2" "$3"
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行（ssh root@… 后执行）"; exit 1; }

say "== 1/6 校验包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) \
    || { say "  错误: 包校验失败"; exit 1; }
say "  SHA256SUMS 全部通过"

say "== 2/6 安装桌面图标扩展（DING，来自 extra）=="
if pacman -Q "$DING_PKG" >/dev/null 2>&1; then
    say "  已安装: $(pacman -Q "$DING_PKG")"
else
    run pacman -S --needed --noconfirm "$DING_PKG"
fi

say "== 3/6 安装 Dash to Dock 扩展（系统级）=="
src="$FILES_DIR/usr/share/gnome-shell/extensions/$UUID"
dst="$EXT_ROOT/$UUID"
srcver=$(sed -n 's/.*"version": *\([0-9][0-9]*\).*/\1/p' "$src/metadata.json" | head -1)
say "  包内版本: $srcver"
if [ -f "$dst/metadata.json" ] &&
   [ "$(sed -n 's/.*"version": *\([0-9][0-9]*\).*/\1/p' "$dst/metadata.json" | head -1)" = "$srcver" ]; then
    say "  $dst 已是同版本，跳过文件复制"
else
    run rm -rf "$dst"
    run mkdir -p "$EXT_ROOT"
    run cp -a "$src" "$dst"
    say "  已安装到 $dst"
fi
# e.g.o 的 zip 里 metadata.json 权限是 600，cp -a 会原样带过去；shell 以
# 普通用户身份扫描时需要可读，否则日志报 "Failed to load metadata.json: 权限不够"
# 且扩展被当成不存在。目录 755 / 文件 644 是与发行版包一致的权限。
run find "$dst" -type d -exec chmod 755 {} +
run find "$dst" -type f -exec chmod 644 {} +
say "  权限已归一（755/644）"
# GNOME 45+ 的 getSettings() 从 *扩展目录内* 的 schemas/gschemas.compiled 读设置
# （sharedInternals.js），e.g.o 的 zip 只带 xml。不编译就在启用时报
# "打开 .../schemas/gschemas.compiled 失败" 并进入 ERROR 状态。
run glib-compile-schemas "$dst/schemas"
say "  扩展内 schema 已编译"

say "== 4/6 安装 GSettings schema =="
schema=org.gnome.shell.extensions.dash-to-dock.gschema.xml
if [ -f "$SCHEMA_DIR/$schema" ] && cmp -s "$FILES_DIR$SCHEMA_DIR/$schema" "$SCHEMA_DIR/$schema"; then
    say "  schema 已是最新"
else
    run install -Dm644 "$FILES_DIR$SCHEMA_DIR/$schema" "$SCHEMA_DIR/$schema"
    run glib-compile-schemas "$SCHEMA_DIR"
    say "  已安装并编译 schema"
fi

say "== 5/6 写入 Ubuntu 风格设置 =="
say "  -- 左侧 dock（Dash to Dock）"
setk org.gnome.shell.extensions.dash-to-dock dock-position "'LEFT'"
setk org.gnome.shell.extensions.dash-to-dock extend-height true
setk org.gnome.shell.extensions.dash-to-dock autohide false
setk org.gnome.shell.extensions.dash-to-dock dock-fixed true
setk org.gnome.shell.extensions.dash-to-dock intellihide false
setk org.gnome.shell.extensions.dash-to-dock dash-max-icon-size 48
setk org.gnome.shell.extensions.dash-to-dock show-show-apps-button true
setk org.gnome.shell.extensions.dash-to-dock show-apps-at-top false
setk org.gnome.shell.extensions.dash-to-dock running-indicator-style "'DOTS'"
setk org.gnome.shell.extensions.dash-to-dock click-action "'minimize-or-previews'"
setk org.gnome.shell.extensions.dash-to-dock transparency-mode "'DYNAMIC'"
setk org.gnome.shell.extensions.dash-to-dock apply-custom-theme false
setk org.gnome.shell.extensions.dash-to-dock show-favorites true
setk org.gnome.shell.extensions.dash-to-dock show-running true
setk org.gnome.shell.extensions.dash-to-dock show-trash false
setk org.gnome.shell.extensions.dash-to-dock show-mounts false
setk org.gnome.shell.extensions.dash-to-dock isolate-workspaces false
setk org.gnome.shell.extensions.dash-to-dock scroll-action "'switch-workspace'"
setk org.gnome.shell.extensions.dash-to-dock disable-overview-on-startup true
say "  -- 桌面图标（DING）：只显示 ~/桌面 里的内容"
setk org.gnome.shell.extensions.ding show-home false
setk org.gnome.shell.extensions.ding show-trash false
setk org.gnome.shell.extensions.ding show-volumes false
setk org.gnome.shell.extensions.ding show-network-volumes false

say "  -- 启用扩展"
cur=$(as_user gsettings get org.gnome.shell enabled-extensions)
for u in "$DING" "$UUID"; do
    case "$cur" in
        *"$u"*) say "    已启用 $u" ;;
        *)
            case "$cur" in
                "@as []"|"[]") cur="['$u']" ;;
                *) cur="${cur%]}"; cur="$cur, '$u']" ;;
            esac
            run as_user gsettings set org.gnome.shell enabled-extensions "$cur"
            say "    加入 $u"
            ;;
    esac
done

say "== 6/6 验证 =="
if ! as_user gsettings get org.gnome.shell.extensions.dash-to-dock dock-position >/dev/null 2>&1; then
    say "  错误: dash-to-dock schema 不可读，gsettings 步骤可能失败"; exit 1
fi
say "  dock-position = $(as_user gsettings get org.gnome.shell.extensions.dash-to-dock dock-position)"
say "  enabled-extensions = $(as_user gsettings get org.gnome.shell enabled-extensions)"

shell_ver=$(gnome-shell --version 2>/dev/null | awk '{print $3}')
shell_major=${shell_ver%%.*}
case "$(tr -d ' \n' < "$dst/metadata.json")" in
    *\"$shell_major\"*) say "  gnome-shell $shell_ver，扩展声明支持 $shell_major" ;;
    *) say "  警告: 扩展 metadata 未声明 $shell_major" ;;
esac

# does the *running* shell already know these extensions?
# note: GetExtensionInfo returns (@a{sv} {},) with rc=0 for unknown uuids,
# so the exit status is useless — look for the 'state' field instead.
# state: 1 = ENABLED/ACTIVE, 2 = DISABLED, 3 = ERROR
seen=1
for u in "$DING" "$UUID"; do
    out=$(as_user gdbus call --session -d org.gnome.Shell.Extensions \
        -o /org/gnome/Shell/Extensions \
        -m org.gnome.Shell.Extensions.GetExtensionInfo "$u" 2>/dev/null || true)
    case "$out" in
        *"'state'"*)
            st=$(printf '%s\n' "$out" | grep -o "'state': <[0-9]*" | grep -o '[0-9]*$' | head -1)
            say "  $u state=${st:-?}（1=ACTIVE）"
            [ "$st" = 1 ] || { say "    警告: 不是 ACTIVE，查看 journalctl -b _COMM=gnome-shell | grep -i extension"; }
            ;;
        *) seen=0 ;;
    esac
done

if [ "$seen" = 1 ]; then
    say "  运行中的 shell 已认识两个扩展"
else
    say ""
    say "  运行中的 shell 还没加载它们（GNOME Shell 只在启动时扫描扩展目录）。"
    say "  需要重新登录一次才生效：注销后 GDM 会自动重新登录 $TUSER（约 15–30 秒）。"
    if grep -qs '^AutomaticLoginEnable=true' /etc/gdm/custom.conf; then
        say "  （GDM 自动登录已开启）"
    fi
fi

say ""
say "完成。生效后外观："
say "  - 屏幕左侧常驻 dock：收藏应用（当前 gsettings favorite-apps）、运行中应用、"
say "    底部“显示应用程序”按钮，48px 图标、运行指示点"
say "  - 桌面显示 ~/桌面（$TUSER）里的文件和文件夹，可拖放、可右键"
say "  - 主题/字体/墙纸未改动（如需 Yaru 另装）"
