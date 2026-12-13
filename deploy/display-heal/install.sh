#!/bin/sh
# TB710FU 开机黑屏自愈 + 一次性取证
#
# 症状：开机后背光在、屏幕全黑（或桌面出现一下就没），按两次电源键
# （关屏再开屏）能看到锁屏界面。
#
# 根因链：会话第一个原子提交被内核以 EINVAL 拒绝，gnome-shell 记
#   Page flip failed: drmModeAtomicCommit: 无效的参数
# mutter 不会在提交失败后回落到一次完整 modeset，CRTC 永远不点亮；
# 只有完整 modeset（电源键 DPMS 循环 / VT 切换）能恢复。
#
#   ./install.sh                 安装并启用（root，在平板上跑）
#   DRY_RUN=1 ./install.sh       只打印动作
#   DRM_DEBUG=1 ./install.sh     额外装那个一次性 drm.debug 取证服务（默认不装）
#
# 幂等：内容相同的文件不动；被覆盖的文件备份到
# /var/backups/tb710fu-display-heal/<时间戳>/。
# 服务在下次开机生效（脚本自己等用户会话总线，不需要重启前手动起）。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
BK_ROOT=/var/backups/tb710fu-display-heal
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}
DRM_DEBUG=${DRM_DEBUG:-0}

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

say "== 1/5 校验 payload sha256"
if [ -f "$PKG_DIR/SHA256SUMS" ]; then
    run sh -c "cd '$PKG_DIR' && sha256sum -c SHA256SUMS --quiet"
else
    say "  没有 SHA256SUMS，拒绝安装" >&2
    exit 1
fi

say "== 2/5 安装文件"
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

install_file "$FILES_DIR/usr/local/sbin/tb-display-heal" \
    /usr/local/sbin/tb-display-heal 755
install_file "$FILES_DIR/etc/systemd/system/tb-display-heal.service" \
    /etc/systemd/system/tb-display-heal.service 644
# 2026-11-19: 注销重登（greeter / 用户会话）也会黑屏，加一个常驻的会话级看护
install_file "$FILES_DIR/usr/local/sbin/tb-display-watch" \
    /usr/local/sbin/tb-display-watch 755
install_file "$FILES_DIR/etc/systemd/system/tb-display-watch.service" \
    /etc/systemd/system/tb-display-watch.service 644

if [ "$DRM_DEBUG" = "1" ]; then
    install_file "$FILES_DIR/usr/local/sbin/tb-drm-debug" \
        /usr/local/sbin/tb-drm-debug 755
    install_file "$FILES_DIR/etc/systemd/system/tb-drm-debug.service" \
        /etc/systemd/system/tb-drm-debug.service 644
fi

run install -D -m644 "$PKG_DIR/README.md" \
    /usr/share/doc/tb710fu-display-heal/README.md

say "== 3/5 systemd"
run systemctl daemon-reload
run systemctl enable tb-display-heal.service
if [ "$DRM_DEBUG" = "1" ]; then
    run systemctl enable tb-drm-debug.service
fi
run systemctl enable tb-display-watch.service
# 已经在跑时要显式重启，enable --now 不会重载新脚本
run systemctl restart tb-display-watch.service

say "== 4/5 校验"
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
else
    fail=0
    for f in /usr/local/sbin/tb-display-heal /etc/systemd/system/tb-display-heal.service; do
        if [ -r "$f" ]; then
            say "  ok  $f"
        else
            say "  FAIL 缺失 $f"; fail=1
        fi
    done
    if sh -n /usr/local/sbin/tb-display-heal; then
        say "  ok  tb-display-heal 语法"
    else
        say "  FAIL tb-display-heal 语法"; fail=1
    fi
    if python3 -c 'import ast,sys; ast.parse(open(sys.argv[1]).read())' \
            /usr/local/sbin/tb-display-watch 2>/dev/null; then
        say "  ok  tb-display-watch 语法"
    else
        say "  FAIL tb-display-watch 语法"; fail=1
    fi
    if systemctl is-active --quiet tb-display-watch.service; then
        say "  ok  tb-display-watch active"
    else
        say "  FAIL tb-display-watch 未 active"; fail=1
    fi
    say "  当前会话状态：$(/usr/local/sbin/tb-display-watch --check 2>&1 | head -3 | tr '\n' ' ')"
    if [ "$DRM_DEBUG" = "1" ]; then
        if [ -r /usr/local/sbin/tb-drm-debug ] && sh -n /usr/local/sbin/tb-drm-debug; then
            say "  ok  tb-drm-debug"
        else
            say "  FAIL tb-drm-debug"; fail=1
        fi
    fi
    for u in tb-display-heal.service tb-drm-debug.service tb-display-watch.service; do
        [ "$DRM_DEBUG" = "1" ] || [ "$u" != "tb-drm-debug.service" ] || continue
        st=$(systemctl is-enabled "$u" 2>/dev/null || true)
        if [ "$st" = "enabled" ]; then
            say "  ok  $u enabled"
        else
            say "  FAIL $u = ${st:-missing}"; fail=1
        fi
    done
    if command -v journalctl >/dev/null 2>&1; then
        c=$(journalctl -b -n0 --show-cursor 2>/dev/null | sed -n 's/^-- cursor: //p')
        if [ -n "$c" ]; then say "  ok  journal cursor readable"; else say "  FAIL journal cursor"; fail=1; fi
    fi
    [ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }
fi

say
say "会话看护已立即生效（覆盖注销→greeter→登录的每次会话启动）。"
say "  日志：/var/log/tb-display-watch.log"
say "  立即查一次：tb-display-watch --check"
say "开机黑屏自愈（tb-display-heal）下次开机生效。日志：/var/log/tb-display-heal.log"
if [ "$DRM_DEBUG" = "1" ]; then
    say "取证窗口：display-manager 起来后 90 秒，内核日志落在 /var/log/tb-drm-debug.log"
    say "抓到现场后关掉取证：systemctl disable --now tb-drm-debug.service"
fi
say "彻底卸载：systemctl disable --now tb-display-heal.service tb-drm-debug.service tb-display-watch.service"
say "          rm -f /usr/local/sbin/tb-display-heal /usr/local/sbin/tb-drm-debug /usr/local/sbin/tb-display-watch"
say "          rm -f /etc/systemd/system/tb-display-heal.service /etc/systemd/system/tb-drm-debug.service"
say "          rm -f /etc/systemd/system/tb-display-watch.service"
