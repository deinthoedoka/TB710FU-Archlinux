#!/bin/bash
# clean-rootfs-fastboot.sh - transform a copy of the live TB710FU Arch + GNOME
# system into a completely clean, out-of-box (OOBE) fastboot rootfs image.
#
# Runs as root INSIDE the chroot of the loop-mounted build image (native
# aarch64 on the tablet). Never touches the live system.
set -euo pipefail

export LANG=C
export LC_ALL=C
export HOME=/root

say() { echo "== $*"; }

say "1. protect essential runtime packages from accidental removal"
pacman -D --asexplicit \
  base linux-firmware diffutils kmod file findutils gawk grep gzip sed tar \
  coreutils util-linux systemd e2fsprogs lsof sudo openssh rsync git \
  vim vim-runtime btop nano firefox \
  gdm gnome-shell gnome-session gnome-control-center gnome-settings-daemon \
  nautilus gnome-console gnome-text-editor snapshot loupe papers showtime \
  pipewire pipewire-pulse pipewire-libcamera wireplumber libcamera libcamera-ipa \
  ibus ibus-libpinyin ibus-rime librime librime-data rime-luna-pinyin \
  avahi noto-fonts-cjk noto-fonts-emoji \
  iio-sensor-proxy power-profiles-daemon networkmanager bluez \
  >/dev/null 2>&1 || true

say "2. install gnome-initial-setup for first-boot welcome & user creation wizard"
if ! pacman -Qq gnome-initial-setup >/dev/null 2>&1; then
  pacman -S --noconfirm --needed gnome-initial-setup
fi
# Ensure gnome-initial-setup system user exists in /etc/passwd & /etc/shadow
systemd-sysusers /usr/lib/sysusers.d/gnome-initial-setup.conf 2>/dev/null || true

say "3. remove excluded applications (WPS, ZCode, Clash Verge, GOverlay, LocalSend, Watt Toolkit, etc.)"
# Use -Rn (not -Rns) for third-party apps so hand-installed binaries (e.g. shelly)
# cannot lose a shared library that pacman thinks is an orphan.
remove_pkgs="
wps-office-cn wps-office-mime-cn wps-office-mui-zh-cn
zcode
clash-verge-rev-bin
goverlay mangohud qt6pas
localsend-bin
watt-toolkit-bin
linuxqq wechat-bin
linux-latest linux-aarch64
"
for p in $remove_pkgs; do
  if pacman -Qq "$p" >/dev/null 2>&1; then
    pacman -Rn --noconfirm "$p" || echo "   warning: could not remove $p"
  fi
done

# Lazarus / FPC (~1.9 GiB) were only installed to compile goverlay.
for p in lazarus fpc-src fpc; do
  if pacman -Qq "$p" >/dev/null 2>&1; then
    pacman -Rn --noconfirm "$p" || echo "   kept $p"
  fi
done

say "4. remove excluded app leftovers, Steam, legacy NBD/FDE/droidloom/OBS files"
# Excluded apps & Steam & Steamcommunity 302
rm -rf /opt/ZCode /opt/localsend /opt/QQ /opt/wechat \
       /usr/lib/office6 "/usr/lib/Clash Verge" /usr/lib/watt-toolkit \
       /usr/lib/lazarus /usr/lib/fpc \
       /usr/bin/zcode /usr/local/bin/tb-wps-cef-fix \
       /var/lib/clash-verge-service /var/lib/Steamcommunity_302 \
       /etc/systemd/system/clash-verge-service.service \
       /etc/systemd/system/multi-user.target.wants/clash-verge-service.service \
       /etc/systemd/system/s302-*.service \
       /etc/systemd/system/multi-user.target.wants/s302-*.service \
       /etc/profile.d/openfde.sh \
       /usr/share/applications/steam.desktop \
       /usr/share/applications/zcode.desktop \
       /usr/share/applications/localsend.desktop \
       "/usr/share/applications/Clash Verge.desktop" \
       /usr/share/applications/io.github.benjamimgois.goverlay.desktop \
       /usr/share/applications/net.steampp.app.desktop \
       /usr/share/applications/wps-office-*.desktop \
       /usr/share/applications/xiezuo.desktop \
       /usr/share/applications/qq.desktop \
       /usr/share/applications/wechat*.desktop

# Legacy NBD installer / droidloom / OpenFDE / OBS / dev leftovers
rm -f  /etc/systemd/system/tb-installer.service \
       /etc/systemd/system/sysinit.target.wants/tb-installer.service \
       /usr/local/sbin/tb-install-run \
       /usr/local/sbin/tb-gpt-restore.py \
       /usr/local/bin/tb-prepare-reinstall.sh \
       /etc/systemd/system/lolm-prefs-guard.path \
       /etc/systemd/system/lolm-prefs-guard.service \
       /etc/systemd/system/multi-user.target.wants/lolm-prefs-guard.path \
       /etc/systemd/system/multi-user.target.wants/lolm-prefs-guard.service \
       /usr/local/bin/lolm-prefs-guard \
       /etc/systemd/system/tb-cell-dns.service \
       /etc/systemd/system/tb-cell-dns.service.disabled-* \
       /etc/systemd/system/multi-user.target.wants/tb-cell-dns.service \
       /etc/tb-cell-dns.nft /etc/tb-cell-dns.nft.disabled-* \
       /etc/systemd/system/tb-als-greeter.service \
       /usr/local/lib/libfdewm_plugin.so \
       /usr/local/lib/libobs* \
       /usr/local/sbin/*.bak-* /usr/local/bin/*.bak-* \
       /etc/sudoers.d/tb

# Remove steamloopback.host from /etc/hosts and any S302 entries
if [ -f /etc/hosts ]; then
  sed -i '/steamloopback\.host/d; /S302/Id' /etc/hosts
fi

# Documentation & non-zh/en locales to keep fastboot image compact
rm -rf /usr/share/doc /usr/share/man /usr/share/gtk-doc /usr/share/help
find /usr/share/locale -mindepth 1 -maxdepth 1 \
  ! -name 'zh*' ! -name 'en*' ! -name 'locale.alias' -exec rm -rf {} + 2>/dev/null || true

say "5. remove personal user account (alarm) and all personal/machine state"
if id alarm >/dev/null 2>&1; then
  userdel -r -f alarm 2>/dev/null || true
fi
if getent group alarm >/dev/null 2>&1; then
  groupdel alarm 2>/dev/null || true
fi
rm -rf /home/* /home/.[!.]* /home/..?* 2>/dev/null || true
# Lock root password (the OOBE user is created as wheel admin with sudo)
passwd -l root >/dev/null 2>&1 || true

# Clean /root completely and restore minimal skeleton
rm -rf /root/* /root/.[!.]* /root/..?* 2>/dev/null || true
cp -a /etc/skel/. /root/ 2>/dev/null || true
chmod 700 /root

# Clean runtime, network, pairing, backup, cache, and log state
rm -rf /var/lib/bluetooth/* /var/lib/NetworkManager/* /var/lib/upower/* \
       /var/lib/AccountsService/* /var/lib/colord/* /var/lib/geoclue/* \
       /var/lib/gdm/* /var/lib/localsearch/* /var/lib/localsearch3/* \
       /var/lib/tracker3/* /var/lib/PackageKit/* /var/lib/gnome-remote-desktop/* \
       /var/lib/systemd/coredump/* /var/lib/systemd/rfkill/* \
       /var/lib/systemd/backlight/* /var/lib/systemd/timers/* \
       /var/lib/flatpak /var/lib/plasmalogin /var/lib/Steamcommunity_302 \
       /var/lib/tb-als/* /var/lib/tb-bt-state/* /var/lib/tb-powerprofiles/* \
       /var/lib/tb710fu-update/checkdb/* /var/lib/tb710fu-update/state.json \
       /var/backups/* 2>/dev/null || true
find /var/lib/gdm -mindepth 1 -maxdepth 1 -exec rm -rf {} + 2>/dev/null || true
mkdir -p /var/backups/tb710fu-update /var/lib/tb-als /var/lib/tb-bt-state \
         /var/lib/tb-powerprofiles /var/lib/tb710fu-update/checkdb \
         /var/lib/AccountsService/users /var/lib/AccountsService/icons

rm -rf /etc/NetworkManager/system-connections/*
rm -f  /etc/ssh/ssh_host_*
rm -f  /var/lib/systemd/random-seed
rm -f  /etc/machine-id
: > /etc/machine-id
rm -f  /var/lib/dbus/machine-id
[ -d /var/lib/dbus ] && ln -sfn /etc/machine-id /var/lib/dbus/machine-id

rm -rf /var/log/* /var/cache/* /var/tmp/* /tmp/* 2>/dev/null || true
mkdir -p /var/log /var/cache/pacman/pkg /var/tmp /tmp
chmod 1777 /var/tmp /tmp

# Disable sshd by default on a fresh user-facing system
systemctl disable sshd.service >/dev/null 2>&1 || true

say "5b. restore native U-Boot boot chain (/EFI/BOOT/BOOTAA64.EFI + /loader + /boot/Image)"
# U-Boot on this board does: `part number scsi N userdata` then loads
# /EFI/BOOT/BOOTAA64.EFI from the userdata ext4, and systemd-boot boots
# /boot/Image + /boot/sm8650-lenovo-tb710fu.dtb. Keep that chain intact and
# drop the legacy kShim/NBD cmdline tokens.
if [ -f /usr/lib/systemd/boot/efi/systemd-bootaa64.efi ]; then
  install -d -m 0755 /EFI/BOOT
  install -m 0644 /usr/lib/systemd/boot/efi/systemd-bootaa64.efi /EFI/BOOT/BOOTAA64.EFI
else
  echo "   warning: /usr/lib/systemd/boot/efi/systemd-bootaa64.efi missing (systemd package?)"
fi

install -d -m 0755 /loader/entries
cat > /loader/loader.conf <<'EOF'
default arch.conf
timeout 2
console-mode max
editor yes
EOF
cat > /loader/entries/arch.conf <<'EOF'
title      Arch Linux (TB710FU 7.2.6)
linux      /boot/Image
devicetree /boot/sm8650-lenovo-tb710fu.dtb
options    console=tty0 loglevel=7 clk_ignore_unused pd_ignore_unused regulator_ignore_unused rdinit=/init androidboot.slot_suffix=_a
EOF
chmod 0644 /loader/loader.conf /loader/entries/arch.conf
# Ensure the UEFI chain lives on the rootfs (U-Boot reads it from `userdata`)
[ -f /boot/Image ] || echo "   warning: /boot/Image missing in image"
[ -f /boot/sm8650-lenovo-tb710fu.dtb ] || echo "   warning: /boot DTB missing in image"
# Drop the stale kShim-era rescue copies that reference a PackedKernel boot_a
rm -rf /boot/tbboot

say "6. configure GDM for first-boot gnome-initial-setup (OOBE)"
cat > /etc/gdm/custom.conf <<'EOF'
# TB710FU: first-boot runs gnome-initial-setup so the user configures language,
# Wi-Fi, timezone, and creates their own administrator account & password.
[daemon]
WaylandEnable=true
InitialSetupEnable=true

[security]

[xdmcp]

[chooser]
EOF

# Reset GDM ALS ambient default to enabled (clean fresh state)
mkdir -p /etc/dconf/db/gdm.d
cat > /etc/dconf/db/gdm.d/10-tb-als-ambient <<'EOF'
# Default ALS ambient state for GDM (auto-updated once user changes setting)
[org/gnome/settings-daemon/plugins/power]
ambient-enabled=true
EOF

say "7. configure system-wide GNOME dconf defaults for newly created users"
mkdir -p /etc/dconf/db/local.d
cat > /etc/dconf/db/local.d/00-tb-power <<'EOF'
[org/gnome/desktop/session]
idle-delay=uint32 300

[org/gnome/desktop/screensaver]
lock-enabled=true
lock-delay=uint32 0

[org/gnome/settings-daemon/plugins/power]
sleep-inactive-ac-type='nothing'
sleep-inactive-battery-type='nothing'
power-button-action='nothing'
ambient-enabled=true

[org/gnome/shell]
favorite-apps=['firefox.desktop', 'org.gnome.Nautilus.desktop', 'org.gnome.Settings.desktop', 'org.gnome.Console.desktop', 'com.shellyorg.shelly.desktop', 'btop.desktop']

[org/gnome/desktop/interface]
show-battery-percentage=true
EOF

cat > /etc/dconf/db/local.d/10-tb-shell <<'EOF'
[org/gnome/shell]
enabled-extensions=['tb-als@tb710fu', 'tb-als-toggle@tb710fu', 'tb-usb-toggle@tb710fu', 'torch@tb710fu', 'tb-dp-cast@tb710fu', 'tb-double-tap@tb710fu', 'tb-rotate-anim@tb710fu', 'tb-power-menu@tb710fu', 'appindicatorsupport@rgcjonas.gmail.com', 'tb-volume-osd@tb710fu.local', 'tb-app-grid@tb710fu.local', 'add-to-desktop@tb710fu.local', 'dash-to-dock@micxgx.gmail.com', 'ding@rastersoft.com', 'tb-face-unlock@tb710fu', 'tb-osk-candidates@tb710fu']
EOF

# 7b. System-wide IBus + Rime input method defaults (Option B: xkb:us + ibus:rime)
mkdir -p /etc/environment.d
cat > /etc/environment.d/99-ibus.conf <<'EOF'
GTK_IM_MODULE=ibus
QT_IM_MODULE=ibus
XMODIFIERS=@im=ibus
EOF

cat > /etc/dconf/db/local.d/99-tb-input <<'EOF'
[org/gnome/desktop/input-sources]
sources=[('xkb', 'us'), ('ibus', 'rime')]
xkb-options=@as []
EOF

# 7c. Clean /etc/skel: pre-create .config/.cache/.local (prevents Firefox 160 XDG
#     profile inaccessible error if any root/OOBE helper touches home early) and
#     provide clean Simplified Chinese Rime defaults (zero personal dicts/userdb).
rm -rf /etc/skel/.mozilla /etc/skel/.config/mozilla /etc/skel/.cache/mozilla \
       /etc/skel/.config/ibus/rime
install -d -m 0700 /etc/skel/.config /etc/skel/.cache /etc/skel/.local /etc/skel/.local/share
install -d -m 0755 /etc/skel/.config/ibus /etc/skel/.config/ibus/rime
cat > /etc/skel/.config/ibus/rime/default.custom.yaml <<'EOF'
patch:
  schema_list:
    - schema: luna_pinyin_simp
  menu/page_size: 7
EOF
cat > /etc/skel/.config/ibus/rime/ibus_rime.yaml <<'EOF'
style:
  horizontal: true
EOF
chmod 0644 /etc/skel/.config/ibus/rime/default.custom.yaml /etc/skel/.config/ibus/rime/ibus_rime.yaml

cat > /etc/dconf/db/local.d/15-tb-extensions <<'EOF'
[org/gnome/shell/extensions/dash-to-dock]
always-center-icons=false
apply-custom-theme=true
autohide=false
background-opacity=0.8
click-action='minimize-or-previews'
custom-background-color=false
custom-theme-shrink=false
dash-max-icon-size=48
disable-overview-on-startup=false
dock-fixed=true
dock-position='LEFT'
extend-height=true
height-fraction=0.9
icon-size-fixed=true
intellihide=false
isolate-workspaces=false
preferred-monitor=-2
preferred-monitor-by-connector='DSI-1'
preview-size-scale=0.0
running-indicator-style='DOTS'
scroll-action='switch-workspace'
show-apps-at-top=false
show-favorites=true
show-mounts=false
show-running=true
show-show-apps-button=true
show-trash=false
transparency-mode='DYNAMIC'

[org/gnome/shell/extensions/ding]
arrangeorder='NAME'
check-x11wayland=true
dark-text-in-labels=false
icon-size='standard'
keep-arranged=false
show-home=true
show-network-volumes=false
show-trash=true
show-volumes=false
sort-special-folders=true
EOF

# Fix extension ownership (some were owned by alarm:1001)
chown -R root:root /usr/share/gnome-shell/extensions/
dconf update

say "8. adapt TB710FU scripts, permissions, and D-Bus wrappers for any OOBE user"
# 8a. Shelly tmpfiles: wheel group writable so any admin user created by OOBE works
cat > /usr/lib/tmpfiles.d/shelly-dirs.conf <<'EOF'
# TB710FU: Shelly cache/build dirs writable by wheel admins (multi-user OOBE safe)
d /var/cache/pacman/pkg      0755 root root  - -
d /var/cache/shelly          0755 root root  - -
d /var/cache/shelly/packages 2775 root wheel - -
d /var/cache/shelly/sources  2775 root wheel - -
d /var/tmp/shellybuild       2775 root wheel - -
d /var/log/shelly            0755 root root  - -
d /var/log/shelly/build      2775 root wheel - -
f /var/log/shelly.log        0664 root wheel - -
EOF

# 8b. Backlight permissions: allow any logged-in desktop user (not only video group)
# to toggle bl_power/brightness via tb-power-key.
cat > /etc/udev/rules.d/90-tb-backlight.rules <<'EOF'
# TB710FU: allow logged-in user daemons (tb-power-key) to control sy7758 backlight
ACTION=="add", SUBSYSTEM=="backlight", KERNEL=="sy7758-backlight", RUN+="/usr/bin/chgrp video /sys/class/backlight/sy7758-backlight/brightness", RUN+="/usr/bin/chmod 0666 /sys/class/backlight/sy7758-backlight/brightness", RUN+="/usr/bin/chgrp video /sys/class/backlight/sy7758-backlight/bl_power", RUN+="/usr/bin/chmod 0666 /sys/class/backlight/sy7758-backlight/bl_power"
EOF
cat > /etc/tmpfiles.d/tb-backlight.conf <<'EOF'
# TB710FU: ensure sy7758 backlight brightness & bl_power are user-writable
z /sys/class/backlight/sy7758-backlight/brightness 0666 root video - -
z /sys/class/backlight/sy7758-backlight/bl_power   0666 root video - -
EOF

# 8c. D-Bus wrappers for Settings plugins (face/edge/updater) and Camera tap-to-focus
# Put in /etc/skel (copied into new user's home by useradd) AND /usr/local/share/dbus-1/services
for d in /etc/skel/.local/share/dbus-1/services /usr/local/share/dbus-1/services; do
  mkdir -p "$d"
  cat > "$d/org.gnome.Settings.service" <<'EOF'
[D-BUS Service]
Name=org.gnome.Settings
Exec=/usr/local/bin/gnome-control-center --gapplication-service
EOF
  cat > "$d/org.gnome.Snapshot.service" <<'EOF'
[D-BUS Service]
Name=org.gnome.Snapshot
Exec=/usr/local/bin/snapshot --gapplication-service
EOF
done

# 8d. Move tb-uclamp-fix to system-wide global user service
cat > /usr/local/bin/tb-uclamp-fix <<'EOF'
#!/bin/sh
# TB710FU: re-apply the session.slice uclamp floor after login.
uid=$(id -u)
p="/sys/fs/cgroup/user.slice/user-$uid.slice/user@$uid.service/session.slice/cpu.uclamp.min"
i=0
while [ "$i" -lt 30 ]; do
    if [ -w "$p" ]; then
        printf '20.00\n' > "$p" && exit 0
    fi
    i=$((i + 1))
    sleep 1
done
exit 0
EOF
chmod 0755 /usr/local/bin/tb-uclamp-fix

cat > /etc/systemd/user/tb-uclamp-fix.service <<'EOF'
[Unit]
Description=TB710FU session.slice uclamp floor
After=org.gnome.Shell@user.service
Wants=org.gnome.Shell@user.service
ConditionUser=!@system

[Service]
Type=oneshot
RemainAfterExit=yes
ExecStart=/usr/local/bin/tb-uclamp-fix

[Install]
WantedBy=default.target
EOF

# 8e. Ensure all TB710FU user services skip system users (gdm, gnome-initial-setup)
# and are globally enabled for every human user created via OOBE.
add_human_cond() {
  local unit=$1
  [ -f "$unit" ] || return 0
  if ! grep -q '^ConditionUser=' "$unit"; then
    sed -i '/^\[Unit\]/a ConditionUser=!@system' "$unit"
  fi
}
add_human_cond /etc/systemd/user/tb-camera-af.service
add_human_cond /etc/systemd/user/tb-edge-orient.service
add_human_cond /etc/systemd/user/tb-face-daemon.service
add_human_cond /etc/systemd/user/tb-update-check.service
add_human_cond /etc/systemd/user/tb-update-check.timer
add_human_cond /usr/lib/systemd/user/tb-power-key.service

systemctl --global enable \
  tb-power-key.service \
  tb-background-trim.timer \
  tb-camera-af.service \
  tb-edge-orient.service \
  tb-face-daemon.socket \
  tb-update-check.timer \
  tb-uclamp-fix.service \
  >/dev/null 2>&1 || true

# 8f. Replace hardcoded 'alarm' in tb-cover-daemon with dynamic human-session lookup
if [ -f /usr/local/bin/tb-cover-daemon ]; then
  python3 - <<'PY'
p = "/usr/local/bin/tb-cover-daemon"
s = open(p, encoding="utf-8").read()
s = s.replace('LOCK_USER = "alarm"\n', 'MIN_HUMAN_UID = 1000\nMAX_HUMAN_UID = 60000\n')
s = s.replace("LOCK_USER = 'alarm'\n", "MIN_HUMAN_UID = 1000\nMAX_HUMAN_UID = 60000\n")
s = s.replace(
    'uid = pwd.getpwnam(LOCK_USER).pw_uid',
    'uid = next((e.pw_uid for e in pwd.getpwall() if MIN_HUMAN_UID <= e.pw_uid < MAX_HUMAN_UID), 1000)'
)
open(p, "w", encoding="utf-8").write(s)
PY
  python3 -m py_compile /usr/local/bin/tb-cover-daemon
fi

# 8g. Dynamic primary user lookup in tb-sync-als, tb-sync-monitors, tb-background-trim
cat > /usr/local/bin/tb-sync-als <<'EOF'
#!/bin/sh
set -eu

USER_LINE="$(awk -F: '$3 >= 1000 && $3 < 60000 && $6 ~ "^/home/" {print $1 "|" $6; exit}' /etc/passwd)"
[ -n "$USER_LINE" ] || exit 0
USER_NAME="${USER_LINE%%|*}"
USER_HOME="${USER_LINE#*|}"
[ -d "$USER_HOME" ] || exit 0

SRC_PROFILE="$USER_HOME/.config/tb-als-profile.json"
DST_DIR="/var/lib/tb-als"
DST_PROFILE="$DST_DIR/profile.json"
TMP_PROFILE="$DST_DIR/.profile.json.tmp.$$"

GDM_DCONF_DIR="/etc/dconf/db/gdm.d"
GDM_AMBIENT_CONF="$GDM_DCONF_DIR/10-tb-als-ambient"
TMP_AMBIENT="$GDM_DCONF_DIR/.10-tb-als-ambient.tmp.$$"
GDM_DCONF_DB="/etc/dconf/db/gdm"

cleanup() {
    rm -f "$TMP_PROFILE" "$TMP_AMBIENT"
}
trap cleanup EXIT

mkdir -p -m 0755 "$DST_DIR"
if [ -f "$SRC_PROFILE" ] && [ -s "$SRC_PROFILE" ]; then
    if grep -q '"version"' "$SRC_PROFILE" && grep -q '"offsets"' "$SRC_PROFILE"; then
        if ! [ -f "$DST_PROFILE" ] || ! cmp -s "$SRC_PROFILE" "$DST_PROFILE"; then
            install -m 0644 -o root -g root "$SRC_PROFILE" "$TMP_PROFILE"
            mv -f "$TMP_PROFILE" "$DST_PROFILE"
        fi
    fi
elif [ ! -e "$SRC_PROFILE" ] && [ -f "$DST_PROFILE" ]; then
    rm -f "$DST_PROFILE"
fi

NEED_DCONF_UPDATE=0
# Run dconf as the primary user (NEVER as root with HOME=$USER_HOME) to prevent root-owned .config
RAW_VAL="$(runuser -u "$USER_NAME" -- env HOME="$USER_HOME" DCONF_PROFILE=user dconf read /org/gnome/settings-daemon/plugins/power/ambient-enabled 2>/dev/null || true)"
case "$RAW_VAL" in
    false) AMBIENT_VAL="false" ;;
    *)     AMBIENT_VAL="true" ;;
esac

mkdir -p -m 0755 "$GDM_DCONF_DIR"
cat > "$TMP_AMBIENT" <<EOC
# Auto-synced from primary user settings by tb-sync-als
[org/gnome/settings-daemon/plugins/power]
ambient-enabled=$AMBIENT_VAL
EOC
chmod 0644 "$TMP_AMBIENT"

if ! [ -f "$GDM_AMBIENT_CONF" ] || ! cmp -s "$TMP_AMBIENT" "$GDM_AMBIENT_CONF"; then
    mv -f "$TMP_AMBIENT" "$GDM_AMBIENT_CONF"
    NEED_DCONF_UPDATE=1
else
    rm -f "$TMP_AMBIENT"
fi

if [ "$NEED_DCONF_UPDATE" = "1" ] || [ ! -f "$GDM_DCONF_DB" ]; then
    dconf update
fi

trap - EXIT
EOF
chmod 0755 /usr/local/bin/tb-sync-als

cat > /usr/local/bin/tb-sync-monitors <<'EOF'
#!/bin/sh
set -eu

USER_HOME="$(awk -F: '$3 >= 1000 && $3 < 60000 && $6 ~ "^/home/" {print $6; exit}' /etc/passwd)"
[ -n "$USER_HOME" ] || exit 0
SRC="$USER_HOME/.config/monitors.xml"
DST="/etc/xdg/monitors.xml"
TMP="/etc/xdg/.monitors.xml.tmp.$$"

[ -f "$SRC" ] && [ -s "$SRC" ] || exit 0
grep -q "<monitors" "$SRC" && grep -q "</monitors>" "$SRC" || exit 0

if [ -f "$DST" ] && cmp -s "$SRC" "$DST"; then
    exit 0
fi

trap 'rm -f "$TMP"' EXIT
install -m 0644 -o root -g root "$SRC" "$TMP"
mv -f "$TMP" "$DST"
trap - EXIT
EOF
chmod 0755 /usr/local/bin/tb-sync-monitors

cat > /usr/local/bin/tb-background-trim <<'EOF'
#!/bin/sh
set -eu

AS_USER=""
if [ "$(id -u)" = 0 ]; then
    entry="$(awk -F: '$3 >= 1000 && $3 < 60000 {print $1 ":" $3; exit}' /etc/passwd)"
    [ -n "$entry" ] || exit 0
    uname="${entry%%:*}"
    uid="${entry#*:}"
    AS_USER="runuser -u $uname -- env XDG_RUNTIME_DIR=/run/user/$uid DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/$uid/bus"
fi

trim() {
    unit=$1
    if $AS_USER systemctl --user is-active --quiet "$unit" 2>/dev/null; then
        $AS_USER systemctl --user stop "$unit" 2>/dev/null || true
        echo "tb-background-trim: stopped $unit"
    fi
}

trim gnome-software.service
trim localsearch-3.service
trim evolution-addressbook-factory.service
EOF
chmod 0755 /usr/local/bin/tb-background-trim

# 8h. First-user auto-wiring helper: as soon as gnome-initial-setup creates the
# user in /home, wire tb-sync-als.path, tb-sync-monitors.path, and umtprd.conf
# to that user's home/uid/gid without ever hardcoding 'alarm'.
cat > /usr/local/sbin/tb-wire-primary-user <<'EOF'
#!/bin/sh
set -eu

LINE="$(awk -F: '$3 >= 1000 && $3 < 60000 && $6 ~ "^/home/" {print $1 "|" $3 "|" $4 "|" $6; exit}' /etc/passwd)"
[ -n "$LINE" ] || exit 0

IFS='|' read -r UNAME UUID UGID UHOME <<EOV
$LINE
EOV
[ -d "$UHOME" ] || exit 0

MARKER="/var/lib/tb-primary-user.wired"
if [ -f "$MARKER" ] && [ "$(cat "$MARKER" 2>/dev/null || true)" = "$UNAME:$UUID:$UGID:$UHOME" ]; then
    exit 0
fi

cat > /etc/systemd/system/tb-sync-als.path <<EOP
[Unit]
Description=Watch primary user ALS profile and dconf to sync to GDM

[Path]
PathChanged=$UHOME/.config/tb-als-profile.json
PathChanged=$UHOME/.config/dconf/user
Unit=tb-sync-als.service

[Install]
WantedBy=multi-user.target
EOP

cat > /etc/systemd/system/tb-sync-monitors.path <<EOP
[Unit]
Description=Watch primary user monitors.xml and sync to GDM on change

[Path]
PathChanged=$UHOME/.config/monitors.xml
Unit=tb-sync-monitors.service

[Install]
WantedBy=multi-user.target
EOP

cat > /etc/systemd/system/tb-sync-monitors.service <<EOS
[Unit]
Description=Sync primary user monitors.xml to /etc/xdg/monitors.xml for GDM
ConditionPathExists=$UHOME/.config/monitors.xml

[Service]
Type=oneshot
ExecStart=/usr/local/bin/tb-sync-monitors
EOS

if [ -f /etc/umtprd/umtprd.conf ]; then
    sed -i -E "s|^storage \"/home/[^/\"]+(/[^\"]*)?\" \"([^\"]+)\" \"([^\"]*uid=)[0-9]+(,gid=)[0-9]+([^\"]*)\"|storage \"$UHOME\1\" \"\2\" \"\3$UUID\4$UGID\5\"|g" /etc/umtprd/umtprd.conf
    # Ensure configured MTP storage subdirs exist and belong to the primary user
    awk '/^storage[[:space:]]+"/{gsub(/"/,"",$2); print $2}' /etc/umtprd/umtprd.conf | while IFS= read -r dir; do
        case "$dir" in
            "$UHOME"/*)
                mkdir -p "$dir"
                chown "$UUID:$UGID" "$dir"
                ;;
        esac
    done
fi

# Guard home XDG dirs ownership (prevents Firefox 160 "profile cannot be loaded"
# if any OOBE or root helper created ~/.config, ~/.cache, or ~/.local early)
for d in "$UHOME/.config" "$UHOME/.cache" "$UHOME/.local" "$UHOME/.local/share"; do
    [ -d "$d" ] || mkdir -m 0700 -p "$d"
done
chown -R "$UUID:$UGID" "$UHOME/.config" "$UHOME/.cache" "$UHOME/.local" 2>/dev/null || true

printf '%s\n' "$UNAME:$UUID:$UGID:$UHOME" > "$MARKER"
systemctl daemon-reload || true
systemctl restart tb-sync-als.path tb-sync-monitors.path tb-mtp.service 2>/dev/null || true
EOF
chmod 0755 /usr/local/sbin/tb-wire-primary-user

cat > /etc/systemd/system/tb-wire-primary-user.service <<'EOF'
[Unit]
Description=TB710FU wire GDM sync & MTP to first created user
After=local-fs.target

[Service]
Type=oneshot
ExecStart=/usr/local/sbin/tb-wire-primary-user

[Install]
WantedBy=multi-user.target
EOF

cat > /etc/systemd/system/tb-wire-primary-user.path <<'EOF'
[Unit]
Description=Watch /home for OOBE user creation to wire GDM sync & MTP

[Path]
PathChanged=/home
Unit=tb-wire-primary-user.service

[Install]
WantedBy=multi-user.target
EOF

# Update pre-OOBE templates so zero 'alarm' paths remain in /etc before first user exists
cat > /etc/systemd/system/tb-sync-als.path <<'EOF'
[Unit]
Description=Watch primary user ALS profile and dconf to sync to GDM

[Path]
PathChanged=/var/lib/tb-primary-user.wired
Unit=tb-sync-als.service

[Install]
WantedBy=multi-user.target
EOF

cat > /etc/systemd/system/tb-sync-monitors.path <<'EOF'
[Unit]
Description=Watch primary user monitors.xml and sync to GDM on change

[Path]
PathChanged=/var/lib/tb-primary-user.wired
Unit=tb-sync-monitors.service

[Install]
WantedBy=multi-user.target
EOF

cat > /etc/systemd/system/tb-sync-monitors.service <<'EOF'
[Unit]
Description=Sync primary user monitors.xml to /etc/xdg/monitors.xml for GDM

[Service]
Type=oneshot
ExecStart=/usr/local/bin/tb-sync-monitors
EOF

if [ -f /etc/umtprd/umtprd.conf ]; then
  sed -i -E 's|^storage "/home/alarm/|storage "/home/__PRIMARY_USER__/|g' /etc/umtprd/umtprd.conf
fi

# 8i. Remove hardcoded 'alarm' from D-Bus UsbMode policy (wheel already allowed)
if [ -f /etc/dbus-1/system.d/org.tb710fu.UsbMode.conf ]; then
  python3 - <<'PY'
import re
p = "/etc/dbus-1/system.d/org.tb710fu.UsbMode.conf"
s = open(p, encoding="utf-8").read()
s = re.sub(r'\s*<policy user="alarm">.*?</policy>\s*', '\n\n  ', s, flags=re.S)
open(p, "w", encoding="utf-8").write(s)
PY
fi

# 8j. Dynamic primary user resolution in tb-dp-hotplug (on-demand DP mirror & dexhid)
if [ -f /usr/local/libexec/tb-dp-hotplug ]; then
  cat > /usr/local/libexec/tb-dp-hotplug <<'EOF'
#!/bin/sh
# On-demand launcher for tb-dp-mirror & dexhid when external DP is plugged/unplugged.
set -eu

LINE="$(awk -F: '$3 >= 1000 && $3 < 60000 && $6 ~ "^/home/" {print $1 "|" $3 "|" $6; exit}' /etc/passwd)"
[ -n "$LINE" ] || exit 0
USER_NAME="${LINE%%|*}"
REST="${LINE#*|}"
USER_UID="${REST%%|*}"
USER_HOME="${REST#*|}"
RUNTIME="/run/user/${USER_UID}"
[ -S "${RUNTIME}/bus" ] || exit 0

connected=0
for st in /sys/class/drm/card*-DP-*/status; do
    [ -r "$st" ] || continue
    if [ "$(cat "$st" 2>/dev/null || true)" = "connected" ]; then
        connected=1
        break
    fi
done

run_user_ctl() {
    runuser -u "$USER_NAME" -- env XDG_RUNTIME_DIR="$RUNTIME" DBUS_SESSION_BUS_ADDRESS="unix:path=${RUNTIME}/bus" systemctl --user "$@"
}

if [ "$connected" -eq 1 ]; then
    run_user_ctl start tb-dp-mirror.service || true
    mode=$(python3 -c "import json; print(json.load(open(\"${USER_HOME}/.config/tb-dp-cast.conf\")).get(\"mode\", \"\"))" 2>/dev/null || true)
    if [ "$mode" = "pad" ]; then
        run_user_ctl start dexhid.service || true
    fi
else
    run_user_ctl stop tb-dp-mirror.service dexhid.service || true
fi
EOF
  chmod 0755 /usr/local/libexec/tb-dp-hotplug
fi

systemctl enable tb-wire-primary-user.path tb-wire-primary-user.service >/dev/null 2>&1 || true

say "8k. fix geoclue 90s timeout (A+B: enable avahi-daemon + drop-in ordering)"
systemctl enable avahi-daemon.service avahi-daemon.socket >/dev/null 2>&1 || true
mkdir -p /etc/systemd/system/geoclue.service.d
cat > /etc/systemd/system/geoclue.service.d/10-avahi.conf <<'EOF'
[Unit]
Wants=avahi-daemon.service
After=avahi-daemon.service
EOF

say "8l. apply 2026-11-27 background service memory optimizations (A+B) system-wide"
# System-level masks & disables
ln -sfn /dev/null /etc/systemd/system/bolt.service
systemctl disable systemd-networkd.service systemd-networkd.socket systemd-homed.service \
  tb-usb-ncm.service tb-usb-ncm-watch.service 2>/dev/null || true
# Ensure MTP-only USB services are enabled
systemctl enable tb-mtp.service tb-usb-mtp.service tb-usb-mgr.service 2>/dev/null || true
# Ensure tb-dp-mirror & dexhid remain on-demand (udev hotplug), not always-on
rm -f /etc/systemd/user/default.target.wants/tb-dp-mirror.service \
      /etc/systemd/user/default.target.wants/dexhid.service \
      /etc/systemd/user/graphical-session.target.wants/tb-dp-mirror.service \
      /etc/systemd/user/graphical-session.target.wants/dexhid.service
# Ensure tb-face-daemon is socket-activated (not always-on)
rm -f /etc/systemd/user/default.target.wants/tb-face-daemon.service \
      /etc/systemd/user/graphical-session.target.wants/tb-face-daemon.service
mkdir -p /etc/systemd/user/sockets.target.wants
if [ -f /etc/systemd/user/tb-face-daemon.socket ]; then
  ln -sfn /etc/systemd/user/tb-face-daemon.socket \
          /etc/systemd/user/sockets.target.wants/tb-face-daemon.socket
fi
# Mirror user-level memory-saving masks to /etc/systemd/user/ so every new OOBE user inherits them
for u in \
  gvfs-afc-volume-monitor.service \
  gvfs-gphoto2-volume-monitor.service \
  gvfs-goa-volume-monitor.service \
  evolution-addressbook-factory.service \
  evolution-calendar-factory.service \
  evolution-source-registry.service \
  org.gnome.SettingsDaemon.PrintNotifications.service \
  org.gnome.SettingsDaemon.Sharing.service \
  org.gnome.SettingsDaemon.Smartcard.service \
  org.gnome.SettingsDaemon.Wwan.service; do
  ln -sfn /dev/null "/etc/systemd/user/$u"
done

say "9. install first-boot online rootfs auto-expansion (tb-growfs.service)"
cat > /usr/local/sbin/tb-growfs <<'EOF'
#!/bin/sh
# TB710FU: expand the fastboot-flashed ext4 rootfs online to fill userdata
# (supports 128 GB / 256 GB / 512 GB UFS SKUs automatically).
set -eu

SRC="$(findmnt -n -o SOURCE /)"
[ -b "$SRC" ] || exit 0
echo "tb-growfs: resizing $SRC to full partition capacity..."
/usr/bin/resize2fs "$SRC"
touch /var/lib/tb-growfs.done
echo "tb-growfs: done"
EOF
chmod 0755 /usr/local/sbin/tb-growfs

cat > /etc/systemd/system/tb-growfs.service <<'EOF'
[Unit]
Description=TB710FU first-boot ext4 rootfs auto-expand to userdata size
DefaultDependencies=no
After=systemd-remount-fs.service
Before=local-fs.target sysinit.target
ConditionPathExists=!/var/lib/tb-growfs.done

[Service]
Type=oneshot
ExecStart=/usr/local/sbin/tb-growfs
RemainAfterExit=yes
TimeoutStartSec=120

[Install]
WantedBy=local-fs.target
EOF

systemctl enable tb-growfs.service >/dev/null 2>&1 || true

say "10. normalize permissions, symlinks, and fstab"
find / -xdev -type d -perm -0002 ! -path /tmp ! -path /var/tmp -exec chmod go-w {} + 2>/dev/null || true
chmod 1777 /tmp /var/tmp
ln -sfn /proc/self/mounts /etc/mtab
ln -sfn /run/systemd/resolve/stub-resolv.conf /etc/resolv.conf
printf 'LABEL=arch-root  /  ext4  rw,noatime  0 1\n' > /etc/fstab

# Remove any logs created during chroot pacman/dconf operations
rm -rf /var/log/* /var/cache/pacman/pkg/*

say "11. verify critical binaries have zero missing shared libraries"
MISSING=0
for bin in \
  /usr/bin/gnome-shell /usr/bin/gnome-control-center /usr/bin/gdm \
  /usr/bin/firefox /usr/bin/nautilus /usr/bin/snapshot \
  /usr/bin/shelly /usr/bin/shelly-ui /usr/bin/btop /usr/bin/vim \
  /usr/lib/gnome-initial-setup \
  /usr/local/bin/tb-edge-guard /usr/local/bin/tb-updaterd \
  /usr/local/lib/libtb-settings-edge.so \
  /usr/local/lib/libtb-settings-face.so \
  /usr/local/lib/libtb-settings-updater.so \
  /usr/local/lib/libtb-snapshot-af.so; do
  if [ ! -e "$bin" ]; then
    echo "FAIL: missing binary $bin"
    MISSING=1
    continue
  fi
  if ldd "$bin" 2>/dev/null | grep -q "not found"; then
    echo "FAIL: broken shared libraries in $bin:"
    ldd "$bin" | grep "not found"
    MISSING=1
  fi
done
[ "$MISSING" = 0 ] || exit 1

sync
echo "CLEAN-FASTBOOT-OK"
