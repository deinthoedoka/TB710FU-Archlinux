#!/usr/bin/env python3
"""Pack TB710FU U-Boot (u-boot.bin with OF_SEPARATE DTB) into an Android Boot
Header v4 image signed with TB710FU's AVB testkey_rsa4096.pem.
"""
import argparse, hashlib, os, re, struct, subprocess, sys

PAGE = 4096
PART_SIZE = 100663296
TOOLS = os.path.abspath(os.path.join(os.path.dirname(__file__), "../../tools"))
AVBTOOL = os.path.join(TOOLS, "avbtool.py")
TESTKEY = os.path.join(TOOLS, "testkey_rsa4096.pem")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True,
                    help="Reference v4 boot image for header template and AVB metadata")
    ap.add_argument("--uboot", default="src/u-boot/u-boot.bin",
                    help="Path to u-boot.bin (OF_SEPARATE)")
    ap.add_argument("--out", default="out/boot_uefi_uboot.img",
                    help="Output signed boot image path")
    a = ap.parse_args()

    uboot = open(a.uboot, "rb").read()
    assert uboot[0x38:0x3c] == b"ARMd", "u-boot.bin missing ARM64 Image magic 'ARMd'"
    img_sz = struct.unpack_from("<Q", uboot, 0x10)[0]
    assert img_sz >= len(uboot) and img_sz < 64 * 1024 * 1024, f"invalid ARM64 image_size {img_sz:#x}"

    base = open(a.base, "rb").read()
    assert len(base) == PART_SIZE, f"base size {len(base)} != {PART_SIZE}"
    assert base[:8] == b"ANDROID!", "base is not an ANDROID! boot image"
    hdr_ver = struct.unpack_from("<I", base, 40)[0]
    assert hdr_ver == 4, f"expected header v4, got {hdr_ver}"

    hdr = bytearray(base[:PAGE])
    # Update kernel_size (offset 8) and clear ramdisk_size (offset 12)
    struct.pack_into("<I", hdr, 8, len(uboot))
    struct.pack_into("<I", hdr, 12, 0)
    # Clear cmdline (offset 44, 1536 bytes in v4) — U-Boot uses its own env and systemd-boot passes Linux cmdline
    hdr[44:44 + 1536] = b"\0" * 1536

    payload_cap = PART_SIZE - 1024 * 1024
    raw = bytes(hdr) + uboot
    assert len(raw) <= payload_cap
    raw += b"\0" * (payload_cap - len(raw))

    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    open(a.out, "wb").write(raw)

    # Extract AVB metadata from base image and sign
    info = subprocess.run([sys.executable, AVBTOOL, "info_image", "--image", a.base],
                          capture_output=True, text=True, check=True).stdout
    salt = info.split("Salt:")[1].split("\n")[0].strip()
    rb = info.split("Rollback Index:")[1].split("\n")[0].strip()
    props, seen = [], set()
    for k, v in re.findall(r"Prop: (\S+) -> '([^']*)'", info):
        if (k, v) not in seen:
            seen.add((k, v))
            props += ["--prop", f"{k}:{v}"]

    subprocess.run([sys.executable, AVBTOOL, "add_hash_footer", "--image", a.out,
                    "--partition_name", "boot", "--partition_size", str(PART_SIZE),
                    "--key", TESTKEY, "--algorithm", "SHA256_RSA4096",
                    "--rollback_index", rb, "--salt", salt] + props, check=True)

    # Verify AVB hash chain
    sys.path.insert(0, os.path.dirname(TOOLS))
    from make_vbmeta import verify_chain_image
    pk = a.out + ".pub"
    subprocess.run([sys.executable, AVBTOOL, "extract_public_key", "--key", TESTKEY,
                    "--output", pk], check=True)
    try:
        verify_chain_image(a.out, open(pk, "rb").read(), "boot")
    finally:
        if os.path.exists(pk):
            os.remove(pk)

    final_bytes = open(a.out, "rb").read()
    assert len(final_bytes) == PART_SIZE
    sha = hashlib.sha256(final_bytes).hexdigest()
    open(a.out + ".sha256", "w").write(f"{sha}  {os.path.basename(a.out)}\n")
    print(f"OK: {a.out}")
    print(f"    u-boot.bin : {len(uboot)} bytes (ARM64 image_size={img_sz:#x})")
    print(f"    boot.img   : {len(final_bytes)} bytes (v4, AVB SHA256_RSA4096 verified)")
    print(f"    sha256     : {sha}")


if __name__ == "__main__":
    main()
