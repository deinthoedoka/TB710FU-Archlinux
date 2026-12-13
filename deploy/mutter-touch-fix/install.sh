#!/bin/sh
# TB710FU：mutter 触摸 grab 序列化空指针修复（xdg_activation 崩溃链，2026-11-20）
#
# 崩溃：点击 dock/应用网格图标激活已运行窗口时，GNOME Shell 以该次触摸的
# serial 发 xdg_activation.activate；若该触摸曾被 cancel（focus_surface 已被
# 清空但 touch_info 条目仍留在哈希表），mutter 51.1 的 touch_can_grab_surface
# 解引用 NULL focus_surface → gnome-shell SIGSEGV 整体重启。
#
# 上游 main 已修（touch_can_grab_surface 开头加 NULL 检查），本包把这一行
# 回移进 51.1-1 的 libmutter 二进制：4 条指令，其中 3 条写进
# _Unwind_Resume 调用之后的死填充区（全代码段扫描确认无任何跳转/引用落入）。
#
# 针对且仅针对 mutter 51.1-1（按整文件 sha256 锁定）。mutter 升级会覆盖
# 补丁，升级后本包会拒绝执行（hash 不符），需按新版本重新定位。
#
#   ./install.sh                 安装（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh       只打印动作

set -eu

LIB=/usr/lib/libmutter-51.so.0.0.0
BK_ROOT=/var/backups/tb710fu-mutter-touchfix
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}
# mutter 51.1-1（2026-11-20 平板实装）
EXPECT_SHA=9154287cee93459ffc6b489a93dcca8d123065d90a36b84b79a1cbb8c70929d0

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行"; exit 1; }

say "== 1/5 确认目标文件与版本 =="
[ -f "$LIB" ] || { say "  错误: 找不到 $LIB"; exit 1; }
REAL_SHA=$(sha256sum "$LIB" | awk '{print $1}')
if [ "$REAL_SHA" = "$EXPECT_SHA" ]; then
    say "  ok  mutter 51.1-1（sha256 匹配）"
elif python3 - "$LIB" <<'EOF'
import struct, sys
f = open(sys.argv[1], 'rb')
patched = [0xb40005e2, 0xf9400042, 0x14000003, 0x17fffffc]
for i, off in enumerate((0x26b874, 0x26b878, 0x26b87c, 0x26b884)):
    f.seek(off)
    if struct.unpack('<I', f.read(4))[0] != patched[i]:
        sys.exit(1)
EOF
then
    say "  ok  已打过本补丁（幂等，无需重复安装）"
    exit 0
else
    say "  错误: libmutter sha256 不符（可能是 mutter 已升级）"
    say "        本补丁偏移只对 mutter 51.1-1 有效，请按新版本重新定位"
    exit 1
fi

say "== 2/5 校验原始指令 =="
if ! python3 - "$LIB" <<'EOF'
import struct, sys
f = open(sys.argv[1], 'rb')
orig = [0xd503201f, 0xd503201f, 0xd503201f, 0xf9400042]
for i, off in enumerate((0x26b874, 0x26b878, 0x26b87c, 0x26b884)):
    f.seek(off)
    if struct.unpack('<I', f.read(4))[0] != orig[i]:
        print(f'  @0x{off:x} 指令与预期不符', file=sys.stderr)
        sys.exit(1)
EOF
then
    say "  错误: 原始指令校验失败，拒绝打补丁"
    exit 1
fi
say "  ok  0x26b874/78/7c nop×3 + 0x26b884 ldr x2,[x2] 全部符合"

say "== 3/5 备份原件 =="
run mkdir -p "$BK_ROOT/$TS"
run cp -a "$LIB" "$BK_ROOT/$TS/"
say "  ok  $BK_ROOT/$TS/"

say "== 4/5 打补丁（touch_can_grab_surface 开头加 NULL 检查）=="
run python3 - "$LIB" <<'EOF'
import struct, sys
f = open(sys.argv[1], 'r+b')
patches = [
    (0x26b874, 0xb40005e2),  # cbz x2, 0x26b930   focus_surface==NULL -> return FALSE
    (0x26b878, 0xf9400042),  # ldr x2, [x2]       focus_surface->surface
    (0x26b87c, 0x14000003),  # b   0x26b888       回到原流程
    (0x26b884, 0x17fffffc),  # b   0x26b874       跳入死填充区的跳板
]
for off, insn in patches:
    f.seek(off)
    f.write(struct.pack('<I', insn))
f.close()
EOF
if [ "$DRY" = "1" ]; then
    say "  ok  [dry-run] 跳过写入与复核"
else
    if python3 - "$LIB" <<'EOF'
import struct, sys
f = open(sys.argv[1], 'rb')
patched = [0xb40005e2, 0xf9400042, 0x14000003, 0x17fffffc]
for i, off in enumerate((0x26b874, 0x26b878, 0x26b87c, 0x26b884)):
    f.seek(off)
    if struct.unpack('<I', f.read(4))[0] != patched[i]:
        sys.exit(1)
EOF
    then
        say "  ok  4 条指令写入并复核通过"
    else
        say "  错误: 补丁复核失败，请用备份恢复: $BK_ROOT/$TS/"
        exit 1
    fi
fi

say "== 5/5 收尾 =="
say "  done。gnome-shell 已映射旧页，注销重登（或重启）后生效。"
say "  注意：mutter 包升级会覆盖本补丁，届时本包会因 sha256 不符而拒绝执行。"
