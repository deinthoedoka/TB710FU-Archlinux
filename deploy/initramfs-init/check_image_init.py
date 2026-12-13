#!/usr/bin/env python3
"""Print the /init root-probe order that is ACTUALLY embedded in a kernel Image.

Run this on any `Image` before flashing it. The 2026-11-26 regression was shipped
because nobody looked at the embedded initramfs -- the source tree said one thing
and the packaged Image said another. Never trust the tree; read the artifact.

Usage:
    python3 check_image_init.py <Image> [--expect "userdata arch steamos"]

Exit code 0 when the expectation matches (or is omitted), 1 otherwise.
"""
import argparse, hashlib, re, sys, zlib

MAGIC = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"
EXPECT_DEFAULT = "userdata arch steamos"


def find_init(d):
    """Return (offset, compressed_len, init_bytes) for the initramfs member."""
    i = d.find(MAGIC)
    while i >= 0:
        try:
            o = zlib.decompressobj(31)
            raw = o.decompress(d[i:])
            raw += o.flush()
        except Exception:
            i = d.find(MAGIC, i + 1)
            continue
        if raw[:6] == b"070701" and b"TRAILER!!!" in raw:
            init = _cpio_get(raw, "init")
            if init is not None:
                return i, len(d) - i - len(o.unused_data), init
        i = d.find(MAGIC, i + 1)
    return None


def _cpio_get(cpio, want):
    p = 0
    while cpio[p:p + 6] == b"070701":
        def h(off, ln):
            return int(cpio[p + off:p + off + ln], 16)
        namesize, filesize = h(94, 8), h(54, 8)
        name = cpio[p + 110:p + 110 + namesize - 1].decode()
        data_off = (p + 110 + namesize + 3) & ~3
        if name == want:
            return cpio[data_off:data_off + filesize]
        p = (data_off + filesize + 3) & ~3
        if name == "TRAILER!!!":
            break
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--expect", default=EXPECT_DEFAULT,
                    help=f"expected probe order (default: {EXPECT_DEFAULT!r})")
    a = ap.parse_args()

    d = open(a.image, "rb").read()
    print(f"image      {a.image}")
    print(f"size       {len(d)}")
    print(f"sha256     {hashlib.sha256(d).hexdigest()}")
    if d[0x38:0x3c] != b"ARM\x64":
        print(f"NOT an arm64 Image (magic {d[0x38:0x3c]!r})")
        return 1

    found = find_init(d)
    if not found:
        print("no initramfs with an /init found -- is this the right file?")
        return 1
    off, clen, init = found
    print(f"initramfs  offset={off:#x} compressed={clen}")

    txt = init.decode("utf-8", "replace")
    m = re.search(r"^for want in ([a-z ]+); do try_partition", txt, re.M)
    if not m:
        print("could not find the 'for want in ...' probe line in /init")
        print("--- /init ---")
        print(txt)
        return 1
    order = " ".join(m.group(1).split())
    print(f"/init size {len(init)} bytes")
    print(f"probe order  {order!r}")

    if order != a.expect:
        print(f"\nMISMATCH -- expected {a.expect!r}")
        if order.startswith("arch"):
            print("This is the 2026-11-26 regression: 'arch'/'steamos' are probed "
                  "before 'userdata', costing 2 x 15s before the root mounts.")
        print("DO NOT FLASH THIS IMAGE.")
        return 1

    print("\nOK -- root is found on the first probe; no PARTNAME polling delay.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
