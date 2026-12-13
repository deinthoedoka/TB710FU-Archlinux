#!/bin/sh
# Exercise the production enroll path with the REAL camera, then cancel it
# mid-session (before the 5th sample can be captured) so faces.json can never
# be modified. Verifies rotate_scratch + preview + embedding pipeline and
# proves data integrity via sha256.
PY=/opt/tb-face-unlock/venv/bin/python3
SOCK=/run/tb-face-unlock/uid-1000/face.sock
FACES=/home/alarm/.config/tb-face-unlock/faces.json
CFG=/home/alarm/.config/tb-face-unlock/config.json

BEFORE=$(sha256sum "$FACES" | awk '{print $1}')
CFGBEFORE=$(sha256sum "$CFG" | awk '{print $1}')
echo "faces.json sha BEFORE = $BEFORE"

# Enroll needs >=0.45s between samples and 5 samples => >=2.25s minimum.
# Cancel at ~1.6s: path fully exercised, completion impossible.
( su alarm -c "timeout 25 $PY /tmp/prod_check.py $SOCK '{\"cmd\":\"enroll\",\"name\":\"__mem_probe__\",\"samples\":5,\"timeout\":12}' 200 20" > /tmp/enroll-out.txt 2>&1 ) &
ENROLL_JOB=$!
sleep 1.6
su alarm -c "timeout 10 $PY /tmp/prod_check.py $SOCK '{\"cmd\":\"cancel\"}' 1 5" 2>&1 | tail -2
wait $ENROLL_JOB 2>/dev/null

echo "--- enroll event stream (first 6 + last 2) ---"
head -6 /tmp/enroll-out.txt
echo "  ..."
tail -2 /tmp/enroll-out.txt
echo "preview events seen: $(grep -c preview /tmp/enroll-out.txt)"

AFTER=$(sha256sum "$FACES" | awk '{print $1}')
CFGAFTER=$(sha256sum "$CFG" | awk '{print $1}')
echo "faces.json sha AFTER  = $AFTER"
[ "$BEFORE" = "$AFTER" ] && echo "FACES DATA INTEGRITY: UNCHANGED (PASS)" || echo "FACES DATA INTEGRITY: MODIFIED (FAIL)"
[ "$CFGBEFORE" = "$CFGAFTER" ] && echo "CONFIG INTEGRITY: UNCHANGED (PASS)" || echo "CONFIG INTEGRITY: MODIFIED (FAIL)"

echo "--- state after cancel (must be idle) ---"
su alarm -c "timeout 10 $PY /tmp/prod_check.py $SOCK '{\"cmd\":\"get_state\"}' 1 5" 2>&1 | head -1

echo "--- process after enroll session ---"
P=$(pgrep -f "venv/bin/python3 /usr/local/bin/tb-face-daemon" | head -1)
echo "PID=$P threads=$(ls /proc/$P/task|wc -l) fds=$(ls /proc/$P/fd|wc -l)"
awk '/^VmRSS|^RssAnon/{printf "%s %s\n", $1, $2}' /proc/$P/status
awk '/^Pss:|^AnonHugePages/{print}' /proc/$P/smaps_rollup
