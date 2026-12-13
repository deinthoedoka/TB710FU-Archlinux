#!/bin/sh
# TB710FU：还原 mutter-touch-fix 打过的 libmutter 补丁
#
#   ./uninstall.sh               还原（root，在平板上跑）

set -eu

LIB=/usr/lib/libmutter-51.so.0.0.0
BK_ROOT=/var/backups/tb710fu-mutter-touchfix

say() { printf '%s\n' "$*"; }

[ "$(id -u)" = 0 ] || { say "请用 root 运行"; exit 1; }

LATEST=$(ls -1d "$BK_ROOT"/*/ 2>/dev/null | sort | tail -1 || true)
[ -n "$LATEST" ] || { say "错误: 没有找到备份 $BK_ROOT/*/"; exit 1; }

say "用备份还原: $LATEST"
cp -a "${LATEST}libmutter-51.so.0.0.0" "$LIB"

if sha256sum "$LIB" | grep -q '^9154287cee93459ffc6b489a93dcca8d123065d90a36b84b79a1cbb8c70929d0'; then
    say "ok  已还原为 mutter 51.1-1 原版（注销重登生效）"
else
    say "警告: 还原后 sha256 与 51.1-1 原版不符，请人工核对"
    exit 1
fi
