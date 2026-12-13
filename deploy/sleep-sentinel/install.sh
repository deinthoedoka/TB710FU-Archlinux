#!/bin/sh
# TB710FU sleep sentinel -- persist every suspend/resume so the next
# "hangs and is dead in the morning" event leaves a usable record.
#
# Symptom (2026-11-18 17:09): kernel prints "PM: suspend entry (s2idle)" and
# then nothing.  The machine is dark; a single press of the power key boots
# it minutes later, file system dirty (ext4 orphans), and the bootloader log
# reports "PM: Reset by PSHOLD / Reset Type: Warm Reset / warm reset count
# 0x1".  Battery went 71% -> 70% over 1h53m, so nothing was running.
#
# Why a userspace hook: the kernel's messages after "suspend entry" die with
# the reset, and ramoops is in DDR, which the bootloader re-initialises on a
# warm reset -- /sys/fs/pstore is empty after every one of these events.  A
# systemd-sleep hook runs while everything is still healthy, so its record
# (fsynced) survives, and tb-boot-marker appends the next boot's side.
#
# Components
#   /usr/local/bin/tb-sleep-sentinel            state record (pre/post/test)
#   /usr/local/bin/tb-boot-marker               boot record + previous tail
#   /usr/local/bin/tb-xbl-reason.py             bootloader reset reason
#   /usr/lib/systemd/system-sleep/tb-sleep-sentinel   hook -> the above
#   /etc/systemd/system/tb-boot-marker.service  runs the boot record
#   /var/log/tb-sleep/sentinel.log              the output
#
#   ./install.sh              install/refresh (root, on the tablet)
#   DRY_RUN=1 ./install.sh    print actions only
#
# Safe to re-run: unchanged files are left alone, replaced ones are backed up
# under /var/backups/tb710fu-sleep-sentinel/<timestamp>/.

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
DOC_DIR=/usr/share/doc/tb710fu-sleep-sentinel
BK_ROOT=/var/backups/tb710fu-sleep-sentinel
TS=$(date +%Y%m%d-%H%M%S)
LOG=/var/log/tb-sleep/sentinel.log
DRY=${DRY_RUN:-0}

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
    say "  没有 SHA256SUMS，跳过（不允许：包必须带校验清单）" >&2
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

install_file "$FILES_DIR/usr/local/bin/tb-sleep-sentinel" \
    /usr/local/bin/tb-sleep-sentinel 755
install_file "$FILES_DIR/usr/local/bin/tb-boot-marker" \
    /usr/local/bin/tb-boot-marker 755
install_file "$FILES_DIR/usr/local/bin/tb-xbl-reason.py" \
    /usr/local/bin/tb-xbl-reason.py 755
install_file "$FILES_DIR/usr/lib/systemd/system-sleep/tb-sleep-sentinel" \
    /usr/lib/systemd/system-sleep/tb-sleep-sentinel 755
install_file "$FILES_DIR/etc/systemd/system/tb-boot-marker.service" \
    /etc/systemd/system/tb-boot-marker.service 644
install_file "$PKG_DIR/README.md" "$DOC_DIR/README.md" 644

say "== 3/5 启用开机记录单元"
run systemctl daemon-reload
if systemctl is-enabled --quiet tb-boot-marker.service 2>/dev/null; then
    say "  已 enabled"
else
    run systemctl enable tb-boot-marker.service
fi
if systemctl is-active --quiet tb-boot-marker.service 2>/dev/null; then
    say "  已在运行（本次开机的记录已写入）"
else
    run systemctl start tb-boot-marker.service
fi

say "== 4/5 自检：通过 hooks 路径写一条 test 记录"
if [ "$DRY" = "1" ]; then
    say "  [dry-run] /usr/local/bin/tb-sleep-sentinel test"
else
    /usr/local/bin/tb-sleep-sentinel test
    say "  已写入 $LOG"
fi

say "== 5/5 校验"
problems=0
for f in /usr/local/bin/tb-sleep-sentinel /usr/local/bin/tb-boot-marker \
         /usr/local/bin/tb-xbl-reason.py \
         /usr/lib/systemd/system-sleep/tb-sleep-sentinel; do
    if [ "$DRY" = "1" ]; then
        continue
    fi
    if [ -x "$f" ]; then
        say "  ok  $f"
    else
        say "  MISSING/NOT EXECUTABLE  $f"
        problems=$((problems + 1))
    fi
done
if [ "$DRY" != "1" ]; then
    if systemctl is-enabled --quiet tb-boot-marker.service; then
        say "  ok  tb-boot-marker.service enabled"
    else
        say "  FAIL tb-boot-marker.service not enabled"
        problems=$((problems + 1))
    fi
    if [ -d /var/log/journal ]; then
        say "  ok  /var/log/journal 存在（上一次开机的 journal 尾巴可用）"
    else
        say "  WARN 没有持久化 journal，prevboot_tail 会是空的"
    fi
    say "  --- 启动器复位原因（本次开机） ---"
    /usr/local/bin/tb-xbl-reason.py 2>&1 | sed 's/^/    /' || true
    say "  --- 日志尾部 ---"
    tail -n 6 "$LOG" 2>/dev/null | sed 's/^/    /' || say "    (还没有日志)"
fi

if [ "$problems" -gt 0 ]; then
    say "完成，但有 $problems 个问题，需要人工看一眼。"
    exit 1
fi

say ""
say "完成。以后每次挂起/唤醒/开机都会追加到 $LOG："
say "  * tag=pre  挂起前一刻（电量、Wi-Fi、dmesg 尾巴、本 boot 第几次挂起）"
say "  * tag=post 唤醒后（含唤醒中断名）"
say "  * === BOOT 下一次开机（上一次的 pre/post 是否配对 + 启动器复位原因）"
say ""
say "看日志：  tail -n 80 $LOG"
say "找死亡：  grep -n -B2 -A12 'tag=pre' $LOG | less"
say "卸载：    rm -f /usr/lib/systemd/system-sleep/tb-sleep-sentinel \\"
say "              /usr/local/bin/tb-{sleep-sentinel,boot-marker} \\"
say "              /usr/local/bin/tb-xbl-reason.py \\"
say "              /etc/systemd/system/tb-boot-marker.service"
say "          systemctl disable --now tb-boot-marker.service; systemctl daemon-reload"
