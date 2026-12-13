#!/bin/bash
set -euo pipefail

# TB710FU System Updater installer (run as root on the tablet).
# Installs:
#   - /usr/local/bin/tb-updaterd (socket-activated root daemon)
#   - /usr/local/bin/tb-updater-ctl (CLI client)
#   - /usr/local/bin/tb-update-notify (user-session background notifier)
#   - /usr/local/libexec/tb-updater/flash-bootimg (safe boot.img flasher)
#   - /usr/local/lib/libtb-settings-updater.so (GNOME Settings -> System plugin)
#   - systemd socket/service/timer + Polkit policy/rule
#
# Preserves /usr/local/bin/gnome-control-center wrapper (chains with existing
# libtb-settings-*.so plugins automatically).

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
USER_NAME="${TB_USER:-alarm}"
USER_UID="$(id -u "$USER_NAME")"
USER_HOME="$(getent passwd "$USER_NAME" | cut -d: -f6)"

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root." >&2
    exit 1
fi

echo "==> Compiling libtb-settings-updater.so"
mkdir -p /usr/local/lib /usr/local/libexec/tb-updater
gcc -O2 -Wall -Wextra -shared -fPIC \
    -o /usr/local/lib/libtb-settings-updater.so.new \
    "$SCRIPT_DIR/tb-settings-updater.c" \
    $(pkg-config --cflags --libs gtk4 libadwaita-1 json-glib-1.0) -ldl
chmod 0755 /usr/local/lib/libtb-settings-updater.so.new
mv -f /usr/local/lib/libtb-settings-updater.so.new /usr/local/lib/libtb-settings-updater.so

echo "==> Installing updater binaries & helpers"
install -m 0755 "$SCRIPT_DIR/tb-updaterd" /usr/local/bin/tb-updaterd
install -m 0755 "$SCRIPT_DIR/tb-updater-ctl" /usr/local/bin/tb-updater-ctl
install -m 0755 "$SCRIPT_DIR/tb-update-notify" /usr/local/bin/tb-update-notify
install -m 0755 "$SCRIPT_DIR/flash-bootimg" /usr/local/libexec/tb-updater/flash-bootimg

echo "==> Checking GNOME Settings wrapper (preserving auto-scan chain)"
if [ ! -x /usr/local/bin/gnome-control-center ] || ! grep -q 'libtb-settings-\*.so' /usr/local/bin/gnome-control-center; then
    cat > /usr/local/bin/gnome-control-center <<'EOF'
#!/bin/sh
# TB710FU GNOME Settings wrapper: auto-load all installed libtb-settings-*.so
# native plugins (face unlock, edge mistouch guard, system updater, etc.) via LD_PRELOAD.
_tb_preload=""
for _so in /usr/local/lib/libtb-settings-*.so; do
    [ -r "$_so" ] || continue
    _tb_preload="${_tb_preload:+${_tb_preload}:}${_so}"
done
if [ -n "$_tb_preload" ]; then
    export LD_PRELOAD="${_tb_preload}${LD_PRELOAD:+:$LD_PRELOAD}"
fi
exec /usr/bin/gnome-control-center "$@"
EOF
    chmod 0755 /usr/local/bin/gnome-control-center
fi

mkdir -p "$USER_HOME/.local/share/dbus-1/services"
if [ ! -f "$USER_HOME/.local/share/dbus-1/services/org.gnome.Settings.service" ]; then
    cat > "$USER_HOME/.local/share/dbus-1/services/org.gnome.Settings.service" <<'EOF'
[D-BUS Service]
Name=org.gnome.Settings
Exec=/usr/local/bin/gnome-control-center --gapplication-service
EOF
    chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.local/share/dbus-1"
fi

echo "==> Installing Polkit policy & rule"
install -m 0644 "$SCRIPT_DIR/org.tb710fu.updater.policy" \
    /usr/share/polkit-1/actions/org.tb710fu.updater.policy
install -m 0644 "$SCRIPT_DIR/50-tb-updater.rules" \
    /etc/polkit-1/rules.d/50-tb-updater.rules

echo "==> Installing systemd socket, service, and user timer"
install -m 0644 "$SCRIPT_DIR/tb-updaterd.socket" /etc/systemd/system/tb-updaterd.socket
install -m 0644 "$SCRIPT_DIR/tb-updaterd.service" /etc/systemd/system/tb-updaterd.service
mkdir -p /etc/systemd/user
install -m 0644 "$SCRIPT_DIR/tb-update-check.service" /etc/systemd/user/tb-update-check.service
install -m 0644 "$SCRIPT_DIR/tb-update-check.timer" /etc/systemd/user/tb-update-check.timer

systemctl daemon-reload
systemctl stop tb-updaterd.service 2>/dev/null || true
systemctl enable --now tb-updaterd.socket
systemctl restart tb-updaterd.socket

echo "==> Enabling background update check timer for $USER_NAME"
if [ -S "/run/user/$USER_UID/bus" ]; then
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user daemon-reload"
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user enable --now tb-update-check.timer"
else
    mkdir -p "$USER_HOME/.config/systemd/user/timers.target.wants"
    ln -sf /etc/systemd/user/tb-update-check.timer \
        "$USER_HOME/.config/systemd/user/timers.target.wants/tb-update-check.timer"
    chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.config/systemd"
fi

# Initialize config/pacman files by triggering one status query
/usr/local/bin/tb-updater-ctl status >/dev/null || true

# Close any background gnome-control-center instance so next open loads the new plugin
pkill -x gnome-control-c 2>/dev/null || true

echo "==> Done! Open GNOME Settings -> 系统 -> 系统更新"
