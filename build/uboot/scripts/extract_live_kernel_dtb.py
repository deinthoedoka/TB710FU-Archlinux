#!/usr/bin/env python3
"""Extract the currently running Arch Linux Image and DTB from the live kShim
boot_a image so systemd-boot can boot the exact same kernel + DTB natively.
"""
import argparse, gzip, hashlib, os, struct

PAGE = 4096


def entries_of(man):
    count = struct.unpack_from("<I", man, 8)[0]
    ents, pos = [], 60
    for _ in range(count):
        (off, size, typ, flags, load, ent, dtb, align, cmax, nlen) = \
            struct.unpack_from("<QQIIQIIIQI", man, pos)
        name = man[pos + 56:pos + 56 + nlen].decode("latin1")
        ents.append(dict(name=name, off=off, size=size, typ=typ, flags=flags))
        pos += 56 + ((nlen + 3) // 4) * 4
    return ents


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base", required=True)
    ap.add_argument("--outdir", default="out/boot-files")
    a = ap.parse_args()

    img = open(a.base, "rb").read()
    ks = struct.unpack_from("<I", img, 8)[0]
    blob = img[PAGE:PAGE + ks]
    man_off = struct.unpack_from("<Q", blob, 0x20)[0]
    man_size = struct.unpack_from("<Q", blob, 0x28)[0]
    man = blob[man_off:man_off + man_size]
    ents = {e["name"]: e for e in entries_of(man)}
    print("Manifest entries:", list(ents.keys()))

    os.makedirs(a.outdir, exist_ok=True)
    for key, out_name in [("Arch", "Image"), ("Arch Kernel", "Image"), ("Arch Image", "Image"), ("Arch DTB", "sm8650-lenovo-tb710fu.dtb")]:
        if key not in ents:
            continue
        e = ents[key]
        data = blob[e["off"]:e["off"] + e["size"]]
        if out_name == "Image" and data[:2] == b"\x1f\x8b":
            print(f"Decompressing gzipped {key} ({len(data)} bytes)...")
            data = gzip.decompress(data)
        dst = os.path.join(a.outdir, out_name)
        open(dst, "wb").write(data)
        sha = hashlib.sha256(data).hexdigest()
        extra = ""
        if out_name == "Image":
            extra = f" magic@0x38={data[0x38:0x3c]!r} pe={data[:2]!r}"
        elif out_name.endswith(".dtb"):
            extra = f" fdt_magic={data[:4].hex()}"
        print(f"Wrote {dst} ({len(data)} bytes, sha256={sha[:16]}...){extra}")

    # Generate systemd-boot configs
    os.makedirs(os.path.join(a.outdir, "loader", "entries"), exist_ok=True)
    with open(os.path.join(a.outdir, "loader", "loader.conf"), "w") as f:
        f.write("default arch.conf\n")
        f.write("timeout 2\n")
        f.write("console-mode max\n")
        f.write("editor yes\n")

    with open(os.path.join(a.outdir, "loader", "entries", "arch.conf"), "w") as f:
        f.write("title      Arch Linux (TB710FU 7.2.6)\n")
        f.write("linux      /boot/Image\n")
        f.write("devicetree /boot/sm8650-lenovo-tb710fu.dtb\n")
        f.write("options    console=tty0 loglevel=7 clk_ignore_unused pd_ignore_unused regulator_ignore_unused rdinit=/init androidboot.slot_suffix=_a\n")

    print("Generated loader/loader.conf and loader/entries/arch.conf")


if __name__ == "__main__":
    main()
