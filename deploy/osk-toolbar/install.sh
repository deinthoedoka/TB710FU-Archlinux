#!/bin/sh
# TB710FU: 虚拟键盘上方的编辑工具条（GNOME Shell 扩展）
#
#   全选 / 剪切 / 复制 / 粘贴 / 剪贴板历史 / 撤销 / 重做 / 返回
#
#   ./install.sh                 安装并启用（root，在平板上跑）
#   DRY_RUN=1 ./install.sh       只打印动作
#
# 幂等：内容相同的文件不动；被覆盖的文件备份到
# /var/backups/tb710fu-osk-toolbar/<时间戳>/。
#
# ⚠️ 扩展是 shell 启动时的快照：装/改完必须**注销重登**（或重启 gdm）才加载。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
UUID=tb-osk-toolbar@tb710fu.local
SCHEMA=org.gnome.shell.extensions.tb-osk-toolbar
DEST=/usr/share/gnome-shell/extensions/$UUID
BK_ROOT=/var/backups/tb710fu-osk-toolbar
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}
USER_NAME=alarm

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

UID_=$(id -u "$USER_NAME" 2>/dev/null || echo 1000)
BUS=/run/user/$UID_/bus

# 以桌面用户身份跑命令（dconf 必须拿到 HOME/XDG_RUNTIME_DIR，否则读到假值）
as_user() {
    setpriv --reuid="$UID_" --regid="$UID_" --clear-groups \
        env HOME="/home/$USER_NAME" USER="$USER_NAME" \
        XDG_RUNTIME_DIR="/run/user/$UID_" \
        DBUS_SESSION_BUS_ADDRESS="unix:path=$BUS" "$@"
}

say "== 1/5 校验 payload sha256"
if [ -f "$PKG_DIR/SHA256SUMS" ]; then
    run sh -c "cd '$PKG_DIR' && sha256sum -c SHA256SUMS --quiet"
else
    say "  没有 SHA256SUMS，拒绝安装" >&2
    exit 1
fi

say "== 2/5 安装扩展文件"
install_file() {
    src=$1
    dst=$2
    if [ -f "$dst" ] && cmp -s "$src" "$dst"; then
        say "  未变化：$dst"
        return 0
    fi
    if [ -f "$dst" ]; then
        run install -d -m755 "$BK_ROOT/$TS$(dirname "$dst")"
        run cp -a "$dst" "$BK_ROOT/$TS$dst"
        say "  已备份：$dst -> $BK_ROOT/$TS$dst"
    fi
    run install -D -m644 "$src" "$dst"
    say "  已安装：$dst"
}

for f in metadata.json extension.js stylesheet.css; do
    install_file "$FILES_DIR/usr/share/gnome-shell/extensions/$UUID/$f" "$DEST/$f"
done

say "== 3/5 安装 gsettings schema（keyboard-scale）"
install_file "$FILES_DIR/usr/share/glib-2.0/schemas/$SCHEMA.gschema.xml" \
    "/usr/share/glib-2.0/schemas/$SCHEMA.gschema.xml"
run glib-compile-schemas /usr/share/glib-2.0/schemas
say "  schema 已编译"

say "== 4/5 启用扩展（$USER_NAME）"
if [ ! -e "$BUS" ]; then
    say "  ⚠️ 没有 $BUS（$USER_NAME 没登录？），跳过启用"
    say "     登录后手动启用：gsettings set org.gnome.shell enabled-extensions ..."
else
    cur=$(as_user gsettings get org.gnome.shell enabled-extensions 2>/dev/null || echo '@as []')
    case "$cur" in
    *"$UUID"*)
        say "  已在 enabled-extensions 里：$cur"
        ;;
    "@as []"|"[]")
        run as_user gsettings set org.gnome.shell enabled-extensions "['$UUID']"
        say "  已启用（原列表为空）"
        ;;
    \[*)
        inner=$(printf '%s' "$cur" | sed "s/^\[//; s/\] *$//")
        run as_user gsettings set org.gnome.shell enabled-extensions "[$inner, '$UUID']"
        say "  已追加到列表：[$inner, '$UUID']"
        ;;
    *)
        run as_user gsettings set org.gnome.shell enabled-extensions "['$UUID']"
        say "  已启用（原列表无法解析：$cur）"
        ;;
    esac
    # 全局总闸关着的话，改列表也白搭
    off=$(as_user gsettings get org.gnome.shell disable-user-extensions 2>/dev/null || echo false)
    if [ "$off" = "true" ]; then
        say "  ⚠️ disable-user-extensions=true，总闸关着，扩展不会加载"
        say "     修法：gsettings set org.gnome.shell disable-user-extensions false"
    fi
fi

say "== 5/5 校验"
fail=0
for f in metadata.json extension.js stylesheet.css; do
    if [ -r "$DEST/$f" ]; then
        say "  ok  $DEST/$f"
    else
        say "  FAIL 缺失 $DEST/$f"; fail=1
    fi
done
if [ -r "/usr/share/glib-2.0/schemas/$SCHEMA.gschema.xml" ]; then
    say "  ok  schema 文件"
else
    say "  FAIL 缺失 schema"; fail=1
fi
if gsettings --schemadir /usr/share/glib-2.0/schemas list-keys "$SCHEMA" 2>/dev/null | grep -q keyboard-scale; then
    say "  ok  schema 已编译（keyboard-scale）"
else
    say "  FAIL schema 不可用"; fail=1
fi
if python3 -c 'import json,sys; json.load(open(sys.argv[1]))' "$DEST/metadata.json" 2>/dev/null; then
    say "  ok  metadata.json 可解析"
else
    say "  FAIL metadata.json 不可解析"; fail=1
fi
if command -v node >/dev/null 2>&1; then
    cp "$DEST/extension.js" /tmp/.tb-osk-toolbar-check.mjs 2>/dev/null &&
        node --check /tmp/.tb-osk-toolbar-check.mjs >/dev/null 2>&1 &&
        say "  ok  extension.js 语法（node --check）" || say "  ⚠️ node 语法检查不可用"
    rm -f /tmp/.tb-osk-toolbar-check.mjs
fi
if [ -e "$BUS" ]; then
    state=$(as_user gnome-extensions info "$UUID" 2>/dev/null | sed -n 's/^  *\(Enabled\|State\): */\1=/p' | tr '\n' ' ' || true)
    say "  当前 shell 状态：${state:-（尚未加载——注销重登后才有）}"
fi
[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say
say "装完了。**注销重登**（或 systemctl restart gdm）后，点任意输入框弹出键盘，"
say "键盘最上方就是这一行按钮。"
say "键盘高度（即时生效，不用重登）："
say "  gsettings set $SCHEMA keyboard-scale 1.0   # 默认：键区原尺寸 + 工具条一行"
say "  gsettings set $SCHEMA keyboard-scale 1.2   # 再高 20%（上限屏高 1/2）"
say "日志：journalctl -b _COMM=gnome-shell | grep tb-osk-toolbar"
say "彻底卸载：rm -rf $DEST"
say "          然后把这个 uuid 从 org.gnome.shell enabled-extensions 里去掉"
