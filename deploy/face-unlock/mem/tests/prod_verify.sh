#!/bin/bash
# Production functional checks against the live daemon on TB710FU.
PY=/opt/tb-face-unlock/venv/bin/python3
U=/run/user/1000/tb-face-unlock.sock
P=/run/tb-face-unlock/uid-1000/face.sock

run() {
  su alarm -c "timeout 25 $PY /tmp/prod_check.py $1 '$2' ${3:-1} ${4:-12}" 2>&1 | tail -n +1
}

echo "--- [1] get_state on user socket ---"
run "$U" '{"cmd":"get_state"}' 1

echo "--- [2] get_state on PAM socket ---"
run "$P" '{"cmd":"get_state"}' 1

echo "--- [3] unknown cmd ---"
run "$U" '{"cmd":"zzz"}' 1

echo "--- [4] embedding leak check (must be 0) ---"
run "$U" '{"cmd":"get_state"}' 1 | grep -o embeddings | wc -l

echo "--- [5] verify test_mode: real camera,无人 -> scanning then timeout ---"
run "$U" '{"cmd":"verify","test_mode":true,"timeout":6}' 20 16

echo "--- [6] pam source gate (pam_enabled=true) ---"
run "$U" '{"cmd":"verify","source":"pam","timeout":3}' 5 12

echo "--- [7] cancel ---"
run "$U" '{"cmd":"cancel"}' 1

echo "--- [8] state after all sessions (must be idle) ---"
run "$U" '{"cmd":"get_state"}' 1 | head -1

echo "--- [9] data/privacy integrity ---"
sha256sum /home/alarm/.config/tb-face-unlock/faces.json /home/alarm/.config/tb-face-unlock/config.json
stat -c "%a %U:%G %n" /home/alarm/.config/tb-face-unlock /home/alarm/.config/tb-face-unlock/faces.json "$U" "$P"

echo "--- [10] service state ---"
systemctl --user --machine=alarm@.host show tb-face-daemon.service \
  -p ActiveState -p SubState -p NRestarts -p MemoryCurrent -p MemoryPeak -p DropInPaths

echo "--- [11] system health ---"
is-system-running
systemctl --user --machine=alarm@.host --failed --no-legend | head -5
systemctl --failed --no-legend | head -5

echo "--- [12] live process ---"
PID=$(pgrep -f "venv/bin/python3 /usr/local/bin/tb-face-daemon" | head -1)
echo "PID=$PID threads=$(ls /proc/$PID/task | wc -l) fds=$(ls /proc/$PID/fd | wc -l)"
awk '/^VmRSS|^RssAnon|^RssFile|^VmData|^Threads/{printf "%s %s\n", $1, $2}' /proc/$PID/status
awk '/^Pss:|^AnonHugePages/{print}' /proc/$PID/smaps_rollup
tr '\0' '\n' < /proc/$PID/environ | grep -i ARENA
