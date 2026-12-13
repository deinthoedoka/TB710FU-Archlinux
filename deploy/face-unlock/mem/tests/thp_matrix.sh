#!/bin/sh
# Compare THP / arena configs on a throwaway process. Read-only wrt production.
P=/opt/tb-face-unlock/venv/bin/python3
run() {
  local label="$1"; shift
  echo "### $label ###"
  env "$@" "$P" /tmp/thp_probe.py "$label" 2>/dev/null | grep -E "thp=" | sed 's/^/  /'
}
run "A-default" 
run "B-PYTHONTHP=never" PYTHONTHP=never
run "C-PYTHONTHP=madvise" PYTHONTHP=madvise
run "D-glibc.malloc.thp_size_thresh=-1" GLIBC_TUNABLES=glibc.malloc.thp_size_thresh=-1
run "E-arena2" MALLOC_ARENA_MAX=2
run "F-arena1" MALLOC_ARENA_MAX=1
run "G-combo-arena2-thpnever" MALLOC_ARENA_MAX=2 PYTHONTHP=never
echo
echo "=== full glibc tunable list (thp/arena/mmap/trim) ==="
/usr/lib/ld-linux-aarch64.so.1 --list-tunables | grep -iE "thp|hugetlb|arena|mmap|trim|top_pad"
