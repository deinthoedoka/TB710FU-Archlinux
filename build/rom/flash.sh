#!/bin/bash
# flash.sh v3 - install the TB710FU Arch ROM (single/dual) from Linux/WSL2.
#
#   ./flash.sh dual     keep ZUXOS; shrink userdata, create an adaptive arch partition
#   ./flash.sh single   erase Android data; rename userdata to arch and use it whole
#
# The script writes boot_a only with fastboot.  The rootfs is served over USB-NBD
# from this PC; the installer inside the boot image partitions the UFS, copies the
# rootfs, writes the final boot_a and reboots to the bootloader.  The script then
# finishes with `fastboot reboot`.
#
# Windows users: run scripts\flash_single.cmd / scripts\flash_dual.cmd instead.
#
# Reinstall on a device that already runs this ROM: first execute
#   sudo CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh
# ON THE TABLET (renames the `arch` GPT entry back to `userdata`), otherwise
# the installer boot image would boot the old system instead of the installer.
#
# Requirements: fastboot, python3, zstd, an unlocked bootloader, a data-capable
# USB cable and (for dual) a backup of any Android data you care about.
set -euo pipefail

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
MODE=${1:-}
case "$MODE" in
  dual|single) ;;
  *) echo "usage: $0 dual|single"; exit 2 ;;
esac

BOOT=$HERE/images/$MODE/boot_install_$MODE.img
ROOTFS_ZST=$HERE/images/rootfs/arch-nbd.img.zst
WORK=${WORK:-$HERE/work}
IMG=$WORK/arch-nbd.img
NBD_PORT=${NBD_PORT:-10809}
FASTBOOT=${FASTBOOT:-fastboot}
PYTHON=${PYTHON:-python3}

say() { printf '\n== %s\n' "$*"; }
die() { printf '\n!! %s\n' "$*" >&2; exit 1; }
getvar() { "$FASTBOOT" getvar "$1" 2>&1 | sed -n "s/^$1: //p" | head -1; }

for f in "$BOOT" "$ROOTFS_ZST" "$HERE/tools/nbd_server.py" "$HERE/checksums.txt"; do
  [ -f "$f" ] || die "missing $f"
done
command -v "$FASTBOOT" >/dev/null 2>&1 || die "fastboot not found (set FASTBOOT=...)"
command -v "$PYTHON" >/dev/null 2>&1 || die "python3 not found (set PYTHON=...)"
command -v zstd >/dev/null 2>&1 || die "zstd not found"

say "verify package hashes"
(cd "$HERE" && sha256sum -c checksums.txt) || die "checksums.txt mismatch"

say "check the device"
"$FASTBOOT" devices
PRODUCT=$(getvar product)
UNLOCKED=$(getvar unlocked)
[ -n "$PRODUCT" ] || die "no fastboot device; enter the bootloader first (power+volume-down)"
echo "product=$PRODUCT unlocked=$UNLOCKED"
# The bootloader answers "topaz_prc_wifi" (Lenovo's internal codename) rather
# than the marketing name; other labels may report TB710FU or sm8650.
case "$PRODUCT" in
  *TB710FU*|*tb710fu*|*sm8650*|*SM8650*|*topaz_*) ;;
  *) die "this does not look like a TB710FU (product=$PRODUCT); refusing" ;;
esac
[ "$UNLOCKED" = "yes" ] || die "bootloader is not unlocked; unlocking is a precondition"
SLOT=$(getvar current-slot)
[ "$SLOT" = "a" ] || die "current slot is ${SLOT:-unknown}; run \"fastboot set_active a\" first (metadata only), then rerun"

# Partition-state gate: an on-disk `arch` partition (device that already ran
# this ROM) must be renamed to `userdata` first, or the installer boot image
# boots the old system / the dual installer refuses.
ARCHSIZE=$(getvar partition-size:arch)
UDSIZE=$(getvar partition-size:userdata)
echo "userdata=$(echo "${UDSIZE:-none}") arch=$(echo "${ARCHSIZE:-none}")"
case "$ARCHSIZE" in
  ""|*"unknown"*|*"not found"*|*"FAILED"*) ;;
  *)
    if [ -z "${UDSIZE:-}" ]; then
      die "device already runs this ROM (arch partition, no userdata). Run on the tablet:
  sudo CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh
then reboot into the bootloader and rerun. See docs/reinstall.md."
    fi
    die "both arch and userdata partitions exist - unexpected layout; see docs/risks.md" ;;
esac

if [ "$MODE" = dual ]; then
  cat <<'EOF'

This will:
  * shrink the Android `userdata` partition and create an `arch` partition in
    the free tail (ZUXOS keeps at least 40 GiB; Arch gets the rest, so 8+128,
    8+256, 12+256 and 12+512 boards each use their own capacity; Arch must be
    at least 32 GiB)
  * factory-reset ZUXOS's userdata/metadata (Android data will be lost and is
    NOT restorable afterwards - QTEE anti-rollback)
  * install Arch in the new partition; boot_a gets the kShim dual menu
  * keep persist/modemst/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore/
    super/vbmeta*/dtbo/init_boot/vendor_boot untouched

Back up anything you need from Android before continuing. Battery >= 50%.
EOF
else
  cat <<'EOF'

This will:
  * erase ALL Android user data (the `userdata` partition is reformatted as Arch)
  * rename `userdata` to `arch` and install Arch there
  * keep persist/modemst/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore/
    super/vbmeta*/dtbo/init_boot/vendor_boot untouched

There is no Android left to boot after this. Battery >= 50%.
EOF
fi
printf '\nThis is irreversible. Type YES to continue: '
read -r answer
[ "$answer" = YES ] || die "aborted"

say "unpack the rootfs (one-time; needs ~30 GiB free under $WORK)"
mkdir -p "$WORK"
if [ ! -f "$IMG" ] || [ "$ROOTFS_ZST" -nt "$IMG" ]; then
  tmp=$IMG.tmp
  rm -f "$tmp"
  zstd -d -q -o "$tmp" "$ROOTFS_ZST"
  mv "$tmp" "$IMG"
fi
ls -lh "$IMG"

say "start the NBD server (port $NBD_PORT)"
rm -f "$WORK/nbd.log"
"$PYTHON" "$HERE/tools/nbd_server.py" --image "$IMG" --listen 0.0.0.0 \
  --port "$NBD_PORT" --verbose >"$WORK/nbd.log" 2>&1 &
NBD_PID=$!
cleanup() {
  kill "$NBD_PID" 2>/dev/null || true
  wait "$NBD_PID" 2>/dev/null || true
}
trap cleanup EXIT

say "write boot_install_$MODE.img to boot_a"
"$FASTBOOT" flash boot_a "$BOOT"
"$FASTBOOT" reboot

say "wait for the USB-NBD link (172.16.42.x on this PC)"
for i in $(seq 1 60); do
  if ip -4 addr 2>/dev/null | grep -q 'inet 172\.16\.42\.'; then
    echo "host USB address:"; ip -4 addr | grep 'inet 172\.16\.42\.' || true
    break
  fi
  sleep 2
done
if ! ip -4 addr 2>/dev/null | grep -q 'inet 172\.16\.42\.'; then
  echo "!! This PC has no 172.16.42.x address yet."
  echo "   The device assigns one over DHCP; if your NetworkManager ignores the new"
  echo "   USB interface, set it manually, e.g.:"
  echo "     sudo ip addr add 172.16.42.2/24 dev <usb-iface>; sudo ip link set <usb-iface> up"
fi

say "waiting for the installer (the device reboots to fastboot when done)"
sleep 20
DEADLINE=$(( $(date +%s) + 45*60 ))
while [ "$(date +%s)" -lt "$DEADLINE" ]; do
  if "$FASTBOOT" devices 2>/dev/null | grep -q .; then
    break
  fi
  sleep 5
done
if ! "$FASTBOOT" devices 2>/dev/null | grep -q .; then
  die "timed out waiting for the installer. Check the tablet screen and $WORK/nbd.log; do NOT unplug; see docs/risks.md"
fi

say "installer finished; rebooting into the installed system"
getvar current-slot || true
"$FASTBOOT" reboot
say "done"
echo "First boot can take a few minutes (GNOME + droidloom initialize the fresh cell)."
echo "Default password for alarm and root: tb710fu  (change it after first login)."
echo "Verify on the tablet:  tb-verify-clean.sh   (must print VERIFY-CLEAN: PASS)"
