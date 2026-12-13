#!/bin/bash
# 安装 TB710FU 快捷设置手电筒。需要 root，且需同目录下的源文件。
# 前置：tb_flash_overlay.ko 已在 /lib/modules/$(uname -r)/extra/（见 work/flash-torch-20261126/）。
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
LED=/sys/class/leds/tb710fu:flash:rear
TARGET_USER=${TARGET_USER:-alarm}

[ -d "$LED" ] || { echo "ERROR: $LED 不存在，先装 tb_flash_overlay 模块"; exit 1; }

echo "== D-Bus 守护 =="
install -m 0755 "$HERE/tb-torch-daemon.py" /usr/local/libexec/tb-torch-daemon
install -m 0644 "$HERE/tb-torch.service" /etc/systemd/system/tb-torch.service
install -m 0644 "$HERE/org.tb710fu.Torch1.conf" /usr/share/dbus-1/system.d/
systemctl daemon-reload
systemctl reload dbus 2>/dev/null || systemctl restart dbus
systemctl enable --now tb-torch.service

echo "== LED 开机自加载 =="
install -m 0644 "$HERE/tb-flash.conf" /etc/modules-load.d/tb-flash.conf

echo "== GNOME 扩展 =="
EXT=/home/$TARGET_USER/.local/share/gnome-shell/extensions/torch@tb710fu
install -d -o "$TARGET_USER" -g "$TARGET_USER" "$EXT"
install -m 0644 -o "$TARGET_USER" -g "$TARGET_USER" "$HERE/torch@tb710fu/metadata.json" "$EXT/"
install -m 0644 -o "$TARGET_USER" -g "$TARGET_USER" "$HERE/torch@tb710fu/extension.js" "$EXT/"
# 系统目录若有同 uuid 副本会互相干扰，删掉
rm -rf /usr/share/gnome-shell/extensions/torch@tb710fu

echo
echo "完成。状态："
systemctl is-active tb-torch || true
busctl --system call org.tb710fu.Torch1 /org/tb710fu/Torch1 \
  org.tb710fu.Torch1 GetBrightnesses 2>/dev/null || true
echo
echo "扩展需重启 shell/整机后生效（GNOME Shell 缓存 ES module，改文件不重载）："
echo "  sudo -u $TARGET_USER gnome-extensions enable torch@tb710fu"
