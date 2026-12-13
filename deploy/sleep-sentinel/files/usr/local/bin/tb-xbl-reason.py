#!/usr/bin/env python3
"""Print the TB710FU bootloader's reset-reason lines.

SBL1 writes the reason for the *previous* reset into the reserved nomap
region `xbl-dt-log-merged@81a00000` on every boot, and that region survives
a warm reset (unlike DDR ramoops).  On this machine it reports:

    PM: Reset by PSHOLD
    PM: Reset Type: Warm Reset   (or Hard Reset / Shutdown)
    PM: Warm reset count:0x1
    ddr_init = 1 cold boot

That is the only record of *how* the machine came up, so the boot marker
logs it after every boot.

Two hard limits, both learned the hard way:
  * only the first two pages are read.  Pages from 0x81c00000 on SIGBUS
    even though they are inside the DT node, and 0x81c80000 (the AOP log)
    has wedged this device on read -- do not touch it.
  * the mmap+read must happen in a child: a SIGBUS kills the process that
    touches the page, and the parent has to stay alive to print.
"""

import mmap
import os
import re
import sys

BASE = 0x81A00000
LEN = 8192
PAGE = 4096
WANT = re.compile(rb"PM: Reset by|Reset Type|Warm reset count|ddr_init")


def read_page(off):
    """Read one page via /dev/mem in a child that may die on SIGBUS."""
    r, w = os.pipe()
    pid = os.fork()
    if pid == 0:
        os.close(r)
        try:
            fd = os.open("/dev/mem", os.O_RDONLY | os.O_SYNC)
            m = mmap.mmap(fd, PAGE, mmap.MAP_SHARED, mmap.PROT_READ,
                          offset=BASE + off)
            data = m[:]
            os.close(fd)
        except Exception:
            data = b""
        try:
            os.write(w, data)
        except OSError:
            pass
        os.close(w)
        os._exit(0)

    os.close(w)
    chunks = []
    while True:
        chunk = os.read(r, PAGE)
        if not chunk:
            break
        chunks.append(chunk)
    os.close(r)
    os.waitpid(pid, 0)
    return b"".join(chunks)


def main():
    blob = b"".join(read_page(off) for off in range(0, LEN, PAGE))
    if not blob:
        print("xbl-reason: /dev/mem unreadable")
        return 1

    seen = []
    for raw in re.findall(rb"[\x20-\x7e]{6,}", blob):
        if not WANT.search(raw):
            continue
        line = raw.decode("latin1").strip()
        if line not in seen:
            seen.append(line)

    if not seen:
        print("xbl-reason: no reset-reason lines in the log region")
        return 1
    for line in seen:
        print(line)
    return 0


if __name__ == "__main__":
    sys.exit(main())
