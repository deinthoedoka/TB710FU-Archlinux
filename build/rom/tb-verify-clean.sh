#!/bin/bash
# tb-verify-clean.sh [ROOT]
#
# Verify that a TB710FU v3 ROM root — the live installed system (ROOT=/) or a
# mounted build image (ROOT=/mnt/whatever) — contains NO excluded application
# (LocalSend, QQ, ZCode, Brawl Stars) and NO personal data (Steam/Firefox
# accounts, Wi-Fi keys, Bluetooth pairings, host keys, droidloom cell state).
#
# Pure file/database checks: safe to run inside a chroot or against a read-only
# mount.  Exit code 0 = PASS, 1 = FAIL (every failed check is listed).
ROOT=${1:-/}
FAIL=0
ok()   { echo "  ok    $*"; }
bad()  { echo "  FAIL  $*"; FAIL=1; }
absent()  { local d=$1 p=$2; if [ -e "$ROOT$p" ]; then bad "$d ($p exists)"; else ok "$d"; fi; }
empty()   { local d=$1 p=$2; if [ -d "$ROOT$p" ] && [ -n "$(ls -A "$ROOT$p" 2>/dev/null)" ]; then bad "$d ($p not empty)"; else ok "$d"; fi; }
present() { local d=$1 p=$2; if [ -e "$ROOT$p" ]; then ok "$d"; else bad "$d ($p missing)"; fi; }
pkgabsent(){ local p=$1; if pacman -Qq --dbpath "$ROOT/var/lib/pacman" "$p" >/dev/null 2>&1; then bad "package $p installed"; else ok "package $p absent"; fi; }

echo "== excluded applications =="
for p in localsend-bin linuxqq zcode wechat-bin; do pkgabsent "$p"; done
absent "LocalSend binary tree"   /opt/localsend
absent "QQ binary tree"          /opt/QQ
absent "ZCode binary tree"       /opt/ZCode
absent "ZCode launcher"          /usr/bin/zcode
absent "LocalSend desktop entry" /usr/share/applications/localsend.desktop
absent "QQ desktop entry"        /usr/share/applications/qq.desktop
absent "ZCode desktop entry"     /usr/share/applications/zcode.desktop
absent "Brawl Stars launcher entry" /home/alarm/.local/share/applications/droidloom-5a64840e9edcb01fdd321c167a83ef40.desktop
absent "QQ user config"          /home/alarm/.config/QQ
absent "ZCode user data"         /home/alarm/.zcode
absent "LocalSend user data"     /home/alarm/.local/share/org.localsend.localsend_app
absent "Denial residue (retired)" /usr/bin/deniald
absent "Denial residue lib"      /usr/lib/denial

echo "== Android cell (droidloom) =="
present "cell user dir" /var/lib/droidloom/users/1000/data
empty   "cell userdata is a fresh factory state" /var/lib/droidloom/users/1000/data

echo "== Steam (client kept, personal data removed) =="
present "Steam ARM64 client" /home/alarm/.local/share/Steam/steamrtarm64/steam
present "steamapps dir exists (empty)" /home/alarm/.local/share/Steam/steamapps
empty   "steamapps has no games" /home/alarm/.local/share/Steam/steamapps
for f in userdata config appcache logs depotcache dumps registry.vdf loginvdf screenshots; do
  absent "Steam $f" "/home/alarm/.local/share/Steam/$f"
done
if find "$ROOT/home/alarm/.local/share/Steam" -maxdepth 2 -name 'ssfn*' 2>/dev/null | grep -q .; then
  bad "Steam ssfn token files"
else
  ok "no ssfn token files"
fi

echo "== Firefox =="
absent "Firefox profile dir"   /home/alarm/.mozilla
absent "Firefox config residue" /home/alarm/.config/mozilla
absent "Firefox cache residue"  /home/alarm/.cache/mozilla

echo "== system-level personal state =="
empty   "Wi-Fi connections"          /etc/NetworkManager/system-connections
empty   "Bluetooth pairings"         /var/lib/bluetooth
empty   "AccountsService users"      /var/lib/AccountsService/users
absent  "SSH host key"               /etc/ssh/ssh_host_ed25519_key
absent  "user dconf database"        /home/alarm/.config/dconf/user
absent  "user SSH key"               /home/alarm/.ssh/id_ed25519
if [ -s "$ROOT/etc/machine-id" ]; then bad "machine-id not blanked"; else ok "machine-id blanked"; fi
if grep -qi 'S302' "$ROOT/etc/hosts" 2>/dev/null; then
  bad "hosts still carries the Steamcommunity302 block"
else
  ok "hosts clean"
fi

echo "== kept applications =="
for p in /usr/bin/firefox /usr/bin/nautilus /usr/bin/gnome-shell \
         /usr/bin/gnome-control-center /usr/bin/shelly-ui \
         /usr/bin/droidloomd /usr/bin/droidloomctl \
         /usr/share/applications/steam.desktop /usr/share/applications/firefox.desktop \
         /usr/local/bin/tb-power-key; do
  present "kept $p" "$p"
done

echo
if [ "$FAIL" = 0 ]; then
  echo "VERIFY-CLEAN: PASS"
else
  echo "VERIFY-CLEAN: FAIL"
  exit 1
fi
