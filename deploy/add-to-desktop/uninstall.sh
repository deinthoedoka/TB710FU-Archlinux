#!/bin/sh
# TB710FU：卸载「添加到桌面」shell 扩展（注销重登后彻底消失）
set -eu

UUID=add-to-desktop@tb710fu.local
DST=/usr/share/gnome-shell/extensions/$UUID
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

[ "$(id -u)" = 0 ] || { say "请用 root 运行"; exit 1; }

say "== 从 enabled-extensions 移除 =="
cur=$(as_user gsettings get org.gnome.shell enabled-extensions 2>/dev/null || echo "[]")
new=$(printf '%s\n' "$cur" | sed -e "s/, *'$UUID'//g" -e "s/'$UUID', *//g" -e "s/'$UUID'//g")
if [ "$new" != "$cur" ]; then
    run as_user gsettings set org.gnome.shell enabled-extensions "$new"
    say "  已从 enabled-extensions 移除 $UUID"
else
    say "  本来就不在列表里"
fi

say "== 删除扩展目录 =="
if [ -d "$DST" ]; then
    run rm -rf "$DST"
    say "  已删除 $DST"
else
    say "  目录不存在，跳过"
fi

say ""
say "完成。注销重登一次后，菜单项彻底消失（shell 启动才扫描扩展）。"
