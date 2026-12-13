#!/bin/bash
# Install the system-level fixes that came after the rootfs payload: modprobe quirks,
# udev rules, the UFS runtime-PM unit and the CJK font preference.
#
# 2026-11-19: the volume-key swap is gone.  It turned out the DTS mapping already
# matched the physical rocker, so swapping made the keys backwards; deploy/volume
# removes it and owns the volume OSD.  Do not add it back here.
set -euo pipefail
D=$(cd "$(dirname "$0")" && pwd)
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }

echo "== modprobe / udev / fonts"
install -Dm644 "$D/qcom-battmgr-current.conf" /etc/modprobe.d/qcom-battmgr-current.conf
install -Dm644 "$D/qcom-iris-noremove.conf" /etc/modprobe.d/qcom-iris-noremove.conf
install -Dm644 "$D/10-tb-quiet-console.conf" /etc/sysctl.d/10-tb-quiet-console.conf
install -Dm644 "$D/20-tb-no-show-status.conf" /etc/systemd/system.conf.d/20-tb-no-show-status.conf
install -Dm644 "$D/10-fastrpc.rules" /etc/udev/rules.d/10-fastrpc.rules
install -Dm644 "$D/90-tb-backlight.rules" /etc/udev/rules.d/90-tb-backlight.rules
install -Dm644 "$D/local.conf" /etc/fonts/local.conf

echo "== GNOME system defaults (extensions, power button, idle)"
install -Dm644 "$D/dconf/00-tb-power" /etc/dconf/db/local.d/00-tb-power
install -Dm644 "$D/dconf/10-tb-shell" /etc/dconf/db/local.d/10-tb-shell
dconf update

echo "== units"
install -Dm644 "$D/tb-ufs-pm.service" /etc/systemd/system/tb-ufs-pm.service

systemctl daemon-reload
systemctl enable --now tb-ufs-pm.service
udevadm control --reload || true
fc-cache -f >/dev/null 2>&1 || true
echo "done - the qcom_battmgr option applies on the next module load (or reboot)"
