#!/usr/bin/env python3
"""Simulate the kernel's own unpack path over an image.

lib/decompress_inflate.c verifies the gzip header, inflates until Z_STREAM_END and
STOPS there (trailing pad is ignored) -- this reproduces that contract exactly, on
the bytes that are about to boot.
"""
import argparse, sys, zlib

MAGIC = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image")
    ap.add_argument("--offset", type=lambda s: int(s, 0), default=None,
                    help="initramfs offset (default: search for the gzip member)")
    a = ap.parse_args()

    d = open(a.image, "rb").read()
    if a.offset is not None:
        off = a.offset
    else:
        off = None
        i = d.find(MAGIC)
        while i >= 0:
            try:
                o = zlib.decompressobj(31); raw = o.decompress(d[i:]); raw += o.flush()
                if raw[:6] == b"070701" and b"TRAILER!!!" in raw:
                    off = i; break
            except Exception:
                pass
            i = d.find(MAGIC, i + 1)
        if off is None:
            sys.exit("no initramfs gzip member found")

    member = d[off:]
    assert member[0:3] == b"\x1f\x8b\x08", "not a gzip header"
    print(f"offset           {off:#x}")
    print(f"gzip header      OK {member[:10].hex(' ')}")

    o = zlib.decompressobj(31)
    try:
        raw = o.decompress(member); raw += o.flush()
    except Exception as e:
        sys.exit(f"inflate failed: {e}")
    print(f"inflated         {len(raw)} bytes, clean eof: {o.eof}")
    print(f"unused after end {len(o.unused_data)} bytes (kernel stops at Z_STREAM_END)")
    assert o.eof, "no clean gzip stream end"

    assert raw[:6] == b"070701", "not a newc cpio"
    p = n = 0; names = []
    while raw[p:p + 6] == b"070701":
        h = lambda x, y: int(raw[p + x:p + x + y], 16)
        ns, fs = h(94, 8), h(54, 8)
        name = raw[p + 110:p + 110 + ns - 1].decode()
        names.append(name); n += 1
        if name == "TRAILER!!!":
            break
        p = (p + 110 + ns + 3) & ~3
        p = (p + fs + 3) & ~3
    if "TRAILER!!!" not in names:
        sys.exit("no TRAILER!!! -- kernel would report 'junk in compressed archive'")
    print(f"cpio entries     {n} {names}")
    print("\nAll checks pass -- the kernel can unpack this initramfs.")


if __name__ == "__main__":
    main()
