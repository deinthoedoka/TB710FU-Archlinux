#!/bin/sh
# TB710FU: 修复 WPS 内嵌 CEF 无法启动（新建文档/登录页一直「加载中」）
#
#   根因：/usr/lib/office6/addons/cef/libm.so.6 是随包带的旧 glibc libm
#         （符号只到 GLIBC_2.31），而 wpsoffice 的 RPATH 让 addons/cef 排在
#         系统库前面，于是 CEF 解析系统 libcups.so.2（要 GLIBC_2.38）时
#         fatal 退出，promecefpluginhost 起不来 → 所有网页白屏/转圈。
#         打开本地文件、编辑器内 Ctrl+N 都不受影响（原生渲染路径）。
#
#   做法：把这个旧 libm.so.6 挪到 /var/backups/tb710fu-wps/（可回滚），
#         让动态链接器回退到系统 libm；再装一个 pacman hook，WPS 升级后
#         自动重做这一步。
#
#   ./install.sh                安装 + 立即修复 + 校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh      只打印动作
#
# 装完/修完要重启 WPS（本脚本不会自己去杀你的窗口）。

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
CEF_DIR=/usr/lib/office6/addons/cef
LIB=$CEF_DIR/libm.so.6
BK_ROOT=/var/backups/tb710fu-wps
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }

run() {
    if [ "$DRY" = "1" ]; then
        say "  [dry-run] $*"
    else
        "$@"
    fi
}

[ "$(id -u)" = 0 ] || { say "请用 root 运行（ssh root@… 后执行）"; exit 1; }

say "== 1/5 校验包完整性 =="
( cd "$PKG_DIR" && sha256sum -c SHA256SUMS --quiet ) \
    || { say "  错误: 包校验失败"; exit 1; }
say "  SHA256SUMS 全部通过"

say "== 2/5 检查前提 =="
if [ ! -e /usr/lib/office6/wpsoffice ]; then
    say "  错误: 没装 WPS（找不到 /usr/lib/office6/wpsoffice）"; exit 1
fi
say "  WPS: $(pacman -Q wps-office-cn 2>/dev/null || echo '未知版本')"

say "== 3/5 安装修复脚本与 pacman hook =="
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

install_file "$FILES_DIR/usr/local/bin/tb-wps-cef-fix" /usr/local/bin/tb-wps-cef-fix 755
install_file "$FILES_DIR/etc/pacman.d/hooks/wps-cef-libm.hook" \
    /etc/pacman.d/hooks/wps-cef-libm.hook 644

say "== 4/5 立即修复（移走旧 libm.so.6） =="
if [ -e "$LIB" ]; then
    say "  发现旧库：$LIB"
    run /usr/local/bin/tb-wps-cef-fix
else
    say "  已经是修好的状态（$LIB 不存在）"
fi

say "== 5/5 校验 =="
fail=0
if [ -e "$LIB" ]; then
    say "  FAIL 旧 libm.so.6 仍在"; fail=1
else
    say "  ok   addons/cef 里已无 libm.so.6（走系统 libm）"
fi
if [ -x /usr/local/bin/tb-wps-cef-fix ]; then
    say "  ok   /usr/local/bin/tb-wps-cef-fix 可执行"
else
    say "  FAIL 修复脚本不可执行"; fail=1
fi
if [ -r /etc/pacman.d/hooks/wps-cef-libm.hook ]; then
    say "  ok   pacman hook 已装（WPS 升级后自动重做）"
else
    say "  FAIL 缺 pacman hook"; fail=1
fi
# 真实判据：加载 libcef.so 时不再触发 GLIBC 版本错误
if command -v python3 >/dev/null 2>&1; then
    if LD_LIBRARY_PATH=$CEF_DIR python3 -c \
        'import ctypes,sys; l=ctypes.CDLL("/usr/lib/office6/addons/cef/libcef.so"); sys.exit(0 if l.cef_version_info(0)>0 else 1)' \
        >/dev/null 2>&1; then
        say "  ok   libcef.so 在 addons/cef 优先的搜索路径下可加载"
    else
        say "  FAIL libcef.so 仍加载失败（看 ldd / LD_DEBUG 输出）"; fail=1
    fi
fi
[ "$fail" = 0 ] || { say "校验失败" >&2; exit 1; }

say
say "修好了。**重启 WPS** 才生效（旧进程里 CEF 已经死透了）。"
say "自测：启动 WPS → 点「新建」→ 选「文字」，应直接出现空白文档；"
say "     右上角「立即登录」应能显示微信扫码页。"
say "CEF 自检：pgrep -af promecefpluginhost    # 应能看到 --type=zygote / gpu-process"
say "日志：/usr/lib/office6/addons/cef/debug.log"
say "回滚：mv $BK_ROOT/libm.so.6.* $LIB （把最近那份挪回去，然后重启 WPS）"
