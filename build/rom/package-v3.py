#!/usr/bin/env python3
"""package-v3.py - assemble the TB710FU Arch ROM v3 kits (Windows + Linux).

Shared kit layout:
  README.zh-CN.md  CREDITS.md  checksums.txt
  docs/            drivers/README.md  rollback/README.md
  images/rootfs/arch-nbd.img.zst
  images/single/boot_install_single.img
  images/dual/boot_install_dual.img

Windows kit additionally:
  scripts/   lib-tb710fu.ps1 check_env.ps1 flash_single.ps1 flash_dual.ps1
             verify.ps1 + the .cmd launchers
  tools/     fastboot.exe, AdbWinApi.dll, AdbWinUsbApi.dll, zstd.exe,
             nbdserver.exe, LICENSE-zstd.txt, NOTICE-platform-tools.txt

Linux kit additionally:
  flash.sh
  tools/nbd_server.py

Every archive gets checksums.txt (relative paths, sha256sum format) generated
from the files actually staged into that kit, plus <archive>.sha256.
Big payload files are ZIP_STORED / tar.zst -3 compressed (already-zstd), so
packaging is I/O bound.

Usage:
  package-v3.py --name tb710fu-arch-rom-v3.0 --out out-rom \
      --pkg build/rom/pkg --scripts build/rom/windows --wintools build/rom/windows/tools \
      --bootsingle out-rom/v3-boot/boot_install_single.img \
      --bootdual out-rom/v3-boot/boot_install_dual.img \
      --rootfs out-rom/v3-build/arch-nbd.img.zst \
      --flashsh build/rom/flash.sh --nbdpy out-rom/tb710fu-arch-rom-v2.0/tools/nbd_server.py \
      --credits out-rom/tb710fu-arch-rom-v2.0/CREDITS.md
"""
import argparse
import hashlib
import os
import shutil
import stat
import subprocess
import sys
import time
import zipfile

BIG_FILE = 32 * 1024 * 1024
CHUNK = 8 * 1024 * 1024
# Not hashed: the manifest itself; the README may be annotated by users.
SKIP_HASH = {"checksums.txt", "README.zh-CN.md"}

SCRIPT_FILES = [
    "lib-tb710fu.ps1", "check_env.ps1", "flash_single.ps1", "flash_dual.ps1",
    "verify.ps1", "check_env.cmd", "flash_single.cmd", "flash_dual.cmd", "verify.cmd",
]
WIN_TOOL_FILES = [
    "fastboot.exe", "AdbWinApi.dll", "AdbWinUsbApi.dll", "zstd.exe", "nbdserver.exe",
    "LICENSE-zstd.txt", "NOTICE-platform-tools.txt",
]


def log(msg):
    print(msg, flush=True)


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as fh:
        for block in iter(lambda: fh.read(CHUNK), b""):
            h.update(block)
    return h.hexdigest()


def stage_file(src, dest_root, rel, must=True):
    if not os.path.exists(src):
        if must:
            sys.exit(f"error: missing asset {src} (for {rel})")
        return None
    target = os.path.join(dest_root, rel)
    os.makedirs(os.path.dirname(target), exist_ok=True)
    if os.path.getsize(src) >= BIG_FILE:
        try:
            os.link(src, target)
        except OSError:
            shutil.copy2(src, target)
    else:
        shutil.copy2(src, target)
    return rel


def write_checksums(root):
    lines = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames.sort()
        for name in sorted(filenames):
            full = os.path.join(dirpath, name)
            rel = os.path.relpath(full, root).replace(os.sep, "/")
            if rel in SKIP_HASH:
                continue
            lines.append((rel, sha256_file(full)))
    lines.sort()
    with open(os.path.join(root, "checksums.txt"), "w", encoding="utf-8") as fh:
        for rel, digest in lines:
            fh.write(f"{digest}  {rel}\n")
    return lines


def build_zip(root, out_path):
    root = os.path.abspath(root)
    base = os.path.dirname(root)
    with zipfile.ZipFile(out_path, "w", zipfile.ZIP_DEFLATED, allowZip64=True) as zf:
        for dirpath, dirnames, filenames in os.walk(root):
            dirnames.sort()
            for name in sorted(filenames):
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, base).replace(os.sep, "/")
                st = os.stat(full)
                zi = zipfile.ZipInfo(rel, time.localtime(st.st_mtime)[:6])
                zi.create_system = 3
                zi.external_attr = (stat.S_IMODE(st.st_mode) | stat.S_IFREG) << 16
                zi.file_size = st.st_size
                zi.compress_type = zipfile.ZIP_STORED if st.st_size >= BIG_FILE else zipfile.ZIP_DEFLATED
                with open(full, "rb") as src, zf.open(zi, "w") as dst:
                    shutil.copyfileobj(src, dst, CHUNK)
                log(f"  + {rel} ({st.st_size / 1024 / 1024:.1f} MiB)")


def build_tar_zst(root, out_path):
    name = os.path.basename(root)
    cmd = (
        f"tar -C {shlex_quote(os.path.dirname(root))} --numeric-owner -cf - {shlex_quote(name)}"
        f" | zstd -T0 -3 -q -f -o {shlex_quote(out_path)}"
    )
    subprocess.run(["bash", "-c", cmd], check=True)
    log(f"  + {out_path}")


def shlex_quote(s):
    import shlex
    return shlex.quote(s)


def stage_common(src_root, pkg, args):
    """Files present in BOTH kits."""
    staged = []
    staged.append(stage_file(os.path.join(args.pkg, "README.zh-CN.md"), pkg, "README.zh-CN.md"))
    staged.append(stage_file(args.credits, pkg, "CREDITS.md"))
    # docs/ + drivers/ + rollback/ directories come from --pkg
    for sub in ("docs", "drivers", "rollback"):
        top = os.path.join(args.pkg, sub)
        if not os.path.isdir(top):
            sys.exit(f"error: missing {top}")
        for dirpath, _, filenames in os.walk(top):
            for name in filenames:
                full = os.path.join(dirpath, name)
                rel = os.path.relpath(full, args.pkg).replace(os.sep, "/")
                staged.append(stage_file(full, pkg, rel))
    staged.append(stage_file(args.rootfs, pkg, "images/rootfs/arch-nbd.img.zst"))
    staged.append(stage_file(args.bootsingle, pkg, "images/single/boot_install_single.img"))
    staged.append(stage_file(args.bootdual, pkg, "images/dual/boot_install_dual.img"))
    return [s for s in staged if s]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--name", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--pkg", required=True, help="pkg template dir (README, docs, drivers, rollback)")
    ap.add_argument("--scripts", required=True, help="dir with the Windows scripts")
    ap.add_argument("--wintools", required=True, help="dir with the Windows binaries")
    ap.add_argument("--bootsingle", required=True)
    ap.add_argument("--bootdual", required=True)
    ap.add_argument("--rootfs", required=True)
    ap.add_argument("--flashsh", required=True)
    ap.add_argument("--nbdpy", required=True)
    ap.add_argument("--credits", required=True)
    ap.add_argument("--work", help="staging dir (default: <out>/.stage-v3)")
    ap.add_argument("--only", choices=("windows", "linux"))
    args = ap.parse_args()

    out = os.path.abspath(args.out)
    work = os.path.abspath(args.work or os.path.join(out, ".stage-v3"))
    os.makedirs(out, exist_ok=True)

    variants = ["windows", "linux"]
    if args.only:
        variants = [args.only]

    for variant in variants:
        pkg = os.path.join(work, f"{args.name}-{variant}")
        log(f"== {args.name}-{variant}")
        shutil.rmtree(pkg, ignore_errors=True)

        staged = stage_common(work, pkg, args)
        if variant == "windows":
            for name in SCRIPT_FILES:
                staged.append(stage_file(os.path.join(args.scripts, name), pkg, f"scripts/{name}"))
            for name in WIN_TOOL_FILES:
                staged.append(stage_file(os.path.join(args.wintools, name), pkg, f"tools/{name}"))
        else:
            staged.append(stage_file(args.flashsh, pkg, "flash.sh"))
            os.chmod(os.path.join(pkg, "flash.sh"), 0o755)
            staged.append(stage_file(args.nbdpy, pkg, "tools/nbd_server.py"))

        manifest = write_checksums(pkg)
        log(f"  checksums.txt: {len(manifest)} entries")

        if variant == "windows":
            archive = os.path.join(out, f"{args.name}-windows.zip")
            if os.path.exists(archive):
                os.unlink(archive)
            build_zip(pkg, archive)
        else:
            archive = os.path.join(out, f"{args.name}-linux.tar.zst")
            if os.path.exists(archive):
                os.unlink(archive)
            build_tar_zst(pkg, archive)

        digest = sha256_file(archive)
        with open(archive + ".sha256", "w", encoding="utf-8") as fh:
            fh.write(f"{digest}  {os.path.basename(archive)}\n")
        log(f"  -> {archive} ({os.path.getsize(archive) / 1024 / 1024 / 1024:.2f} GiB)")
        log(f"  sha256 {digest}")
        shutil.rmtree(pkg, ignore_errors=True)

    try:
        os.rmdir(work)
    except OSError:
        pass


if __name__ == "__main__":
    main()
