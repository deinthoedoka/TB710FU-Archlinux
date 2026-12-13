#!/usr/bin/env bash
set -euo pipefail

if [ "$(id -u)" -ne 0 ]; then
  echo "ERROR: run as root (sudo $0 [backup_dir])" >&2
  exit 1
fi

BACKUP_ROOT="/var/backups/tb710fu-pogo-pen"
BDIR="${1:-$BACKUP_ROOT/latest}"
if [ ! -d "$BDIR" ]; then
  echo "ERROR: backup directory not found: $BDIR" >&2
  exit 1
fi

CUR_KVER="$(uname -r)"
MOD_ROOT="/lib/modules/$CUR_KVER"

echo "==> Restoring from $(readlink -f "$BDIR")"
if [ -f "$BDIR/sm8650-lenovo-tb710fu.dtb.orig" ]; then
  install -m 0644 "$BDIR/sm8650-lenovo-tb710fu.dtb.orig" /boot/sm8650-lenovo-tb710fu.dtb
  echo "    Restored /boot/sm8650-lenovo-tb710fu.dtb"
fi

if [ -f "$BDIR/nvt_orig_path.txt" ]; then
  NVT_ORIG="$(cat "$BDIR/nvt_orig_path.txt")"
  ORIG_FILE="$BDIR/$(basename "$NVT_ORIG").orig"
  if [ -f "$ORIG_FILE" ]; then
    install -m 0644 "$ORIG_FILE" "$NVT_ORIG"
    echo "    Restored $NVT_ORIG"
  fi
fi

rm -f "$MOD_ROOT/extra/lenovo_keyboard.ko" /etc/modules-load.d/lenovo-keyboard.conf
depmod -a "$CUR_KVER"
sync

echo "==> Rollback complete. Reboot to return to previous DTB/modules."
