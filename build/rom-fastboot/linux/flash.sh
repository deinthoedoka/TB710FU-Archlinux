#!/usr/bin/env bash
# TB710FU Arch Linux 纯 Fastboot 刷机（Linux 宿主机版）
# 对应 Windows 的 flash.ps1 / flash.bat，命令序列完全一致。
# 警告：flash userdata 会清空平板全部用户数据！
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
FB="${FASTBOOT:-fastboot}"
IMG="$ROOT/images"

say() { printf '\n==> %s\n' "$*"; }

command -v "$FB" >/dev/null 2>&1 || { echo "找不到 fastboot，请安装 android-tools 或设 FASTBOOT=/path/to/fastboot"; exit 1; }

say "1. 检查设备"
DEVS="$($FB devices | awk 'NF==2 && $2=="fastboot" {print $1}')"
N=$(echo "$DEVS" | grep -c . || true)
[ "$N" -eq 1 ] || { echo "需要恰好 1 台 fastboot 设备，当前 $N 台："; echo "$DEVS"; exit 1; }
SERIAL="$DEVS"
echo "设备: $SERIAL"

say "2. 确认 Bootloader 已解锁"
$FB -s "$SERIAL" getvar unlocked 2>&1 | grep -i "unlocked:" || true

say "3. 校验镜像 SHA256"
( cd "$ROOT" && sha256sum -c checksums.txt )

say "4. 即将清空全部用户数据并刷入全新系统（userdata）"
read -r -p "确认请输入大写 YES: " ans
[ "$ans" = "YES" ] || { echo "已取消"; exit 0; }

say "5. set_active a"
$FB -s "$SERIAL" set_active a

say "6. flash misc（清零 BCB 启动标志）"
$FB -s "$SERIAL" flash misc "$IMG/misc_zero.img"

say "7. flash boot_a（U-Boot 引导程序）"
$FB -s "$SERIAL" flash boot_a "$IMG/boot_a.img"

say "8. flash userdata（全新 Arch Linux + GNOME + 干净内核 #10，约 6.7GiB）"
$FB -s "$SERIAL" flash userdata "$IMG/rootfs.img"

say "9. reboot"
$FB -s "$SERIAL" reboot || true

say "完成。首次开机 30~60 秒自动扩容后进入 GNOME 欢迎界面。"
