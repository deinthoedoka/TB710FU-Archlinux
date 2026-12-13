#!/bin/sh
# TB710FU 应用列表图标缩小（2026-11-19）
#
# 背景：GNOME 51 的应用网格用 IconGrid 布局，图标尺寸由
# IconGridLayout._findBestIconSize() 在 IconSize 枚举（96/64/48/32/24/16）
# 里挑放得下的最大值。本机 1600x1000 逻辑像素（3200x2000 @2x）按 6x4 排，
# 挑中 96，看着偏大。
#
# 做法：装一个 shell 扩展，给应用网格的布局管理器设 fixed-icon-size。
# 布局管理器有这个属性时跳过自动选择，图标固定成指定值。扩展可逆
# （disable 时恢复 -1），不动任何系统文件。尺寸存在 /etc/tb-app-grid-size。
#
# 扩展只在 shell 启动时扫描，装完必须注销重登（GDM 已开 alarm 自动登录）。
# 本脚本不会自己注销。
#
#   ./install.sh                 安装 + 默认 72 + 校验（root，在平板上跑；幂等）
#   ICON_SIZE=64 ./install.sh    指定尺寸（16..96）
#   DRY_RUN=1 ./install.sh       只打印动作
#
# 装完想改尺寸不用重装、也不用注销：改 /etc/tb-app-grid-size 的整数，
# 重新打开一次应用列表即生效。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
UUID=tb-app-grid@tb710fu.local
EXT_ROOT=/usr/share/gnome-shell/extensions
DST=$EXT_ROOT/$UUID
CFG=/etc/tb-app-grid-size
BK_ROOT=/var/backups/tb710fu-app-grid
TS=$(date +%Y%m%d-%H%M%S)
TUSER=alarm
TUID=1000
DEFAULT_SIZE=72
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

say "== 2/5 确认 shell 版本 =="
ver=$(gnome-shell --version 2>/dev/null || true)
case "$ver" in
    *" 51."*) say "  ok  $ver" ;;
    *) say "  WARN 当前是 '$ver'，本扩展按 GNOME Shell 51 的内部结构编写" ;;
esac

say "== 3/5 安装 shell 扩展 =="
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

say "== 4/5 写尺寸配置 =="
# 幂等：没显式给 ICON_SIZE 时保留已调好的值
if [ -n "${ICON_SIZE:-}" ]; then
    want=$ICON_SIZE
elif [ -f "$CFG" ]; then
    want=$(tr -dc '0-9' < "$CFG")
    [ -n "$want" ] || want=$DEFAULT_SIZE
else
    want=$DEFAULT_SIZE
fi
case "$want" in
    ''|*[!0-9]*) say "  错误: ICON_SIZE 必须是整数"; exit 1 ;;
esac
if [ "$want" -lt 16 ] || [ "$want" -gt 96 ]; then
    say "  错误: ICON_SIZE 超出范围（16..96）"
    exit 1
fi
if [ -f "$CFG" ] && [ "$(tr -dc '0-9' < "$CFG")" = "$want" ]; then
    say "  $CFG 已是 $want，跳过"
else
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] 写 $CFG = $want"
    else
        printf '%s\n' "$want" > "$CFG"
        say "  已写 $CFG = $want（原 96）"
    fi
fi

say "== 5/5 启用 + 校验 =="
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
if [ -r "$CFG" ]; then
    say "  ok  尺寸配置 = $(tr -dc '0-9' < "$CFG")"
else
    say "  FAIL 尺寸配置不可读"; fail=1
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

say ""
say "完成。现在注销重登（或重启）一次，扩展才会被 shell 加载。"
say "想改尺寸：改 $CFG 里的整数（16..96，96 = 原样），再打开一次应用列表。"
