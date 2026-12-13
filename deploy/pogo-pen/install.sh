#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TARGET_KVER="7.2.6-tb710fu"
FORCE=0

for arg in "$@"; do
  case "$arg" in
    --force) FORCE=1 ;;
    -h|--help)
      echo "Usage: sudo $0 [--force]"
      echo "Installs integrated TB710FU pogo keyboard + active pen drivers and merged DTB."
      exit 0
      ;;
    *) echo "Unknown argument: $arg" >&2; exit 1 ;;
  esac
done

if [ "$(id -u)" -ne 0 ]; then
  echo "ERROR: run as root (sudo $0)" >&2
  exit 1
fi

CUR_KVER="$(uname -r)"
if [ "$CUR_KVER" != "$TARGET_KVER" ] && [ "$FORCE" -ne 1 ]; then
  echo "ERROR: running kernel is '$CUR_KVER', expected '$TARGET_KVER' (pass --force to override)" >&2
  exit 1
fi

BACKUP_ROOT="/var/backups/tb710fu-pogo-pen"
TS="$(date +%Y%m%d-%H%M%S)"
BDIR="$BACKUP_ROOT/$TS"
mkdir -p "$BDIR"

echo "==> Backing up existing files to $BDIR"
if [ -f /boot/sm8650-lenovo-tb710fu.dtb ]; then
  cp -a /boot/sm8650-lenovo-tb710fu.dtb "$BDIR/sm8650-lenovo-tb710fu.dtb.orig"
fi

MOD_ROOT="/lib/modules/$CUR_KVER"
NVT_ORIG="$(find "$MOD_ROOT" -name 'nvt_36xxx.ko*' 2>/dev/null | head -n 1 || true)"
if [ -n "$NVT_ORIG" ]; then
  echo "$NVT_ORIG" > "$BDIR/nvt_orig_path.txt"
  cp -a "$NVT_ORIG" "$BDIR/$(basename "$NVT_ORIG").orig"
fi

echo "==> Installing kernel modules"
mkdir -p "$MOD_ROOT/extra"
install -m 0644 "$SCRIPT_DIR/kernel/modules/lenovo_keyboard.ko" "$MOD_ROOT/extra/lenovo_keyboard.ko"

if [ -n "$NVT_ORIG" ]; then
  case "$NVT_ORIG" in
    *.zst)
      zstd -q -f -o "$NVT_ORIG" "$SCRIPT_DIR/kernel/modules/nvt_36xxx.ko"
      ;;
    *.xz)
      xz -c "$SCRIPT_DIR/kernel/modules/nvt_36xxx.ko" > "$NVT_ORIG"
      ;;
    *.gz)
      gzip -c "$SCRIPT_DIR/kernel/modules/nvt_36xxx.ko" > "$NVT_ORIG"
      ;;
    *)
      install -m 0644 "$SCRIPT_DIR/kernel/modules/nvt_36xxx.ko" "$NVT_ORIG"
      ;;
  esac
  echo "    Updated $NVT_ORIG"
else
  install -m 0644 "$SCRIPT_DIR/kernel/modules/nvt_36xxx.ko" "$MOD_ROOT/extra/nvt_36xxx.ko"
  echo "    Installed $MOD_ROOT/extra/nvt_36xxx.ko"
fi

depmod -a "$CUR_KVER"

echo "==> Installing modules-load and pen udev/hwdb fallback"
install -D -m 0644 "$SCRIPT_DIR/rootfs/etc/modules-load.d/lenovo-keyboard.conf" \
  /etc/modules-load.d/lenovo-keyboard.conf
install -D -m 0644 "$SCRIPT_DIR/rootfs/usr/lib/udev/hwdb.d/61-tb710fu-pen.hwdb" \
  /usr/lib/udev/hwdb.d/61-tb710fu-pen.hwdb
install -D -m 0644 "$SCRIPT_DIR/rootfs/usr/lib/udev/rules.d/61-tb710fu-pen.rules" \
  /usr/lib/udev/rules.d/61-tb710fu-pen.rules
systemd-hwdb update --usr 2>/dev/null || systemd-hwdb update || true

echo "==> Installing merged DTB to /boot/sm8650-lenovo-tb710fu.dtb"
install -m 0644 "$SCRIPT_DIR/dts/sm8650-lenovo-tb710fu.dtb" /boot/sm8650-lenovo-tb710fu.dtb
ln -sfn "$BDIR" "$BACKUP_ROOT/latest"
sync

echo "==> Done. Reboot to activate the new DTB and modules."
echo "    Rollback anytime with: sudo $SCRIPT_DIR/rollback.sh"
