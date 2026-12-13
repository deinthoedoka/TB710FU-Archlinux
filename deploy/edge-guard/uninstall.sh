#!/bin/bash
set -euo pipefail

USER_NAME="${TB_USER:-alarm}"
USER_UID="$(id -u "$USER_NAME")"

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root." >&2
    exit 1
fi

if [ -S "/run/user/$USER_UID/bus" ]; then
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user disable --now tb-edge-orient.service" 2>/dev/null || true
fi

systemctl disable --now tb-edge-guard.service 2>/dev/null || true
rm -f /etc/systemd/system/tb-edge-guard.service \
      /etc/systemd/user/tb-edge-orient.service \
      /etc/udev/rules.d/70-tb-edge-guard-uaccess.rules \
      /usr/local/bin/tb-edge-guard \
      /usr/local/bin/tb-edge-orient \
      /usr/local/lib/libtb-settings-edge.so

systemctl daemon-reload
udevadm control --reload-rules
pkill -x gnome-control-c 2>/dev/null || true
echo "TB710FU Edge Mistouch Guard uninstalled. Raw NVTCapacitiveTouchScreen is active directly."
