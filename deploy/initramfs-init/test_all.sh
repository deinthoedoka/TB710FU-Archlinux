#!/bin/sh
# Regression suite for the TB710FU initramfs root-probe fix.
# Everything here runs on ordinary x86_64 Linux, no tablet required.
set -e
cd "$(dirname "$0")"

# base = the image the tablet is currently running (pre-fix)
# out  = the repacked image you intend to flash
BASE=${BASE:-Image-base-running.img}
OUT=${OUT:-Image-init-userdata.img}
{ [ -f "$BASE" ] && [ -f "$OUT" ]; } || {
  echo "set BASE=<pre-fix Image> and OUT=<repacked Image> first" >&2; exit 2; }

echo "== 1. check_image_init rejects the bad (pre-fix) image =="
if python3 check_image_init.py "$BASE" >/dev/null 2>&1; then
  echo "  FAIL: bad image was accepted"; exit 1
fi
echo "  PASS"

echo "== 2. check_image_init accepts the shipped image =="
python3 check_image_init.py "$OUT" >/dev/null
echo "  PASS"

echo "== 3. only /init differs; kernel code byte-identical =="
python3 - "$BASE" "$OUT" <<'PY'
import sys, zlib
BASE, OUT = sys.argv[1], sys.argv[2]
M = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"
def mem(f):
    d = open(f, "rb").read(); i = d.find(M)
    while i >= 0:
        try:
            o = zlib.decompressobj(31); raw = o.decompress(d[i:]); raw += o.flush()
            if raw[:6] == b"070701" and b"TRAILER!!!" in raw:
                return d, i, len(d) - i - len(o.unused_data), raw
        except Exception:
            pass
        i = d.find(M, i + 1)
    sys.exit("no member")
def ents(c):
    r = {}; p = 0
    while c[p:p+6] == b"070701":
        h = lambda o,l: int(c[p+o:p+o+l],16)
        ns, fs = h(94,8), h(54,8)
        n = c[p+110:p+110+ns-1].decode(); do = (p+110+ns+3)&~3
        r[n] = c[do:do+fs]; p = (do+fs+3)&~3
        if n == "TRAILER!!!": break
    return r
b,bo,bl,br = mem(BASE)
n,no,nl,nr = mem(OUT)
assert bo == no, "member moved"
assert nl <= bl, "member does not fit"
assert n[:bo] == b[:bo], "prefix changed"
assert n[bo+bl:] == b[bo+bl:], "code after member changed"
eb, en = ents(br), ents(nr)
assert set(eb) == set(en), "entry set changed"
assert [k for k in eb if eb[k] != en[k]] == ["init"], "more than /init changed"
assert b"for want in userdata arch steamos" in en["init"]
print("  PASS")
PY

echo "== 4. probe logic costs zero polling rounds =="
python3 test_probe_logic.py >/dev/null

echo "== 5. new /init is valid POSIX sh =="
sh -n ../../distro-arch/tb710fu-archlinux/build/initramfs/init
echo "  PASS"

echo
echo "ALL CHECKS PASSED"
