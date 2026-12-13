#!/bin/bash
# verify-fastboot-rootfs.sh [ROOT]
# Verify the cleaned TB710FU fastboot OOBE rootfs image before sparse conversion.
set -euo pipefail

ROOT=${1:-/}
FAIL=0
ok()      { echo "  ok    $*"; }
bad()     { echo "  FAIL  $*"; FAIL=1; }
absent()  { local d=$1 p=$2; if [ -e "$ROOT$p" ]; then bad "$d ($p exists)"; else ok "$d"; fi; }
empty()   { local d=$1 p=$2; if [ -d "$ROOT$p" ] && [ -n "$(ls -A "$ROOT$p" 2>/dev/null)" ]; then bad "$d ($p not empty)"; else ok "$d"; fi; }
present() { local d=$1 p=$2; if [ -e "$ROOT$p" ]; then ok "$d"; else bad "$d ($p missing)"; fi; }
pkgabsent(){ local p=$1; if pacman -Qq --dbpath "$ROOT/var/lib/pacman" "$p" >/dev/null 2>&1; then bad "package $p installed"; else ok "package $p absent"; fi; }
pkgpresent(){ local p=$1; if pacman -Qq --dbpath "$ROOT/var/lib/pacman" "$p" >/dev/null 2>&1; then ok "package $p present"; else bad "package $p missing"; fi; }

echo "== 1. excluded applications =="
for p in wps-office-cn wps-office-mime-cn wps-office-mui-zh-cn \
         zcode clash-verge-rev-bin goverlay mangohud \
         localsend-bin watt-toolkit-bin linuxqq wechat-bin lazarus; do
  pkgabsent "$p"
done
for p in /opt/ZCode /opt/localsend /opt/QQ /opt/wechat \
         /usr/lib/office6 "/usr/lib/Clash Verge" /usr/lib/watt-toolkit \
         /usr/bin/zcode /usr/local/bin/tb-wps-cef-fix \
         /var/lib/clash-verge-service /var/lib/Steamcommunity_302 \
         /etc/systemd/system/clash-verge-service.service \
         /etc/systemd/system/s302-1000.service \
         /etc/profile.d/openfde.sh \
         /usr/share/applications/steam.desktop \
         /usr/share/applications/zcode.desktop \
         /usr/share/applications/localsend.desktop \
         "/usr/share/applications/Clash Verge.desktop" \
         /usr/share/applications/io.github.benjamimgois.goverlay.desktop \
         /usr/share/applications/net.steampp.app.desktop \
         /usr/share/applications/wps-office-wps.desktop \
         /usr/share/applications/xiezuo.desktop \
         /etc/systemd/system/tb-installer.service \
         /usr/local/sbin/tb-install-run; do
  absent "excluded $p" "$p"
done

echo "== 2. zero personal data & fresh OOBE account state =="
if awk -F: '$3 >= 1000 && $3 < 60000 {exit 1}' "$ROOT/etc/passwd"; then
  ok "no pre-existing human users (UID 1000..59999)"
else
  bad "human user still exists in /etc/passwd"
fi
empty  "/home is completely empty"           /home
empty  "Wi-Fi connections"                   /etc/NetworkManager/system-connections
empty  "Bluetooth pairings"                  /var/lib/bluetooth
empty  "AccountsService users"               /var/lib/AccountsService/users
empty  "GDM state dir"                       /var/lib/gdm
empty  "ALS learned profile dir"             /var/lib/tb-als
empty  "coredumps"                           /var/lib/systemd/coredump
absent "SSH host key"                        /etc/ssh/ssh_host_ed25519_key
absent "root SSH keys"                       /root/.ssh
if grep -qE '^\s*AutomaticLogin' "$ROOT/etc/gdm/custom.conf"; then
  bad "GDM AutomaticLogin still enabled"
else
  ok "GDM AutomaticLogin removed"
fi
if [ -s "$ROOT/etc/machine-id" ]; then
  bad "machine-id not blanked"
else
  ok "machine-id blanked"
fi
if grep -qiE 'S302|steamloopback' "$ROOT/etc/hosts" 2>/dev/null; then
  bad "hosts has Steam/S302 residue"
else
  ok "hosts clean"
fi
if [ -e "$ROOT/etc/systemd/system/multi-user.target.wants/sshd.service" ]; then
  bad "sshd enabled by default"
else
  ok "sshd disabled by default"
fi

echo "== 3. OOBE (gnome-initial-setup) & first-boot growfs =="
pkgpresent gnome-initial-setup
present "gnome-initial-setup binary"  /usr/lib/gnome-initial-setup
present "GDM OOBE Wayland session"    /usr/share/gdm/greeter/wayland-sessions/gnome-initial-setup.desktop
present "GDM OOBE systemd unit"       /usr/lib/systemd/user/gnome-initial-setup.service
present "GDM OOBE polkit rule"        /usr/share/polkit-1/rules.d/20-gnome-initial-setup.rules
present "tb-growfs binary"            /usr/local/sbin/tb-growfs
present "tb-growfs unit"              /etc/systemd/system/tb-growfs.service
present "tb-growfs enabled"           /etc/systemd/system/local-fs.target.wants/tb-growfs.service
present "tb-wire-primary-user binary" /usr/local/sbin/tb-wire-primary-user
present "tb-wire-primary-user path"   /etc/systemd/system/multi-user.target.wants/tb-wire-primary-user.path
present "skel Settings dbus wrapper"  /etc/skel/.local/share/dbus-1/services/org.gnome.Settings.service
present "skel Snapshot dbus wrapper"  /etc/skel/.local/share/dbus-1/services/org.gnome.Snapshot.service

echo "== 4. zero hardcoded 'alarm' references in active configs/scripts =="
ALARM_HITS=$(grep -rnI "alarm" \
  "$ROOT/etc/gdm" "$ROOT/etc/systemd/system" "$ROOT/etc/umtprd" \
  "$ROOT/etc/dbus-1/system.d/org.tb710fu.UsbMode.conf" \
  "$ROOT/usr/lib/tmpfiles.d/shelly-dirs.conf" \
  "$ROOT/usr/local/bin/tb-cover-daemon" \
  "$ROOT/usr/local/bin/tb-sync-als" \
  "$ROOT/usr/local/bin/tb-sync-monitors" \
  "$ROOT/usr/local/bin/tb-background-trim" \
  "$ROOT/usr/local/libexec/tb-dp-hotplug" \
  2>/dev/null || true)
if [ -n "$ALARM_HITS" ]; then
  bad "hardcoded 'alarm' still found:"
  echo "$ALARM_HITS"
else
  ok "no hardcoded 'alarm' references"
fi

echo "== 5. kept applications & TB710FU hardware stack =="
for p in /usr/bin/gnome-shell /usr/bin/gnome-control-center /usr/bin/gdm \
         /usr/bin/nautilus /usr/bin/firefox /usr/bin/shelly /usr/bin/shelly-ui \
         /usr/bin/btop /usr/bin/vim /usr/bin/snapshot \
         /usr/local/bin/gnome-control-center /usr/local/bin/snapshot \
         /usr/local/bin/tb-power-key /usr/local/bin/tb-edge-guard \
         /usr/local/bin/tb-face-daemon /usr/local/bin/tb-camera-af \
         /usr/local/bin/tb-updaterd /usr/local/bin/tb-als-claim \
         /usr/local/bin/tb-gpu-boost /usr/local/bin/tb-slot-successful \
         /usr/local/bin/tb-clear-bcb \
         /usr/local/lib/libtb-settings-edge.so \
         /usr/local/lib/libtb-settings-face.so \
         /usr/local/lib/libtb-settings-updater.so \
         /usr/local/lib/libtb-snapshot-af.so \
         /opt/tb-face-unlock/models/face_detection_yunet_2023mar.onnx \
         /opt/tb-face-unlock/models/face_recognition_sface_2021dec.onnx \
         /usr/share/gnome-shell/extensions/tb-als@tb710fu \
         /usr/share/gnome-shell/extensions/tb-als-toggle@tb710fu \
         /usr/share/gnome-shell/extensions/tb-usb-toggle@tb710fu \
         /usr/share/gnome-shell/extensions/torch@tb710fu \
         /usr/share/gnome-shell/extensions/tb-dp-cast@tb710fu \
         /usr/share/gnome-shell/extensions/tb-rotate-anim@tb710fu \
         /usr/share/gnome-shell/extensions/tb-face-unlock@tb710fu \
         /usr/share/gnome-shell/extensions/dash-to-dock@micxgx.gmail.com \
         /etc/dconf/db/local /etc/dconf/db/gdm /etc/xdg/monitors.xml; do
  present "kept $p" "$p"
done

echo "== 6. 2026-11-27 fixes: geoclue A+B, IBus+Rime B, memopt A+B, MTP-only =="
present "avahi-daemon enabled"        /etc/systemd/system/multi-user.target.wants/avahi-daemon.service
present "geoclue avahi drop-in"       /etc/systemd/system/geoclue.service.d/10-avahi.conf
present "IBus env conf"               /etc/environment.d/99-ibus.conf
present "GNOME Rime input dconf"      /etc/dconf/db/local.d/99-tb-input
present "skel Rime default.custom"    /etc/skel/.config/ibus/rime/default.custom.yaml
absent  "skel Rime personal userdb"   /etc/skel/.config/ibus/rime/rime_ice.userdb
absent  "skel mozilla residue"        /etc/skel/.mozilla
absent  "skel .config/mozilla"        /etc/skel/.config/mozilla
present "skel .config dir"            /etc/skel/.config
present "skel .cache dir"             /etc/skel/.cache
present "tb-mtp enabled"              /etc/systemd/system/multi-user.target.wants/tb-mtp.service
present "tb-usb-mtp enabled"          /etc/systemd/system/multi-user.target.wants/tb-usb-mtp.service
present "tb-usb-mgr enabled"          /etc/systemd/system/multi-user.target.wants/tb-usb-mgr.service
absent  "tb-usb-ncm disabled"         /etc/systemd/system/multi-user.target.wants/tb-usb-ncm.service
absent  "tb-usb-ncm-watch disabled"   /etc/systemd/system/multi-user.target.wants/tb-usb-ncm-watch.service
present "tb-dp-ondemand udev rule"    /etc/udev/rules.d/99-tb-dp-ondemand.rules
present "tb-dp-hotplug helper"        /usr/local/libexec/tb-dp-hotplug
present "tb-torch dbus service"       /usr/share/dbus-1/system-services/org.tb710fu.Torch1.service
present "tb-face-daemon.socket enabled" /etc/systemd/user/sockets.target.wants/tb-face-daemon.socket
absent  "tb-face-daemon.service not always-on" /etc/systemd/user/default.target.wants/tb-face-daemon.service
absent  "tb-dp-mirror not always-on"  /etc/systemd/user/default.target.wants/tb-dp-mirror.service
absent  "dexhid not always-on"        /etc/systemd/user/default.target.wants/dexhid.service
for u in bolt.service; do
  if [ "$(readlink "$ROOT/etc/systemd/system/$u" 2>/dev/null || true)" = "/dev/null" ]; then
    ok "system masked $u"
  else
    bad "system unit $u not masked"
  fi
done
for u in gvfs-afc-volume-monitor.service gvfs-gphoto2-volume-monitor.service gvfs-goa-volume-monitor.service; do
  if [ "$(readlink "$ROOT/etc/systemd/user/$u" 2>/dev/null || true)" = "/dev/null" ]; then
    ok "user masked $u"
  else
    bad "user unit $u not masked in /etc/systemd/user"
  fi
done

echo "== 6b. native U-Boot boot chain (no kShimC / no NBD) =="
present "UEFI systemd-boot BOOTAA64.EFI"  /EFI/BOOT/BOOTAA64.EFI
present "loader.conf"                     /loader/loader.conf
present "loader entry arch.conf"           /loader/entries/arch.conf
present "kernel /boot/Image"               /boot/Image
present "device tree /boot/..."            /boot/sm8650-lenovo-tb710fu.dtb
absent  "legacy /boot/tbboot rescue copy"  /boot/tbboot
if [ -f "$ROOT/loader/entries/arch.conf" ]; then
  if grep -q 'tb710fu\.nbd' "$ROOT/loader/entries/arch.conf"; then
    bad "arch.conf still carries legacy tb710fu.nbd token"
  else
    ok "arch.conf has no NBD token (U-Boot boots from userdata ext4)"
  fi
  if grep -q '^linux[[:space:]]\+/boot/Image' "$ROOT/loader/entries/arch.conf" \
     && grep -q '^devicetree[[:space:]]\+/boot/' "$ROOT/loader/entries/arch.conf"; then
    ok "arch.conf loads /boot/Image + device tree"
  else
    bad "arch.conf missing linux/devicetree lines"
  fi
fi
if [ -f "$ROOT/EFI/BOOT/BOOTAA64.EFI" ] \
   && [ -f "$ROOT/usr/lib/systemd/boot/efi/systemd-bootaa64.efi" ] \
   && cmp -s "$ROOT/EFI/BOOT/BOOTAA64.EFI" "$ROOT/usr/lib/systemd/boot/efi/systemd-bootaa64.efi"; then
  ok "BOOTAA64.EFI matches systemd-bootaa64.efi"
else
  bad "BOOTAA64.EFI is not the packaged systemd-boot binary"
fi

echo "== 7. Firefox fresh-user profile creation smoke test =="
if [ "$ROOT" = "/" ] && [ -x /usr/bin/firefox ]; then
  FF_TMP=$(mktemp -d /tmp/verify-ff-XXXXXX)
  cp -a /etc/skel/. "$FF_TMP/"
  chown -R 65534:65534 "$FF_TMP"
  chmod 0700 "$FF_TMP"
  if timeout 20 runuser -u nobody -- env -i HOME="$FF_TMP" USER=nobody LOGNAME=nobody PATH=/usr/bin:/bin \
       firefox --headless --screenshot "$FF_TMP/shot.png" about:blank >/dev/null 2>&1 \
     && [ -f "$FF_TMP/shot.png" ] \
     && [ -f "$FF_TMP/.config/mozilla/firefox/profiles.ini" ]; then
    ok "Firefox fresh-user headless launch & profile creation"
  else
    bad "Firefox fresh-user headless launch FAILED"
  fi
  rm -rf "$FF_TMP"
fi

if grep -q '^LABEL=arch-root' "$ROOT/etc/fstab"; then
  ok "fstab uses LABEL=arch-root"
else
  bad "fstab does not start with LABEL=arch-root"
fi

echo
if [ "$FAIL" = 0 ]; then
  echo "VERIFY-FASTBOOT-ROOTFS: PASS"
else
  echo "VERIFY-FASTBOOT-ROOTFS: FAIL"
  exit 1
fi
