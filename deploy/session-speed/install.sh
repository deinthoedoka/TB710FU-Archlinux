#!/bin/sh
# TB710FU 开机提速（graphical→桌面 段，2026-11-19）
#
# 2026-11-19 冷开机实测：内核 fbcon 只可见 2.4s（38.0→40.5s），之后 ~18s 纯黑
# 到桌面。分解出两个可修的洞：
#   1. gdm-autologin 的 PAM session 阶段在 pam_gnome_keyring 上白等 ~10.3s
#      （keyring 守护进程 ~56s 才就绪，解锁又必然失败——自动登录无口令，
#      9 次开机全败）。修复：建 /etc/pam.d/gdm-autologin 遮蔽包内文件，
#      去掉 session 阶段 keyring 模块（auth 阶段两行保留，无开销）。
#   2. tb-audio-init（等 PCM 设备 ~1.9s）在 multi-user.target.wants 里，
#      把 multi-user→gdm→会话整条链拖慢 1.9s。修复：want 挪到
#      graphical.target.wants（与 gdm 平行跑，不再挡 multi-user）。
#
# 预期：桌面从内核入口 +23.5s 提前到 ~+13s；黑屏段 18s → ~9s。
#
#   ./install.sh        安装并校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
BK_ROOT=/var/backups/tb710fu-session-speed
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }
run() {
    if [ "$DRY" = "1" ]; then say "  [dry-run] $*"; else "$@"; fi
}

say "== 1/4 校验 payload sha256"
if [ -f "$PKG_DIR/SHA256SUMS" ]; then
    run sh -c "cd '$PKG_DIR' && sha256sum -c SHA256SUMS --quiet"
else
    say "  没有 SHA256SUMS，拒绝安装" >&2
    exit 1
fi

say "== 2/4 安装 /etc/pam.d/gdm-autologin（去掉 keyring 会话等待）"
DST=/etc/pam.d/gdm-autologin
SRC=$FILES_DIR/etc/pam.d/gdm-autologin
if [ -f "$DST" ] && cmp -s "$SRC" "$DST"; then
    say "  未变化：$DST"
else
    if [ -f "$DST" ]; then
        run install -d -m755 "$BK_ROOT/$TS/etc/pam.d"
        run cp -a "$DST" "$BK_ROOT/$TS$DST"
        say "  已备份：$DST -> $BK_ROOT/$TS$DST"
    else
        say "  无既有文件（将遮蔽包内 /usr/lib/pam.d/gdm-autologin）"
        run install -d -m755 "$BK_ROOT/$TS"
        run sh -c "sha256sum /usr/lib/pam.d/gdm-autologin > '$BK_ROOT/$TS/usr-lib-gdm-autologin.sha256'" 2>/dev/null || true
    fi
    run install -D -m644 "$SRC" "$DST"
    say "  已安装：$DST"
fi

say "== 3/4 tb-audio-init 挪出 multi-user 关键路径"
OLD_WANT=/etc/systemd/system/multi-user.target.wants/tb-audio-init.service
NEW_WANT=/etc/systemd/system/graphical.target.wants/tb-audio-init.service
UNIT_SRC=/etc/systemd/system/tb-audio-init.service
if [ ! -e "$UNIT_SRC" ]; then
    UNIT_SRC=/usr/lib/systemd/system/tb-audio-init.service
fi
if [ -e "$OLD_WANT" ]; then
    run rm -f "$OLD_WANT"
    say "  已移除：$OLD_WANT"
fi
if [ ! -e "$NEW_WANT" ]; then
    run install -d -m755 /etc/systemd/system/graphical.target.wants
    run ln -s "$UNIT_SRC" "$NEW_WANT"
    say "  已建立：$NEW_WANT -> $UNIT_SRC"
else
    say "  未变化：$NEW_WANT"
fi

say "== 4/4 systemd reload + 校验"
run systemctl daemon-reload
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
    exit 0
fi
fail=0
if [ -r "$DST" ] && ! grep -qE "^-session.*(pam_gnome_keyring|pam_oo7)\.so" "$DST"; then
    say "  ok  gdm-autologin session 阶段无 keyring 模块"
else
    say "  FAIL gdm-autologin 仍含 keyring 会话模块或缺文件"; fail=1
fi
grep -q "pam_gdm.so" "$DST" && say "  ok  gdm-autologin 其余内容保留" \
    || { say "  FAIL gdm-autologin 缺 pam_gdm.so"; fail=1; }
[ ! -e "$OLD_WANT" ] && say "  ok  multi-user.target.wants 已无 tb-audio-init" \
    || { say "  FAIL $OLD_WANT 仍在"; fail=1; }
[ -e "$NEW_WANT" ] && say "  ok  tb-audio-init -> graphical.target.wants" \
    || { say "  FAIL 缺 $NEW_WANT"; fail=1; }
systemctl cat tb-audio-init.service >/dev/null 2>&1 \
    && say "  ok  tb-audio-init 单元可加载" \
    || { say "  FAIL tb-audio-init 单元加载失败"; fail=1; }
[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say
say "完成。下次开机生效：gdm/会话不再等 keyring（-10.3s），multi-user 不再等音频（-1.9s）。"
say "回滚：rm $DST && ln -s $UNIT_SRC /etc/systemd/system/multi-user.target.wants/ && systemctl daemon-reload"
