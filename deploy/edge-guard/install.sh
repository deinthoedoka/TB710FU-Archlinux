#!/bin/bash
set -euo pipefail

# TB710FU Edge Mistouch Guard installer (run as root on the tablet).
# Compiles tb-edge-guard and libtb-settings-edge.so natively, installs systemd
# units, udev rules, GNOME Settings wrapper & D-Bus override, and starts services.

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
USER_NAME="${TB_USER:-alarm}"
USER_UID="$(id -u "$USER_NAME")"
USER_HOME="$(getent passwd "$USER_NAME" | cut -d: -f6)"
BACKUP_DIR="/var/backups/tb710fu-edge-guard/$(date +%Y%m%d-%H%M%S)"

if [ "$(id -u)" -ne 0 ]; then
    echo "Please run as root." >&2
    exit 1
fi

echo "==> Backing up overwritten files to $BACKUP_DIR"
mkdir -p "$BACKUP_DIR"
for f in /usr/local/bin/gnome-control-center /usr/local/bin/tb-power-key \
         /usr/local/bin/tb-edge-guard /usr/local/lib/libtb-settings-edge.so; do
    [ -e "$f" ] && cp -a "$f" "$BACKUP_DIR/" || true
done

echo "==> Compiling tb-edge-guard"
gcc -O2 -Wall -Wextra -o /usr/local/bin/tb-edge-guard.new \
    "$SCRIPT_DIR/tb-edge-guard.c" -lm
chmod 0755 /usr/local/bin/tb-edge-guard.new

echo "==> Compiling libtb-settings-edge.so"
mkdir -p /usr/local/lib
gcc -O2 -Wall -Wextra -shared -fPIC \
    -o /usr/local/lib/libtb-settings-edge.so.new \
    "$SCRIPT_DIR/tb-settings-edge.c" \
    $(pkg-config --cflags --libs gtk4 libadwaita-1 json-glib-1.0) -lm -ldl
chmod 0755 /usr/local/lib/libtb-settings-edge.so.new

echo "==> Installing binaries and helper"
mv -f /usr/local/bin/tb-edge-guard.new /usr/local/bin/tb-edge-guard
mv -f /usr/local/lib/libtb-settings-edge.so.new /usr/local/lib/libtb-settings-edge.so
install -m 0755 "$SCRIPT_DIR/tb-edge-orient" /usr/local/bin/tb-edge-orient

echo "==> Installing GNOME Settings wrapper and D-Bus service override"
install -m 0755 "$SCRIPT_DIR/gnome-control-center-wrapper" /usr/local/bin/gnome-control-center
mkdir -p "$USER_HOME/.local/share/dbus-1/services"
cat > "$USER_HOME/.local/share/dbus-1/services/org.gnome.Settings.service" <<'EOF'
[D-BUS Service]
Name=org.gnome.Settings
Exec=/usr/local/bin/gnome-control-center --gapplication-service
EOF
chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.local/share/dbus-1"

echo "==> Installing udev rule for TB710FU TouchScreen"
install -m 0644 "$SCRIPT_DIR/70-tb-edge-guard-uaccess.rules" \
    /etc/udev/rules.d/70-tb-edge-guard-uaccess.rules
udevadm control --reload-rules

echo "==> Installing systemd units"
install -m 0644 "$SCRIPT_DIR/tb-edge-guard.service" /etc/systemd/system/tb-edge-guard.service
mkdir -p /etc/systemd/user
install -m 0644 "$SCRIPT_DIR/tb-edge-orient.service" /etc/systemd/user/tb-edge-orient.service
systemctl daemon-reload

echo "==> Ensuring tb-power-key also watches TB710FU TouchScreen"
if [ -f /usr/local/bin/tb-power-key ] && ! grep -q '"TB710FU TouchScreen"' /usr/local/bin/tb-power-key; then
    python3 -c '
p = "/usr/local/bin/tb-power-key"
s = open(p, encoding="utf-8").read()
needle = "\"NVTCapacitiveTouchScreen\","
if needle in s and "\"TB710FU TouchScreen\"" not in s:
    s = s.replace(needle, needle + "\n    \"TB710FU TouchScreen\",", 1)
    open(p, "w", encoding="utf-8").write(s)
    print("Patched tb-power-key AUX_DEVICE_NAMES")
'
fi

echo "==> Enabling and starting tb-edge-guard.service"
systemctl enable --now tb-edge-guard.service
systemctl restart tb-edge-guard.service

# Wait briefly for virtual device and trigger udev ACL
sleep 0.5
udevadm trigger --subsystem-match=input --action=change || true

echo "==> Enabling and starting tb-edge-orient.service (user $USER_NAME)"
if [ -S "/run/user/$USER_UID/bus" ]; then
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user daemon-reload"
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user enable --now tb-edge-orient.service"
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user restart tb-edge-orient.service"
    su "$USER_NAME" -c "XDG_RUNTIME_DIR=/run/user/$USER_UID DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$USER_UID/bus systemctl --user restart tb-power-key.service" 2>/dev/null || true
else
    mkdir -p "$USER_HOME/.config/systemd/user/graphical-session.target.wants"
    ln -sf /etc/systemd/user/tb-edge-orient.service \
        "$USER_HOME/.config/systemd/user/graphical-session.target.wants/tb-edge-orient.service"
    chown -R "$USER_NAME:$USER_NAME" "$USER_HOME/.config/systemd"
fi

# Close any background gnome-control-center instance so next open loads the new plugin
pkill -x gnome-control-c 2>/dev/null || true

echo "==> Done! Open GNOME Settings -> Displays -> 边缘防误触"
