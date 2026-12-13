#!/bin/bash
# build-on-tablet.sh - build a clean, OOBE-ready ext4 rootfs image natively on
# the live TB710FU tablet inside a loop file (zero changes to the live OS).
#
# Staging dir (/root/fastboot-rom-stage) must contain:
#   clean-rootfs-fastboot.sh
#   verify-fastboot-rootfs.sh
#
# Output: /root/fastboot-rom-build/arch-root.img (ext4, 4K blocks, LABEL=arch-root,
#         resize_inode prepared for online growth up to 1024 GiB, fstrim-zeroed).
set -euo pipefail

IMG=${IMG:-/root/fastboot-rom-build/arch-root.img}
SIZE=${SIZE:-12G}
MNT=${MNT:-/mnt/fb-build}
STAGE=${STAGE:-/root/fastboot-rom-stage}

say() { echo "== $*"; }
[ "$(id -u)" = 0 ] || { echo "run as root"; exit 1; }
for f in "$STAGE/clean-rootfs-fastboot.sh" "$STAGE/verify-fastboot-rootfs.sh"; do
  [ -f "$f" ] || { echo "missing staging file: $f"; exit 1; }
done

say "detach any previous build loop"
for l in $(losetup -j "$IMG" 2>/dev/null | cut -d: -f1); do
  umount -R "$MNT" 2>/dev/null || true
  losetup -d "$l" 2>/dev/null || true
done
umount -R "$MNT" 2>/dev/null || true
rm -f "$IMG"
mkdir -p "$(dirname "$IMG")" "$MNT"

say "create $SIZE ext4 image (4K blocks, LABEL=arch-root, online resize up to 1024G)"
truncate -s "$SIZE" "$IMG"
mkfs.ext4 -q -F -b 4096 -L arch-root -E resize=1024G "$IMG"
LOOP=$(losetup -f --show "$IMG")
mount -o noatime "$LOOP" "$MNT"

cleanup() {
  for d in run dev sys proc; do umount "$MNT/$d" 2>/dev/null || true; done
  umount "$MNT" 2>/dev/null || true
  losetup -d "$LOOP" 2>/dev/null || true
}
trap cleanup EXIT

say "rsync live root (excluding virtual fs, personal dirs, caches, excluded big trees)"
rsync -aHAXx --numeric-ids \
  --exclude=/proc --exclude=/sys --exclude=/dev --exclude=/run \
  --exclude=/tmp --exclude=/var/tmp --exclude=/mnt --exclude=/media \
  --exclude=/home --exclude=/root \
  --exclude=/opt/ZCode --exclude=/opt/localsend --exclude=/opt/QQ --exclude=/opt/wechat \
  --exclude=/usr/lib/office6 --exclude=/usr/lib/lazarus --exclude=/usr/lib/fpc \
  --exclude=/usr/lib/watt-toolkit --exclude='/usr/lib/Clash Verge' \
  --exclude=/var/cache --exclude=/var/log --exclude=/var/backups \
  --exclude=/var/lib/systemd/coredump \
  --exclude=/var/lib/clash-verge-service \
  --exclude=/var/lib/flatpak --exclude=/var/lib/plasmalogin \
  --exclude=/var/lib/NetworkManager --exclude=/var/lib/bluetooth \
  --exclude=/var/lib/upower --exclude=/var/lib/AccountsService \
  --exclude=/var/lib/colord --exclude=/var/lib/geoclue --exclude=/var/lib/gdm \
  --exclude=/var/lib/Steamcommunity_302 \
  --exclude=/var/lib/systemd/random-seed \
  --exclude=/etc/ssh/ssh_host_\* --exclude=/etc/machine-id \
  --exclude=/boot/tbboot --exclude='/boot/Image.bak-*' --exclude='/boot/Image.orig' \
  --exclude=/usr/share/doc --exclude=/usr/share/man \
  --exclude=/usr/share/gtk-doc --exclude=/usr/share/help \
  --exclude='*.bak-*' --exclude='*.official-*' --exclude='__pycache__' \
  / "$MNT/"

# Recreate empty mount/runtime directories
install -d -m 755 "$MNT/proc" "$MNT/sys" "$MNT/dev" "$MNT/run" "$MNT/mnt" "$MNT/media" "$MNT/home"
install -d -m 700 "$MNT/root"
install -d -m 1777 "$MNT/tmp" "$MNT/var/tmp"
install -d -m 755 "$MNT/var/cache/pacman/pkg" "$MNT/var/log" "$MNT/var/backups"

# Migrate user-installed torch@tb710fu extension to system-wide GNOME extensions dir
if [ -d /home/alarm/.local/share/gnome-shell/extensions/torch@tb710fu ]; then
  say "migrate torch@tb710fu extension to /usr/share/gnome-shell/extensions/"
  rm -rf "$MNT/usr/share/gnome-shell/extensions/torch@tb710fu"
  cp -a /home/alarm/.local/share/gnome-shell/extensions/torch@tb710fu \
        "$MNT/usr/share/gnome-shell/extensions/torch@tb710fu"
  chown -R 0:0 "$MNT/usr/share/gnome-shell/extensions/torch@tb710fu"
fi

# U-Boot boot chain: the bootloader lives in boot_a and chainloads
# /EFI/BOOT/BOOTAA64.EFI from userdata, so no boot_a copy belongs in /boot.
rm -rf "$MNT/boot/tbboot"

say "run chroot cleanup & OOBE configuration"
cp "$STAGE/clean-rootfs-fastboot.sh" "$MNT/root/clean-rootfs-fastboot.sh"
cp "$STAGE/verify-fastboot-rootfs.sh" "$MNT/usr/local/bin/verify-fastboot-rootfs.sh"
chmod 0755 "$MNT/root/clean-rootfs-fastboot.sh" "$MNT/usr/local/bin/verify-fastboot-rootfs.sh"

mount --bind /proc "$MNT/proc"
mount --bind /sys "$MNT/sys"
mount --bind /dev "$MNT/dev"
mount --bind /run "$MNT/run"

chroot "$MNT" /bin/bash /root/clean-rootfs-fastboot.sh
rm -f "$MNT/root/clean-rootfs-fastboot.sh"

say "run in-image verification"
chroot "$MNT" /usr/local/bin/verify-fastboot-rootfs.sh

say "check disk usage & trim free blocks for compact sparse conversion"
df -h "$MNT"
PCT=$(df -P "$MNT" | awk 'NR==2{gsub("%","", $5); print $5}')
echo "Image usage: ${PCT}%"
[ "${PCT:-100}" -le 85 ] || { echo "ERROR: image usage ${PCT}% > 85%, raise SIZE"; exit 1; }

# Zero-out free blocks via fstrim (punches holes in sparse file -> 0 bytes on read)
fstrim -v "$MNT" || true

sync
umount "$MNT/run" "$MNT/dev" "$MNT/sys" "$MNT/proc"
umount "$MNT"
losetup -d "$LOOP"
trap - EXIT

say "e2fsck filesystem integrity check"
e2fsck -fy "$IMG" || true
e2fsck -fn "$IMG"

ls -lh "$IMG"
du -sh "$IMG"
say "DONE: $IMG is ready to pull to host and convert with img2simg"
