#!/bin/sh
# Read-only sampler for tb-face-daemon memory. Usage: LABEL=xxx DURATION=3600 tb-mem-sample.sh
PID=$(pgrep -f "venv/bin/python3 /usr/local/bin/tb-face-daemon" | head -1)
[ -z "$PID" ] && { echo "no pid"; exit 1; }
LABEL="${LABEL:-post}"
OUT="/tmp/tbmem-${LABEL}.csv"
echo "ts,pid,rss_kb,anon_kb,file_kb,vdata_kb,pss_kb,uss_kb,vsize_kb,thp_kb,threads,fds,cgroup_kb" > "$OUT"
END=$(( $(date +%s) + ${DURATION:-3600} ))
CG=/sys/fs/cgroup/user.slice/user-1000.slice/user@1000.service/app.slice/tb-face-daemon.service/memory.current
while [ "$(date +%s)" -lt "$END" ]; do
  P=$(pgrep -f "venv/bin/python3 /usr/local/bin/tb-face-daemon" | head -1)
  if [ -z "$P" ]; then echo "$(date +%s),GONE,,,,,,,,,,," >> "$OUT"; sleep 30; continue; fi
  rss=$(awk '/^VmRSS/{print $2}' /proc/$P/status 2>/dev/null)
  anon=$(awk '/^RssAnon/{print $2}' /proc/$P/status 2>/dev/null)
  file=$(awk '/^RssFile/{print $2}' /proc/$P/status 2>/dev/null)
  vdata=$(awk '/^VmData/{print $2}' /proc/$P/status 2>/dev/null)
  vsize=$(awk '/^VmSize/{print $2}' /proc/$P/status 2>/dev/null)
  pss=$(awk '/^Pss:/{print $2}' /proc/$P/smaps_rollup 2>/dev/null)
  uss=$(awk '/^Private_Dirty/{print $2}' /proc/$P/smaps_rollup 2>/dev/null)
  thp=$(awk '/^AnonHugePages/{print $2}' /proc/$P/smaps_rollup 2>/dev/null)
  th=$(ls /proc/$P/task 2>/dev/null | wc -l)
  fd=$(ls /proc/$P/fd 2>/dev/null | wc -l)
  cg=$(cat "$CG" 2>/dev/null)
  echo "$(date +%s),$P,$rss,$anon,$file,$vdata,$pss,$uss,$vsize,$thp,$th,$fd,$cg" >> "$OUT"
  sleep 60
done
