#!/bin/bash
# 安装 TB710FU 快捷设置「自动亮度」开关。需要 root。
# 用法：bash install.sh            # 装到 /usr/share（system 扩展，多用户/libexec 风格一致）
#       TARGET_USER=alarm bash install.sh  # 装到指定用户目录
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
UUID=tb-als-toggle@tb710fu
TARGET_USER=${TARGET_USER:-}

if [ -n "$TARGET_USER" ]; then
    EXT="/home/$TARGET_USER/.local/share/gnome-shell/extensions/$UUID"
    OWNER=(-o "$TARGET_USER" -g "$TARGET_USER")
else
    EXT="/usr/share/gnome-shell/extensions/$UUID"
    OWNER=()
fi

echo "== 安装扩展到 $EXT =="
install -d "${OWNER[@]}" "$EXT" "$EXT/icons"
# 先清空图标目录：源里删掉的旧图标不会自动从目标消失，留着会白占一份
rm -f "$EXT/icons/"*.svg
install -m 0644 "${OWNER[@]}" "$HERE/$UUID/metadata.json" "$EXT/"
install -m 0644 "${OWNER[@]}" "$HERE/$UUID/extension.js" "$EXT/"
install -m 0644 "${OWNER[@]}" "$HERE/$UUID/icons/"*.svg "$EXT/icons/"

# 两个安装位置同时存在会互相干扰（shell 只认先找到的那个），清掉另一份
if [ -n "$TARGET_USER" ]; then
    rm -rf "/usr/share/gnome-shell/extensions/$UUID"
else
    for d in /home/*/.local/share/gnome-shell/extensions/"$UUID"; do
        [ -e "$d" ] && rm -rf "$d"
    done
fi

echo "== 检查语法 =="
# gjs 的 import() 解析不了 resource:// 开头的 shell 内部模块，在目标机上跑必然
# 报 "Module not found"，不能当语法检查用。真正有效的检查在仓库里：
#   node --check（去掉 import 行）+ tests/test-extension.mjs（mock 环境实跑）
if command -v node >/dev/null 2>&1; then
    sed 's/^import .*$//' "$EXT/extension.js" > /tmp/.tb-als-toggle-check.mjs
    if node --check /tmp/.tb-als-toggle-check.mjs; then
        echo "扩展语法检查通过"
    else
        echo "ERROR: 扩展语法有误"; rm -f /tmp/.tb-als-toggle-check.mjs; exit 1
    fi
    rm -f /tmp/.tb-als-toggle-check.mjs
else
    echo "（目标机没有 node，跳过语法检查；请在本仓库内跑 tests/）"
fi

echo
echo "完成。装好后必须重启 shell 才认（GNOME Shell 只在启动时扫描扩展目录）："
echo "  systemctl restart gdm        # 或整机重启"
echo "然后确认："
echo "  gnome-extensions info $UUID"
