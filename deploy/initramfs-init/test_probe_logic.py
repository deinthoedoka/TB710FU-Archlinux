#!/usr/bin/env python3
"""Replay the real /init partition-probe loop against fake uevent files.

The bug was pure ordering: try_partition() polls for 15s (15 x 1s sleep) before
giving up. With `arch steamos userdata` the two misses cost 30s. This simulates
the loop with only `userdata` present and counts the sleeps the tablet will do.
"""
import os, re, sys, zlib

# Read /init out of the image we actually ship, not from a temp extraction.
IMG = os.environ.get("OUT") or os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "Image-init-userdata.img")
MAGIC = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"


def extract_init(path):
    d = open(path, "rb").read()
    i = d.find(MAGIC)
    while i >= 0:
        try:
            o = zlib.decompressobj(31)
            raw = o.decompress(d[i:]); raw += o.flush()
        except Exception:
            i = d.find(MAGIC, i + 1)
            continue
        if raw[:6] == b"070701" and b"TRAILER!!!" in raw:
            p = 0
            while raw[p:p + 6] == b"070701":
                h = lambda a, b: int(raw[p + a:p + a + b], 16)
                ns, fs = h(94, 8), h(54, 8)
                name = raw[p + 110:p + 110 + ns - 1].decode()
                do = (p + 110 + ns + 3) & ~3
                if name == "init":
                    return raw[do:do + fs].decode()
                p = (do + fs + 3) & ~3
                if name == "TRAILER!!!":
                    break
        i = d.find(MAGIC, i + 1)
    sys.exit(f"no /init found in {path}")


src = extract_init(IMG)
m = re.search(r"^for want in ([a-z ]+); do try_partition", src, re.M)
assert m, "could not find the probe line"
order = m.group(1).split()
print("probe order in flashed init:", order)

PRESENT = {"userdata"}          # what the tablet's GPT actually has
TIMEOUT = 15                    # while [ $n -lt 15 ]
sleeps = 0
hit = None
for want in order:
    if want in PRESENT:
        hit = want
        break
    sleeps += TIMEOUT          # full 15 x sleep 1 rounds, then return 1
print(f"simulated poll sleeps before mount: {sleeps}s  (hit={hit})")

OLD_ORDER = ["arch", "steamos", "userdata"]
old_sleeps = 0
for want in OLD_ORDER:
    if want in PRESENT:
        break
    old_sleeps += TIMEOUT
print(f"old init would have slept:          {old_sleeps}s -> {old_sleeps - sleeps}s saved")

assert hit == "userdata", "userdata must be the partition that gets used"
assert sleeps == 0, f"still burning {sleeps}s of black screen"
assert old_sleeps == 30, "the old order should cost exactly two 15s rounds"
print("\nPASS: root is found on the first probe, no PARTNAME polling delay.")
