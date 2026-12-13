#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
UBOOT="${UBOOT_SRC:-$ROOT/src/u-boot}"

cd "$UBOOT"
make -j"$(nproc)" \
  ARCH=arm \
  CROSS_COMPILE=aarch64-linux-gnu- \
  CC=clang \
  HOSTCC=gcc \
  LD="ld.lld --no-check-sections" \
  AR=llvm-ar \
  NM=llvm-nm \
  OBJCOPY=llvm-objcopy \
  OBJDUMP=llvm-objdump \
  STRIP=llvm-strip \
  KCFLAGS="-fintegrated-as -Wno-deprecated-non-prototype -fno-stack-protector -mstrict-align -mbranch-protection=none" \
  KAFLAGS="-fintegrated-as" \
  u-boot.bin u-boot-nodtb.bin u-boot.dtb

if [ -n "${BASE_BOOT_IMG:-}" ]; then
  python3 "$ROOT/scripts/pack_uboot_bootimg.py" \
    --base "$BASE_BOOT_IMG" \
    --uboot "$UBOOT/u-boot.bin" \
    --out "${OUT_BOOT_IMG:-$ROOT/out/boot_uefi_uboot.img}"
else
  echo "Built $UBOOT/u-boot.bin (set BASE_BOOT_IMG=/path/to/stock_boot_a.img to pack boot_a)"
fi
