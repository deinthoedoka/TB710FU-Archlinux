#!/usr/bin/env bash
set -euo pipefail

DIR="$(cd "$(dirname "$0")" && pwd)"
BK_DIR="/var/backups/tb710fu-rotate-threshold/$(date +%Y%m%d-%H%M%S)"

mkdir -p "$BK_DIR" /usr/local/lib /etc/pacman.d/hooks
if [ -f /usr/lib/iio-sensor-proxy ]; then
    cp -a /usr/lib/iio-sensor-proxy "$BK_DIR/iio-sensor-proxy.pre"
fi

install -m 0755 "$DIR/files/usr/local/lib/tb-iio-sensor-proxy" /usr/local/lib/tb-iio-sensor-proxy
install -m 0755 /usr/local/lib/tb-iio-sensor-proxy /usr/lib/iio-sensor-proxy.new
mv -f /usr/lib/iio-sensor-proxy.new /usr/lib/iio-sensor-proxy

if [ ! -f /etc/tb-rotate-threshold.conf ]; then
    install -m 0644 "$DIR/files/etc/tb-rotate-threshold.conf" /etc/tb-rotate-threshold.conf
else
    echo "Keeping existing /etc/tb-rotate-threshold.conf (reference in $DIR/files/etc/tb-rotate-threshold.conf)"
fi

install -m 0644 "$DIR/files/etc/pacman.d/hooks/99-tb-iio-sensor-proxy.hook" /etc/pacman.d/hooks/99-tb-iio-sensor-proxy.hook

systemctl restart iio-sensor-proxy.service
echo "Installed TB710FU iio-sensor-proxy (backup in $BK_DIR)."
