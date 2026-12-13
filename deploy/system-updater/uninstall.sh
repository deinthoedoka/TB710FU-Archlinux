#!/bin/bash
set -euo pipefail

# TB710FU System Updater uninstaller (run as root on the tablet).
# Preserves /var/backups/tb710fu-update/ boot backups for safety.

USER_NAME="${TB_USER:-alarm}"
USER_UID="$(id -u "$USER_NAME")"

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root." >&2
    exit 1
fi

if [ -S "/run/user/$USER_UID/bus" ]; then
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user disable --now tb-update-check.timer" 2>/dev/null || true
fi

systemctl disable --now tb-updaterd.socket tb-updaterd.service 2>/dev/null || true

rm -f /etc/systemd/system/tb-updaterd.socket \
      /etc/systemd/system/tb-updaterd.service \
      /etc/systemd/user/tb-update-check.service \
      /etc/systemd/user/tb-update-check.timer \
      /etc/polkit-1/rules.d/50-tb-updater.rules \
      /usr/share/polkit-1/actions/org.tb710fu.updater.policy \
      /usr/local/lib/libtb-settings-updater.so \
      /usr/local/bin/tb-updaterd \
      /usr/local/bin/tb-updater-ctl \
      /usr/local/bin/tb-update-notify \
      /usr/local/libexec/tb-updater/flash-bootimg \
      /etc/pacman.d/tb710fu-mirrorlist
rm -rf /etc/systemd/user/tb-update-check.timer.d /usr/local/libexec/tb-updater

systemctl daemon-reload
pkill -x gnome-control-c 2>/dev/null || true

echo "==> TB710FU System Updater removed (backups in /var/backups/tb710fu-update preserved)."
