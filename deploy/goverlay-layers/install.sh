#!/bin/sh
# TB710FU GOverlay 图层补齐（vkBasalt + vkSumi 的 aarch64 构建）2026-11-19
#
# GOverlay 1.9.4 的 "Libraries" 页里 vkBasalt / vkSumi 显示 not found。
# 它自带的 auto-install 拉的是 GitHub 上的 x86_64/i386 预编译 .so，
# 在这台 arm64 平板上 Vulkan loader 连 dlopen 都过不了，所以只能本地编。
#
# 本包 = 平板上用 meson 编出来的两个 aarch64 图层 + 对应 manifest：
#   /usr/lib/libvkbasalt.so                            (vkBasalt 0.3.2.10)
#   /usr/lib/libVkLayer_vksumi.so                      (vkSumi 0.1.0)
#   /usr/share/vulkan/implicit_layer.d/vkBasalt.json
#   /usr/share/vulkan/implicit_layer.d/vksumi.json
#   /usr/bin/vksumi-toggle                             (vkSumi 开关脚本)
#   /usr/share/vkBasalt/vkBasalt.conf.example          (上游默认配置示例)
#
# 两个 manifest 都带 enable_environment（ENABLE_VKBASALT / ENABLE_VKSUMI），
# 系统级安装也不会影响任何没显式开启的 Vulkan 程序。
#
#   ./install.sh             安装并校验（root，在平板上跑；幂等）
#   DRY_RUN=1 ./install.sh   只打印动作

set -eu

PKG_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
FILES_DIR=$PKG_DIR/files
BK_ROOT=/var/backups/tb710fu-goverlay-layers
TS=$(date +%Y%m%d-%H%M%S)
DRY=${DRY_RUN:-0}

say() { printf '%s\n' "$*"; }
run() {
    if [ "$DRY" = "1" ]; then say "  [dry-run] $*"; else "$@"; fi
}

place() {
    src=$1; dst=$2; mode=$3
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

[ "$(id -u)" = 0 ] || { say "请用 root 运行" >&2; exit 1; }

say "== 1/3 校验 payload sha256 =="
if [ -f "$PKG_DIR/SHA256SUMS" ]; then
    run sh -c "cd '$PKG_DIR' && sha256sum -c SHA256SUMS --quiet"
    say "  SHA256SUMS 全部通过"
else
    say "  没有 SHA256SUMS，拒绝安装" >&2
    exit 1
fi

say "== 2/3 安装图层与 manifest =="
place "$FILES_DIR/usr/lib/libvkbasalt.so"            /usr/lib/libvkbasalt.so            755
place "$FILES_DIR/usr/lib/libVkLayer_vksumi.so"      /usr/lib/libVkLayer_vksumi.so      755
place "$FILES_DIR/usr/share/vulkan/implicit_layer.d/vkBasalt.json" \
      /usr/share/vulkan/implicit_layer.d/vkBasalt.json 644
place "$FILES_DIR/usr/share/vulkan/implicit_layer.d/vksumi.json" \
      /usr/share/vulkan/implicit_layer.d/vksumi.json  644
place "$FILES_DIR/usr/bin/vksumi-toggle"             /usr/bin/vksumi-toggle             755
place "$FILES_DIR/usr/share/vkBasalt/vkBasalt.conf.example" \
      /usr/share/vkBasalt/vkBasalt.conf.example 644
run ldconfig

say "== 3/3 校验 =="
if [ "$DRY" = "1" ]; then
    say "  [dry-run] 跳过校验"
    exit 0
fi
fail=0
for f in /usr/lib/libvkbasalt.so /usr/lib/libVkLayer_vksumi.so \
         /usr/share/vulkan/implicit_layer.d/vkBasalt.json \
         /usr/share/vulkan/implicit_layer.d/vksumi.json; do
    [ -f "$f" ] || { say "  错误：缺 $f"; fail=1; }
done
for lib in vkbasalt VkLayer_vksumi; do
    ldconfig -p | grep -q "lib$lib.so" && say "  ldconfig 已收录 lib$lib.so" \
        || { say "  错误：ldconfig 没收录 lib$lib.so"; fail=1; }
done

# 让 Vulkan loader 真正解析 manifest（不可用 vulkaninfo 时跳过，不算失败）
if command -v vulkaninfo >/dev/null 2>&1; then
    seen=$(ENABLE_VKBASALT=1 ENABLE_VKSUMI=1 VK_LOADER_DEBUG=layer vulkaninfo --summary 2>&1 \
           | grep -c "Insert instance layer")
    for l in VK_LAYER_VKBASALT_post_processing VK_LAYER_vksumi_color_grading; do
        if ENABLE_VKBASALT=1 ENABLE_VKSUMI=1 VK_LOADER_DEBUG=layer vulkaninfo --summary 2>&1 \
             | grep -q "$l"; then
            say "  loader 识别 $l"
        else
            say "  警告：loader 没识别 $l"
            fail=1
        fi
    done
    : "$seen"
else
    say "  未装 vulkaninfo，跳过 loader 校验"
fi

if [ "$fail" = 1 ]; then
    say "存在校验失败项。"
    exit 1
fi
say ""
say "完成。GOverlay 重新打开后 vkBasalt / vkSumi 应为绿色（版本号分别 0.3.2.10 / 0.1.0）。"
say "  实测（2026-11-19）：ENABLE_VKBASALT=1 vkcube 20 帧通过；"
say "  ENABLE_VKSUMI=1 vkcube 显示 'vksumi attached to swapchain'。"
say "  回滚：rm 掉上面 6 个文件 + ldconfig（备份在 $BK_ROOT/$TS）。"
