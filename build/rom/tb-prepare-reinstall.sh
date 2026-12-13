#!/bin/bash
# tb-prepare-reinstall.sh — run ON the tablet (root) before reinstalling this ROM.
#
# The installer's initramfs boots an on-disk partition named `arch` in
# preference to the NBD installer, and the dual installer refuses to run while
# an `arch` partition exists.  On a device that already ran this ROM the stock
# `userdata` partition was renamed to `arch` by the installer, so a reinstall
# or a single->dual switch needs the entry renamed BACK:
#
#   arch -> userdata, with the Android userdata type GUID (A03A) restored
#
# Only GPT metadata is touched — the filesystem and its bytes stay untouched
# until the installer reformats them.  A fresh GPT backup is written first.
#
#   CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh
set -euo pipefail
DISK=${DISK:-/dev/sda}
ANDROID_UD_TYPE=1B81E7E6-F50D-419B-A739-2AEEF8DA3335

[ "${CONFIRM:-}" = yes ] || { echo "read the README reinstall section first, then run: CONFIRM=yes $0"; exit 1; }
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }

ARCH_N=$(lsblk -rn -o NAME,PARTLABEL "$DISK" | awk '$2=="arch"{print $1; exit}')
UD_N=$(lsblk -rn -o NAME,PARTLABEL "$DISK" | awk '$2=="userdata"{print $1; exit}')
if [ -z "$ARCH_N" ]; then
  if [ -n "$UD_N" ]; then
    echo "nothing to prepare: a userdata partition already exists ($UD_N)"
    exit 0
  fi
  echo "neither arch nor userdata partition found on $DISK — refusing"
  exit 1
fi
if [ -n "$UD_N" ]; then
  echo "both arch ($ARCH_N) and userdata ($UD_N) exist — unexpected layout, refusing"
  exit 1
fi

IDX=$(sed 's/[^0-9]//g' <<<"$ARCH_N")
STAMP=$(date +%Y%m%d-%H%M%S)
BACKUP=/root/gpt-sda-before-reinstall-$STAMP.gpt
sgdisk -b "$BACKUP" "$DISK"
echo "GPT backup: $BACKUP  sha256 $(sha256sum "$BACKUP" | cut -d' ' -f1)"
sgdisk -c "$IDX:userdata" -t "$IDX:$ANDROID_UD_TYPE" "$DISK"
sgdisk -v "$DISK" >/dev/null 2>&1 || true
echo "renamed $ARCH_N (index $IDX) -> userdata, type GUID restored for ZUXOS"
lsblk -rn -o NAME,SIZE,PARTLABEL "$DISK" | grep -E 'userdata|arch' || true
echo
echo "Now: power off, hold power+volume-down into the bootloader, plug USB,"
echo "then run flash_single / flash_dual on the PC. The installer will reformat"
echo "everything from scratch."
