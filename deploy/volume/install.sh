#!/bin/sh
# TB710FU 音量键修复 + 右侧竖向音量 OSD（2026-11-19）
#
# 两件事：
#   1. 恢复音量键原生方向 —— 之前的 tb-volume-swap 把 gpio-keys 的
#      KEY_VOLUMEUP 和 pmic_resin 的 KEY_VOLUMEDOWN 对调了，结果物理
#      “音量+”变成系统减、“音量−”变成系统加。DTS 与硬件本来是对齐的，
#      所以停用并移除这个服务即可（同时让 tb-event-watch 重新看得到原始
#      按键事件）。
#   2. 音量 OSD 从屏幕底部横向改为屏幕右侧竖向 —— GNOME 51 的 shell JS
#      已编译进 libshell 的 gresource，不能改文件，因此装一个运行时拦截
#      Main.osdWindowManager.showAll 的 shell 扩展（只拦 audio-volume-*，
#      其他 OSD 原样放行）。
#
# 扩展只在 shell 启动时扫描，装完必须注销重登（GDM 已开 alarm 自动登录）。
# 本脚本不会自己注销。
#
#   ./install.sh             安装 + 配置 + 校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh   只打印动作

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
UUID=tb-volume-osd@tb710fu.local
EXT_ROOT=/usr/share/gnome-shell/extensions
BK_ROOT=/var/backups/tb710fu-volume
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

say "== 1/5 校验包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) \
    || { say "  错误: 包校验失败"; exit 1; }
say "  SHA256SUMS 全部通过"

say "== 2/5 恢复音量键原生方向（移除 tb-volume-swap）=="
UNIT=/etc/systemd/system/tb-volume-swap.service
BIN=/usr/local/sbin/tb-volume-swap
if [ -f "$UNIT" ] || [ -x "$BIN" ]; then
    run install -d -m755 "$BK_ROOT/$TS"
    if [ -f "$UNIT" ]; then
        run cp -a "$UNIT" "$BK_ROOT/$TS/tb-volume-swap.service"
    fi
    if [ -x "$BIN" ]; then
        run cp -a "$BIN" "$BK_ROOT/$TS/tb-volume-swap"
    fi
    say "  旧文件已备份到 $BK_ROOT/$TS"

    if [ "$DRY" = "1" ]; then
        say "  [dry-run] systemctl disable --now tb-volume-swap.service"
    else
        systemctl disable --now tb-volume-swap.service >/dev/null 2>&1 || true
    fi
    run rm -f "$UNIT" "$BIN"
    run systemctl daemon-reload
    if [ "$DRY" != "1" ]; then
        systemctl reset-failed tb-volume-swap.service >/dev/null 2>&1 || true
    fi
    say "  已移除交换服务（gpio-keys = KEY_VOLUMEUP，pmic_resin = KEY_VOLUMEDOWN）"
else
    say "  未安装 tb-volume-swap，跳过"
fi

say "== 3/5 安装 shell 扩展（右侧竖向音量 OSD）=="
SRC=$FILES_DIR$EXT_ROOT/$UUID
DST=$EXT_ROOT/$UUID
if [ -d "$DST" ]; then
    run install -d -m755 "$BK_ROOT/$TS"
    run cp -a "$DST" "$BK_ROOT/$TS/$UUID"
    run rm -rf "$DST"
    say "  旧扩展已备份到 $BK_ROOT/$TS/$UUID"
fi
run install -d -m755 "$DST"
run cp -a "$SRC/." "$DST/"
say "  已安装到 $DST"

say "== 4/5 启用扩展 =="
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过 gsettings"
else
    cur=$(as_user gsettings get org.gnome.shell enabled-extensions 2>/dev/null || echo "[]")
    case "$cur" in
        *"$UUID"*) say "  已启用 $UUID" ;;
        *)
            case "$cur" in
                "@as []"|"[]") cur="['$UUID']" ;;
                *) cur="${cur%]}"; cur="$cur, '$UUID']" ;;
            esac
            as_user gsettings set org.gnome.shell enabled-extensions "$cur"
            say "  加入 $UUID"
            ;;
    esac
fi

if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
    exit 0
fi

say "== 5/5 校验 =="
fail=0

if [ -f "$UNIT" ] || [ -x "$BIN" ]; then
    say "  FAIL 交换服务文件仍然存在"; fail=1
else
    say "  ok  tb-volume-swap 已移除"
fi
if systemctl is-active --quiet tb-volume-swap.service 2>/dev/null; then
    say "  FAIL 交换服务仍在运行"; fail=1
else
    say "  ok  交换服务未运行"
fi
if grep -q "TB710FU Volume Rocker" /proc/bus/input/devices 2>/dev/null; then
    say "  WARN 虚拟音量设备还在（进程可能刚退出，重跑一次或重启后消失）"
else
    say "  ok  没有虚拟音量设备，按键回到 gpio-keys/pmic_resin 原始路径"
fi

# 验证原始映射：gpio-keys 只发 KEY_VOLUMEUP(115)，pmic_resin 只发 KEY_VOLUMEDOWN(114)
if command -v python3 >/dev/null 2>&1; then
    check_key() { # name keycode
        python3 - "$1" "$2" <<'PY' || return 1
import glob, sys
want, code = sys.argv[1], int(sys.argv[2])
# 注意：inputN/device 指向平台父设备，名字在 inputN/name，能力在 inputN/capabilities/key
for name_path in glob.glob('/sys/class/input/input*/name'):
    try:
        if open(name_path).read().strip() != want:
            continue
        caps = open(name_path.replace('/name', '/capabilities/key')).read().split()
    except OSError:
        continue
    words = [int(w, 16) for w in caps][::-1]  # caps 文件高位字在前，反转后按 code 索引
    if code // 64 < len(words) and (words[code // 64] >> (code % 64)) & 1:
        sys.exit(0)
sys.exit(1)
PY
    }
    if check_key gpio-keys 115; then
        say "  ok  gpio-keys 发 KEY_VOLUMEUP(115)"
    else
        say "  FAIL gpio-keys 没有 KEY_VOLUMEUP(115)"; fail=1
    fi
    if check_key pmic_resin 114; then
        say "  ok  pmic_resin 发 KEY_VOLUMEDOWN(114)"
    else
        say "  FAIL pmic_resin 没有 KEY_VOLUMEDOWN(114)"; fail=1
    fi
else
    say "  WARN 没有 python3，跳过按键位图校验"
fi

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

say
say "完成。音量键已经恢复原生方向（无需重登即可生效）。"
say "右侧竖向 OSD 需要注销重登后才会加载扩展："
say "  loginctl terminate-user $TUSER     # GDM 自动登录会在 15-30 秒内回到桌面"
say "重登后按音量键验证：屏幕右侧（垂直居中）出现竖向音量条。"
say
say "回滚（恢复音量键交换）："
say "  cp -a $BK_ROOT/$TS/tb-volume-swap.service /etc/systemd/system/ 2>/dev/null"
say "  cp -a $BK_ROOT/$TS/tb-volume-swap /usr/local/sbin/ 2>/dev/null"
say "  systemctl daemon-reload && systemctl enable --now tb-volume-swap"
say "关掉 OSD：从 enabled-extensions 里删掉 $UUID 后注销重登。"
