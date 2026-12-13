#!/usr/bin/env python3
"""tb-gpt-restore.py - restore a stock GPT dump onto a raw disk, deterministically.

The payload's gptfdisk (1.0.10) bailed out on `sgdisk -r` against the Ubuntu
partition table ("Cannot map many partitions 67 and 9"). A GPT dump from
`sgdisk -b` is just: [pad][primary header][backup header][entry array], all in
512-byte units while the target LUN uses 4096-byte sectors. This writes the
headers and the entry array back at the exact LBAs recorded in the dump and
lets the kernel re-read the table. Nothing outside the GPT structures is
touched: filesystem bytes stay intact until the installer formats them.

Usage: tb-gpt-restore.py <dump.gpt> <disk>
"""
import os
import struct
import sys


def read_hdr(f, off):
    sig, rev, hs = struct.unpack_from("<8sII", f, off)
    if sig != b"EFI PART":
        raise SystemExit(f"no EFI PART at {off}")
    my, alt, ful, lul = struct.unpack_from("<QQQQ", f, off + 24)
    arr, cnt, esz = struct.unpack_from("<QII", f, off + 72)
    return {"off": off, "my": my, "alt": alt, "ful": ful, "lul": lul,
            "arr": arr, "cnt": cnt, "esz": esz}


def main():
    dump, disk = sys.argv[1], sys.argv[2]
    data = open(dump, "rb").read()
    SECT = 4096
    # locate the two headers inside the dump
    offs = []
    i = data.find(b"EFI PART")
    while i >= 0:
        offs.append(i)
        i = data.find(b"EFI PART", i + 1)
    if len(offs) < 2:
        raise SystemExit("dump must contain primary and backup headers")
    ph = read_hdr(data, offs[0])
    bh = read_hdr(data, offs[1])
    arr_bytes = ph["cnt"] * ph["esz"]
    # entry array right after the backup header in the dump
    arr_pos = offs[1] + 96
    while arr_pos % 512:
        arr_pos += 1
    arr = data[arr_pos:arr_pos + arr_bytes]
    if len(arr) < arr_bytes:
        raise SystemExit("dump truncated: entry array missing")

    fh = os.open(disk, os.O_WRONLY)
    try:
        # primary header at its LBA, zero-padded to one sector
        hdr = data[offs[0]:offs[0] + 96].ljust(SECT, b"\0")
        os.pwrite(fh, hdr, ph["my"] * SECT)
        os.pwrite(fh, arr, ph["arr"] * SECT)
        # backup
        bhdr = data[offs[1]:offs[1] + 96].ljust(SECT, b"\0")
        os.pwrite(fh, bhdr, bh["my"] * SECT)
        os.pwrite(fh, arr, bh["arr"] * SECT)
        os.fsync(fh)
    finally:
        os.close(fh)
    used = sum(1 for i in range(ph["cnt"])
               if arr[i * ph["esz"]:(i + 1) * ph["esz"]] != b"\0" * ph["esz"])
    print(f"restored GPT: {ph['cnt']} slots ({used} used), "
          f"primary LBA {ph['my']}, array LBA {ph['arr']}, "
          f"backup LBA {bh['my']}, array LBA {bh['arr']}, "
          f"last_usable={ph['lul']}")


if __name__ == "__main__":
    main()
