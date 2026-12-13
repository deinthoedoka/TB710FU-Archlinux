#!/bin/sh
# TB710FU GNOME top-bar tray (AppIndicator / KStatusNotifierItem) — 2026-11-18.
#
# Symptom: background programs that only interact through a tray icon
# (Watt Toolkit/Steam++, WPS cloud, Steam, ...) never show up in the GNOME
# top bar.
#
# Cause: GNOME Shell does not implement a StatusNotifierItem host.  The
# apps do register `org.kde.StatusNotifierItem-<pid>-<n>` on the session bus
# (libayatana-appindicator is installed), but nothing ever owns
# `org.kde.StatusNotifierWatcher`, so no icon is drawn and no error is
# logged anywhere.
#
# Fix: install the Ubuntu appindicator extension from extra and add its
# uuid to the user's enabled-extensions.  No payload files: the extension
# comes from the official repo, pacman verifies its signature.
#
# IMPORTANT: GNOME Shell snapshots the extension directories at startup and
# does not rescan for newly installed system extensions (verified: a probe
# extension dropped into the user dir was never picked up; a uuid deleted
# hours earlier was still listed).  On Wayland the shell cannot be
# restarted without ending the session, so the extension only loads after a
# logout/login or reboot.  This installer therefore reports whether the
# running shell already sees it and never logs you out on its own — that
# closes every window, including the waydroid session, so it is the user's
# call.
#
#   ./install.sh              install + enable + report (root, on the tablet)
#   DRY_RUN=1 ./install.sh    print actions only
#
# Safe to re-run: package install is --needed and the gsettings merge only
# appends the uuid when it is missing.

set -eu

UUID=appindicatorsupport@rgcjonas.gmail.com
EXT_DIR=/usr/share/gnome-shell/extensions/$UUID
PKG=gnome-shell-extension-appindicator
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

# Run something inside the target user's session (gsettings/gdbus/busctl all
# need the session bus; dconf writes go through dconf-service).
as_user() {
    runuser -u "$TUSER" -- env \
        XDG_RUNTIME_DIR=/run/user/$TUID \
        DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$TUID/bus \
        "$@"
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行（ssh root@… 后执行）"; exit 1; }

say "== 1/4 安装扩展包 =="
if pacman -Q "$PKG" >/dev/null 2>&1; then
    say "  已安装: $(pacman -Q "$PKG")"
else
    run pacman -S --needed --noconfirm "$PKG"
fi

say "== 2/4 检查扩展与 shell 版本 =="
if [ ! -f "$EXT_DIR/metadata.json" ]; then
    say "  错误: $EXT_DIR/metadata.json 不存在，扩展没装好"; exit 1
fi
shell_ver=$(gnome-shell --version 2>/dev/null | awk '{print $3}')
shell_major=${shell_ver%%.*}
case "$(tr -d ' \n' < "$EXT_DIR/metadata.json")" in
    *\"$shell_major\"*) say "  gnome-shell $shell_ver，扩展声明支持 $shell_major" ;;
    *)
        say "  警告: 扩展 metadata 未声明 shell $shell_major，加载时会被版本校验拒绝。"
        say "        需要更新扩展包，或临时 gsettings set org.gnome.shell"
        say "        disable-extension-version-validation true（不建议长期开）。"
        ;;
esac

say "== 3/4 写入 $TUSER 的 enabled-extensions =="
cur=$(as_user gsettings get org.gnome.shell enabled-extensions)
say "  当前: $cur"
case "$cur" in
    *"$UUID"*)
        say "  已包含 $UUID，无需改动" ;;
    *)
        case "$cur" in
            "@as []"|"[]")
                new="['$UUID']" ;;
            *)
                new="${cur%]}"
                new="$new, '$UUID']" ;;
        esac
        run runuser -u "$TUSER" -- env \
            XDG_RUNTIME_DIR=/run/user/$TUID \
            DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$TUID/bus \
            gsettings set org.gnome.shell enabled-extensions "$new"
        say "  已写入: $new" ;;
esac

say "== 4/4 验证 =="
fail=0
if ! as_user busctl --user list >/dev/null 2>&1; then
    say "  注意: 拿不到 $TUSER 的会话总线 —— 需要该用户已登录，再重跑本脚本做验证。"
    say "  扩展与 gsettings 已就位，登录后即生效。"
    exit 0
fi

if as_user busctl --user list 2>/dev/null | grep -q '^org\.kde\.StatusNotifierWatcher'; then
    say "  宿主在线: org.kde.StatusNotifierWatcher 由 $(as_user busctl --user list 2>/dev/null | awk '/^org\.kde\.StatusNotifierWatcher/ {print $2}') 持有"
    items=$(as_user busctl --user get-property org.kde.StatusNotifierWatcher \
        /StatusNotifierWatcher org.kde.StatusNotifierWatcher \
        RegisteredStatusNotifierItems 2>/dev/null || true)
    say "  已注册托盘项: ${items:-（查询失败）}"
    say "  （空列表是正常的：程序没在跑就没有托盘项，图标随程序启动出现）"
else
    fail=1
    say "  宿主不在线：运行中的 shell 还没有加载这个扩展。"
    say "  GNOME Shell 只在启动时扫描扩展目录，必须注销重登或重启才能生效。"
    if grep -qs '^AutomaticLoginEnable=true' /etc/gdm/custom.conf &&
       grep -qs "^AutomaticLogin=$TUSER" /etc/gdm/custom.conf; then
        say "  （GDM 已开 $TUSER 自动登录，注销后约 15–30 秒自动回桌面）"
    fi
    say "  副作用提醒：注销会关掉所有窗口，并结束 waydroid 用户会话（Android 会停）。"
fi

if [ "$fail" = 1 ]; then
    say ""
    say "结论：配置已写好，差一次重新登录。"
    exit 0
fi

say ""
say "完成。顶栏右侧应出现后台程序的托盘图标（Watt Toolkit/Steam++、WPS、Steam 等）。"
say "没有图标时先确认该程序确实在跑："
say "  ps -eo pid,user,comm | grep -iE 'dotnet|steam|wps'"
say "  busctl --user list | grep -i StatusNotifier"
