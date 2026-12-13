#!/bin/bash
# Install the TB710FU gyroscope D-Bus bridge on the tablet (run as root).
# On-demand mode: no boot autostart; D-Bus activation starts it on first use,
# and it exits after 15 s idle unless a client holds a Subscribe() lease.
# Every pre-existing target is backed up with a timestamp before replacement.
set -euo pipefail

SRC_DIR="$(cd "$(dirname "$0")" && pwd)"
STAMP="$(date +%Y%m%d-%H%M%S)"
DBUS_CONF=/etc/dbus-1/system.d/org.tb710fu.Gyroscope.conf
ACTIVATION=/usr/share/dbus-1/system-services/org.tb710fu.Gyroscope.service
UNIT=/etc/systemd/system/tb-gyro.service
BIN=/usr/local/bin/tb-gyro
SRCDST=/usr/local/src/tb-gyro

backup() {
    local target="$1"
    if [ -e "$target" ] || [ -L "$target" ]; then
        cp -a "$target" "${target}.bak-${STAMP}"
        echo "backup: ${target}.bak-${STAMP}"
    fi
}

echo "== build =="
command -v gcc >/dev/null
command -v pkg-config >/dev/null
pkg-config --exists libssc || { echo "libssc dev headers missing" >&2; exit 1; }
gcc -O2 -Wall -Wextra -o "${SRC_DIR}/tb-gyro" "${SRC_DIR}/tb-gyro.c" \
    $(pkg-config --cflags --libs libssc gio-2.0) -lm

echo "== backup =="
backup "$BIN"
backup "$DBUS_CONF"
backup "$ACTIVATION"
backup "$UNIT"
if [ -d "$SRCDST" ]; then
    cp -a "$SRCDST" "${SRCDST}.bak-${STAMP}"
    echo "backup: ${SRCDST}.bak-${STAMP}"
fi

echo "== install =="
install -d "$SRCDST"
install -m 0644 "${SRC_DIR}/tb-gyro.c" "$SRCDST/tb-gyro.c"
install -m 0644 "${SRC_DIR}/org.tb710fu.Gyroscope.conf" "$SRCDST/"
install -m 0644 "${SRC_DIR}/org.tb710fu.Gyroscope.service" "$SRCDST/"
install -m 0644 "${SRC_DIR}/tb-gyro.service" "$SRCDST/"
install -m 0755 "${SRC_DIR}/tb-gyro" "$BIN"
install -m 0644 "${SRC_DIR}/org.tb710fu.Gyroscope.conf" "$DBUS_CONF"
install -m 0644 "${SRC_DIR}/org.tb710fu.Gyroscope.service" "$ACTIVATION"
install -m 0644 "${SRC_DIR}/tb-gyro.service" "$UNIT"

echo "== activate on-demand =="
systemctl daemon-reload
systemctl disable tb-gyro.service 2>/dev/null || true
systemctl stop tb-gyro.service 2>/dev/null || true
systemctl reload dbus.service || true

echo "== verify first-call activation =="
printf 'before call: '
systemctl is-active tb-gyro.service 2>/dev/null || echo inactive
busctl --system call org.tb710fu.Gyroscope /org/tb710fu/Gyroscope \
    org.tb710fu.Gyroscope GetAngularVelocity
sleep 1
printf 'after call: '
systemctl is-active tb-gyro.service 2>/dev/null || echo inactive
busctl --system get-property org.tb710fu.Gyroscope /org/tb710fu/Gyroscope \
    org.tb710fu.Gyroscope Available

# Leave it inactive; D-Bus will start it again on the next call.
systemctl stop tb-gyro.service 2>/dev/null || true

echo "== usage =="
echo "  busctl --system call org.tb710fu.Gyroscope /org/tb710fu/Gyroscope org.tb710fu.Gyroscope GetAngularVelocity"
echo "  busctl --system call ... Subscribe   # hold the service alive"
echo "  busctl --system call ... Unsubscribe # release"

echo "== uninstall =="
echo "systemctl disable --now tb-gyro.service; rm -f $UNIT $DBUS_CONF $ACTIVATION $BIN; rm -rf $SRCDST; systemctl daemon-reload; systemctl reload dbus.service"
