#!/bin/sh
# TB710FU: gnome-shell 崩溃取证（2026-11-19）
#
# 装两件东西：
#   1. tb-shell-watch 服务（root）：每 10 秒读一次运行中 gnome-shell 的内存，
#      检查各 .so 的可写段是否还带动态重定位；命中就把现场落到
#      /var/lib/tb-shell-watch/。不崩溃也能抓到“页被还原”的那一刻。
#   2. libtb-shell-trace.so（LD_PRELOAD 进 shell）：记录 madvise / munmap /
#      mmap(MAP_FIXED) / mremap 到 journal。需要注销重登才进到 shell 里。
#
#   ./install.sh            安装 + 校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh  只打印动作
set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
BK_ROOT=/var/backups/tb710fu-shell-watch
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }
run() {
    if [ "$DRY" = "1" ]; then say "  [dry-run] $*"; else "$@"; fi
}

say "== 1/6 校验 payload sha256"
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) \
    || { say "  错误: 包校验失败"; exit 1; }
say "  SHA256SUMS 通过"

say "== 2/6 检查依赖"
command -v python3 >/dev/null 2>&1 || { say "  缺少 python3"; exit 1; }
CC=$(command -v cc || command -v gcc || true)
[ -n "$CC" ] || { say "  缺少 cc/gcc，无法编译探针"; exit 1; }
say "  python3=$(command -v python3)  cc=$CC"

say "== 3/6 编译探针 libtb-shell-trace.so"
SRC=$FILES_DIR/usr/local/lib/tb-shell-trace.c
DST_SO=/usr/local/lib/tb-shell-trace.so
if [ "$DRY" = "1" ]; then
    say "  [dry-run] $CC -O2 -fPIC -shared -o $DST_SO $SRC"
else
    mkdir -p /usr/local/lib
    if [ -f "$DST_SO" ]; then
        install -d -m755 "$BK_ROOT/$TS"
        cp -a "$DST_SO" "$BK_ROOT/$TS/tb-shell-trace.so"
    fi
    "$CC" -O2 -fPIC -shared -fno-asynchronous-unwind-tables \
        -o "$DST_SO.new" "$SRC"
    mv "$DST_SO.new" "$DST_SO"
    chmod 755 "$DST_SO"
    say "  已编译：$DST_SO"
fi

say "== 4/6 安装金丝雀守护 + unit"
run install -D -m755 "$FILES_DIR/usr/local/bin/tb-shell-watch" \
    /usr/local/bin/tb-shell-watch
run install -D -m644 "$FILES_DIR/etc/systemd/system/tb-shell-watch.service" \
    /etc/systemd/system/tb-shell-watch.service
run systemctl daemon-reload
run systemctl enable tb-shell-watch.service
# 已经 active 时 enable --now 不会重载脚本，必须显式 restart
run systemctl restart tb-shell-watch.service
say "  已安装并重启 tb-shell-watch"

say "== 5/6 安装 shell 的 LD_PRELOAD drop-in（注销重登后生效）"
run install -D -m644 \
    "$FILES_DIR/etc/systemd/user/org.gnome.Shell@user.service.d/50-tb-shell-trace.conf" \
    /etc/systemd/user/org.gnome.Shell@user.service.d/50-tb-shell-trace.conf
say "  已安装：/etc/systemd/user/org.gnome.Shell@user.service.d/50-tb-shell-trace.conf"

if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
    exit 0
fi

say "== 6/6 校验"
fail=0
systemctl is-active --quiet tb-shell-watch.service \
    && say "  ok  金丝雀服务 active" \
    || { say "  FAIL 金丝雀服务未 active"; fail=1; }
[ -f "$DST_SO" ] && say "  ok  探针已就位：$DST_SO" \
    || { say "  FAIL 探针缺失"; fail=1; }
[ -f /etc/systemd/user/org.gnome.Shell@user.service.d/50-tb-shell-trace.conf ] \
    && say "  ok  shell drop-in 已就位" \
    || { say "  FAIL drop-in 缺失"; fail=1; }

# 用“名字叫 gnome-shell 的临时进程”验证探针的生效路径：
#  - /bin/true 副本：构造函数 + comm 判定 + /proc/self/maps 解析（lib_ranges>0）
#  - 临时小程序：对 .so 映射发一次 madvise，验证“落在库里的操作才会被记录”
T=$(mktemp -d /tmp/tb-shell-trace-test.XXXXXX)
trap 'rm -rf "$T"' EXIT
install -m755 /bin/true "$T/gnome-shell"
out=$(LD_PRELOAD=$DST_SO "$T/gnome-shell" 2>&1 || true)
ranges=$(printf '%s' "$out" | sed -n 's/.*lib_ranges=\([0-9]*\).*/\1/p')
if printf '%s' "$out" | grep -q "probe loaded pid=" && [ "${ranges:-0}" -gt 0 ]; then
    say "  ok  探针生效（comm 判定 + 映射表解析，lib_ranges=$ranges）"
else
    say "  FAIL 探针没生效（输出：$out）"; fail=1
fi
cat > "$T/t.c" <<'EOF'
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
int main(void) {
    FILE *f = fopen("/proc/self/maps", "r");
    char line[512]; unsigned long lo;
    if (!f) return 1;
    while (fgets(line, sizeof line, f)) {
        if (strstr(line, ".so") && strstr(line, "r--p")) {
            sscanf(line, "%lx", &lo);
            madvise((void *)(size_t)lo, 4096, MADV_DONTNEED);
            break;
        }
    }
    return 0;
}
EOF
if "$CC" -O0 -o "$T/gnome-shell" "$T/t.c" 2>/dev/null; then
    out=$(LD_PRELOAD=$DST_SO "$T/gnome-shell" 2>&1 || true)
    if printf '%s' "$out" | grep -q "\[shell-trace\] madvise(addr="; then
        say "  ok  探针记录了落在 .so 映射里的 madvise（过滤生效）"
    else
        say "  FAIL 没记录到 .so 上的 madvise（输出：$out）"; fail=1
    fi
else
    say "  WARN 自测小程序编译失败，跳过拦截验证"
fi

# 回归测试（2026-11-19 复发后修复）：maps 文件超过一次 read() 的 64KB 时，
# 过滤表不能只解析前 64KB。gnome-shell 的 maps 有 160KB+，libshell 在第
# 160KB 附近——旧探针 lib_ranges=34，把 libshell 上的操作全过滤掉了。
M=$T/big.maps
python3 - "$M" <<'PY'
import sys
with open(sys.argv[1], "w") as f:
    for i in range(3000):
        lo = 0xffff00000000 + i * 0x1000
        f.write("%x-%x r-xp 00000000 00:00 0 /tmp/f-%d.so\n" % (lo, lo + 0x1000, i))
PY
out=$(TB_SHELL_TRACE_MAPS=$M LD_PRELOAD=$DST_SO "$T/gnome-shell" 2>&1 || true)
ranges=$(printf '%s' "$out" | sed -n 's/.*lib_ranges=\([0-9]*\).*/\1/p')
if [ "${ranges:-0}" -ge 2000 ]; then
    say "  ok  maps 超过 64KB 也能完整解析（lib_ranges=$ranges）"
else
    say "  FAIL maps 解析仍被截断（lib_ranges=${ranges:-0}）"; fail=1
fi

# 运行中的 shell 用的是旧探针（本次修复前加载）时给个提示：重登后才更新
line=$(journalctl -b _COMM=gnome-shell --no-pager 2>/dev/null \
    | grep "probe loaded" | tail -1 || true)
if [ -n "$line" ]; then
    r=$(printf '%s' "$line" | sed -n 's/.*lib_ranges=\([0-9]*\).*/\1/p')
    if [ "${r:-0}" -ge 100 ]; then
        say "  ok  运行中 shell 的探针覆盖 ${r} 条库映射"
    else
        say "  WARN 运行中 shell 的探针只覆盖 ${r:-0} 条（旧版本被截断）；重登后应为数百条"
    fi
fi

if tb-shell-watch --check >/tmp/tb-shell-watch-check.txt 2>&1; then
    say "  ok  当前 shell 金丝雀检查通过：$(tr '\n' ' ' < /tmp/tb-shell-watch-check.txt)"
else
    say "  WARN 金丝雀检查未通过：$(tr '\n' ' ' < /tmp/tb-shell-watch-check.txt)"
fi
rm -f /tmp/tb-shell-watch-check.txt

[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say
say "完成。金丝雀从现在起就在看当前 shell（不需要重登）。"
say "探针（madvise/munmap 记录）要注销重登后才进到 shell："
say "  loginctl terminate-user alarm"
say "复查：journalctl -b -u tb-shell-watch -f"
say "回滚：systemctl disable --now tb-shell-watch && rm -f $DST_SO \\"
say "      /etc/systemd/user/org.gnome.Shell@user.service.d/50-tb-shell-trace.conf"
