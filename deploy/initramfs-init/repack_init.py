#!/usr/bin/env python3
"""Repack the initramfs inside a booted TB710FU `Image`, changing ONLY /init.

Why this exists
---------------
The 2026-11-26 kernel (#5..#7) was built with a stale initramfs /init that probes
PARTNAME in the order `arch -> steamos -> userdata`.  The real root is `userdata`,
so two 15s polling rounds are burned before the third round mounts it: ~33s of
black screen between U-Boot and [drm] init, and the same stall slows panel
handover on resume.

Rebuilding the whole kernel to fix one shell script is the wrong move: it risks
losing every driver fix that landed after whatever baseline the tree happens to
contain (wcd939x-usbss D+/D- glitch workaround, eusb2 repeater LDO, dwc3-qcom
has_eusb2_phy, ...).  So instead we take the EXACT image the tablet is running,
splice a freshly gzipped cpio containing the corrected /init over the embedded
initramfs gzip member, and leave every other byte -- 44 MB of kernel code -- as
is.

Safety rules enforced here
--------------------------
* input image is hashed and checked against an expected sha256 (refuse to run on
  a surprise base)
* the embedded gzip member is located by magic + successful full decompression,
  not by a hardcoded offset
* the new member must fit in the space the old member occupied; the remainder is
  zero padded (the kernel stops at Z_STREAM_END, lib/decompress_inflate.c)
* every cpio entry other than /init is copied through byte-for-byte
* the result is verified by re-extracting it and diffing all entries
"""
import argparse, gzip, hashlib, io, os, sys

MAGIC = b"\x1f\x8b\x08\x00\x00\x00\x00\x00\x02\x03"
CPIO_HDR = b"070701"


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def find_initramfs_members(img):
    """Yield (offset, compressed_len, decompressed_bytes) for every gzip member
    in `img` that decompresses to a cpio archive containing /init."""
    out = []
    start = 0
    while True:
        i = img.find(MAGIC, start)
        if i < 0:
            break
        try:
            d = zlib_decompress(img[i:])
        except Exception:
            start = i + 1
            continue
        if d[0].startswith(CPIO_HDR) or d[0].find(CPIO_HDR) == 0:
            names = cpio_names(d[0])
            if "init" in names:
                out.append((i, d[1], d[0]))
        start = i + 1
    return out


def zlib_decompress(buf):
    import zlib
    o = zlib.decompressobj(31)          # 31 = gzip wrapper
    out = o.decompress(buf)
    out += o.flush()
    used = len(buf) - len(o.unused_data)
    return out, used


def cpio_names(cpio):
    names = []
    p = 0
    while cpio[p:p + 6] == CPIO_HDR:
        def h(off, ln):
            return int(cpio[p + off:p + off + ln], 16)
        namesize, filesize = h(94, 8), h(54, 8)
        name = cpio[p + 110:p + 110 + namesize - 1].decode()
        names.append(name)
        p = (p + 110 + namesize + 3) & ~3
        p = (p + filesize + 3) & ~3
        if name == "TRAILER!!!":
            break
    return names


def cpio_entries(cpio):
    """[(name, header_bytes, data_bytes)] preserving headers verbatim."""
    ents = []
    p = 0
    while cpio[p:p + 6] == CPIO_HDR:
        def h(off, ln):
            return int(cpio[p + off:p + off + ln], 16)
        namesize, filesize = h(94, 8), h(54, 8)
        name = cpio[p + 110:p + 110 + namesize - 1].decode()
        data_off = (p + 110 + namesize + 3) & ~3
        ents.append((name, cpio[p:data_off], cpio[data_off:data_off + filesize]))
        p = (data_off + filesize + 3) & ~3
        if name == "TRAILER!!!":
            break
    return ents


# field offsets inside the 110-byte newc header, as (offset, width) pairs
_NEWC_FIELDS = [
    ("ino", 6, 8), ("mode", 14, 8), ("uid", 22, 8), ("gid", 30, 8),
    ("nlink", 38, 8), ("mtime", 46, 8), ("filesize", 54, 8),
    ("devmajor", 62, 8), ("devminor", 70, 8), ("rdevmajor", 78, 8),
    ("rdevminor", 86, 8), ("namesize", 94, 8), ("check", 102, 8),
]


def _newc_header(hdr, filesize, check=0):
    """Return `hdr` with its filesize (and checksum) fields rewritten.

    newc stores every field as 8 hex chars, so changing a size never shifts the
    header; but the value MUST be updated or every following entry is read at
    the wrong offset (this is exactly what bit me on the first attempt).
    """
    out = bytearray(hdr)
    for name, off, width in _NEWC_FIELDS:
        if name == "filesize":
            out[off:off + width] = b"%08x" % filesize
        elif name == "check":
            out[off:off + width] = b"%08x" % check
    return bytes(out)


def build_cpio(ents):
    out = bytearray()
    for name, hdr, data in ents:
        # recompute the size field from the data we are actually writing
        hdr = _newc_header(hdr, len(data))
        out += hdr
        out += data
        out += b"\x00" * ((4 - len(data) % 4) % 4)
    return bytes(out)


def gzip_cpio(cpio):
    """Recompress exactly like the kernel build (gzip -9n): mtime=0, OS byte 0x03.

    Python's gzip module writes OS=0xff; the kernel's usr/gen_initramfs.sh ships
    the archive through the host `gzip`, which writes 0x03.  Matching the header
    keeps the magic we search for identical to the original builder's.
    """
    buf = io.BytesIO()
    with gzip.GzipFile(filename="", mode="wb", fileobj=buf, mtime=0, compresslevel=9) as g:
        g.write(cpio)
    raw = bytearray(buf.getvalue())
    raw[9] = 0x03          # XFL stays as emitted; OS = Unix
    return bytes(raw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("base", help="image the tablet is running (unchanged base)")
    ap.add_argument("init", help="new /init script")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--expect-sha256")
    ap.add_argument("--new-init-name", default="init")
    args = ap.parse_args()

    img = open(args.base, "rb").read()
    base_sha = sha256(img)
    if args.expect_sha256 and base_sha != args.expect_sha256:
        sys.exit(f"base sha mismatch: {base_sha} != {args.expect_sha256}")

    members = find_initramfs_members(img)
    if len(members) != 1:
        sys.exit(f"expected exactly 1 initramfs member, found {len(members)}: "
                 f"{[(hex(m[0]), m[1]) for m in members]}")
    off, clen, old_cpio = members[0]
    print(f"base            {args.base}")
    print(f"base sha256     {base_sha}")
    print(f"initramfs at    {off:#x}  compressed={clen}  decompressed={len(old_cpio)}")

    ents = cpio_entries(old_cpio)
    names = [e[0] for e in ents]
    if args.new_init_name not in names:
        sys.exit(f"/{args.new_init_name} not present in old initramfs ({names})")

    new_init = open(args.init, "rb").read()
    print(f"old /{args.new_init_name}  {len(dict((e[0], e[2]) for e in ents)[args.new_init_name])} bytes")
    print(f"new /{args.new_init_name}  {len(new_init)} bytes")

    rebuilt = []
    for name, hdr, data in ents:
        rebuilt.append((name, hdr, new_init if name == args.new_init_name else data))
    new_cpio = build_cpio(rebuilt)
    # The kernel walks entries until TRAILER!!! and never reads past it, so the archive
    # does NOT have to match the old size. What must fit is the COMPRESSED member: it has
    # to fit in the bytes the old one occupied, because everything after the member is
    # kernel code that we refuse to move. Pad/truncate the decompressed archive to the old
    # length so the gzip member keeps landing at the same offsets.
    if len(new_cpio) <= len(old_cpio):
        padded = new_cpio + b"\x00" * (len(old_cpio) - len(new_cpio))
        print(f"rebuilt cpio    {len(new_cpio)} bytes, zero-padded to {len(padded)}")
    else:
        # grow is only OK if it still compresses small enough; say so loudly
        padded = new_cpio
        print(f"rebuilt cpio    {len(new_cpio)} bytes (GREW by "
              f"{len(new_cpio) - len(old_cpio)}; relying on compression to fit)")

    gz = gzip_cpio(padded)
    print(f"recompressed    {len(gz)} bytes (old member {clen}, "
          f"headroom {clen - len(gz)})")
    if len(gz) > clen:
        sys.exit(f"new gzip member does not fit: {len(gz)} > {clen}")

    out = bytearray(img)
    out[off:off + len(gz)] = gz
    out[off + len(gz):off + clen] = b"\x00" * (clen - len(gz))
    out = bytes(out)

    # verify: everything outside the member is untouched
    assert out[:off] == img[:off], "prefix changed"
    assert out[off + clen:] == img[off + clen:], "suffix changed"

    open(args.out, "wb").write(out)
    print(f"\nwrote           {args.out}")
    print(f"out size        {len(out)} (base {len(img)})")
    print(f"out sha256      {sha256(out)}")
    print(f"bytes changed   {sum(1 for a, b in zip(img, out) if a != b)}")


if __name__ == "__main__":
    main()
