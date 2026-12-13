#!/bin/sh
# Rollback tb-face-daemon memory optimization on TB710FU.
# Restores the original script + removes the allocator drop-in, then restarts
# the user service. Everything it touches was backed up before deployment.
set -eu

BK=/var/backups/tb710fu-face-mem-20261125
USER=alarm

if [ ! -f "$BK/tb-face-daemon.orig" ]; then
  echo "backup missing at $BK - refusing to roll back" >&2
  exit 1
fi

echo "== verify backup integrity =="
(cd "$BK" && sha256sum -c SHA256SUMS)

echo "== restore original daemon script =="
install -m 0755 -o root -g root "$BK/tb-face-daemon.orig" /usr/local/bin/tb-face-daemon

echo "== remove allocator drop-in =="
rm -rf /etc/systemd/user/tb-face-daemon.service.d/10-mem.conf
if [ -d /etc/systemd/user/tb-face-daemon.service.d ] && \
   [ -z "$(ls -A /etc/systemd/user/tb-face-daemon.service.d 2>/dev/null)" ]; then
  rmdir /etc/systemd/user/tb-face-daemon.service.d
fi

echo "== restart user service =="
systemctl --user --machine="${USER}@.host" daemon-reload
systemctl --user --machine="${USER}@.host" restart tb-face-daemon.service
sleep 3
systemctl --user --machine="${USER}@.host" show tb-face-daemon.service \
  -p ActiveState -p SubState -p MainPID -p DropInPaths

PID=$(pgrep -f "venv/bin/python3 /usr/local/bin/tb-face-daemon" | head -1)
echo "== running script hash =="
sha256sum /usr/local/bin/tb-face-daemon
echo "== process env (MALLOC_ARENA_MAX must be absent) =="
tr '\0' '\n' < "/proc/${PID}/environ" | grep -i ARENA || echo "(no MALLOC_ARENA_MAX - OK)"

echo "== optional: restore config/faces from backup =="
echo "  cp -a $BK/config.json.orig /home/alarm/.config/tb-face-unlock/config.json"
echo "  cp -a $BK/faces.json.orig  /home/alarm/.config/tb-face-unlock/faces.json"
echo "  (not done automatically - only if those files were damaged)"
