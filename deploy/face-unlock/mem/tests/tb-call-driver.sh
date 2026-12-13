#!/bin/sh
# Gentle repeated-call driver during the observation window: opens the real
# camera a few times per interval and lets the daemon return to idle.
# This emulates repeated lock-screen unlock attempts without hogging the camera.
PY=/opt/tb-face-unlock/venv/bin/python3
SOCK=/run/user/1000/tb-face-unlock.sock
ROUNDS="${ROUNDS:-8}"
INTERVAL="${INTERVAL:-300}"
LOG=/tmp/tbmem-calls.log
: > "$LOG"
i=0
while [ "$i" -lt "$ROUNDS" ]; do
  i=$((i + 1))
  ts=$(date +%s)
  out=$(su alarm -c "timeout 20 $PY /tmp/prod_check.py $SOCK '{\"cmd\":\"verify\",\"test_mode\":true,\"timeout\":3}' 20 8" 2>&1 | tr '\n' ' ')
  P=$(pgrep -f "venv/bin/python3 /usr/local/bin/tb-face-daemon" | head -1)
  rss=$(awk '/^VmRSS/{print $2}' /proc/$P/status 2>/dev/null)
  pss=$(awk '/^Pss:/{print $2}' /proc/$P/smaps_rollup 2>/dev/null)
  th=$(ls /proc/$P/task 2>/dev/null | wc -l)
  fd=$(ls /proc/$P/fd 2>/dev/null | wc -l)
  echo "$ts call=$i rss=${rss}kB pss=${pss}kB threads=$th fds=$fd events: $out" >> "$LOG"
  sleep "$INTERVAL"
done
echo "done rounds=$i" >> "$LOG"
