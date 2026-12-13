#!/usr/bin/env python3
"""Patch libcamera 0.7.2 ipa_soft_simple.so (aarch64) Agc::updateExposure speed.

Upstream libcamera 0.7.2 hardcodes kP = 0.04f and step clamp +/-0.15f (every 4 frames),
which takes 12-20 seconds to adapt between dark and bright scenes.
This patch raises kP to 0.25f and step clamp to +/-0.375f (0.625x..1.375x per 4 frames),
bringing convergence down to ~1-3 seconds without oscillation.
"""

import os
import shutil
import struct
import sys

TARGET = sys.argv[1] if len(sys.argv) > 1 else "/usr/lib/libcamera/ipa/ipa_soft_simple.so"
BACKUP = "/root/ipa_soft_simple.so.orig"

PATCHES = [
    # (file_offset, old_insn, new_insn, desc)
    (0x20C2C, 0x529AE140, 0x52800000, "kP lo16 = 0x0000"),
    (0x20C30, 0x72A7A460, 0x72A7D000, "kP hi16 = 0x3e80 (0.25f)"),
    (0x20C38, 0x52933340, 0x52800000, "min_delta lo16 = 0x0000"),
    (0x20C3C, 0x72B7C320, 0x72B7D800, "min_delta hi16 = 0xbec0 (-0.375f)"),
    (0x20C48, 0x52933340, 0x52800000, "max_delta lo16 = 0x0000"),
    (0x20C54, 0x72A7C320, 0x72A7D800, "max_delta hi16 = 0x3ec0 (+0.375f)"),
    (0x20CB8, 0x52866660, 0x52800000, "max_factor lo16 = 0x0000"),
    (0x20CBC, 0x72A7F260, 0x72A7F600, "max_factor hi16 = 0x3fb0 (1.375f)"),
    (0x20E90, 0x72A7EB20, 0x72A7E400, "min_factor hi16 = 0x3f20 (0.625f)"),
]


def main() -> int:
    if not os.path.exists(BACKUP):
        shutil.copy2(TARGET, BACKUP)
        print(f"Backed up {TARGET} -> {BACKUP}")

    data = bytearray(open(TARGET, "rb").read())
    already_patched = all(
        struct.unpack_from("<I", data, off)[0] == new_i for off, _, new_i, _ in PATCHES
    )
    if already_patched:
        print(f"{TARGET} is already patched.")
        return 0

    for off, old_i, new_i, desc in PATCHES:
        cur = struct.unpack_from("<I", data, off)[0]
        if cur != old_i:
            print(
                f"ERROR: mismatch at {hex(off)} ({desc}): got {hex(cur)}, expected {hex(old_i)}. "
                "libcamera version may have changed.",
                file=sys.stderr,
            )
            return 1
        struct.pack_into("<I", data, off, new_i)
        print(f"Patched {hex(off)} ({desc}): {hex(old_i)} -> {hex(new_i)}")

    tmp = TARGET + ".new"
    with open(tmp, "wb") as f:
        f.write(data)
    os.chmod(tmp, 0o755)
    os.replace(tmp, TARGET)
    print(f"Updated {TARGET} successfully.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
