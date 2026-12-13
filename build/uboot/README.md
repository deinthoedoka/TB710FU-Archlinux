# Native UEFI U-Boot for TB710FU (Arch Linux)

Replaces the legacy kShimC + DualBootKernelPatcher container with native ARM64 UEFI **U-Boot** in `boot_a`:

```text
boot_a (U-Boot, AVB SHA256_RSA4096 signed, ~1.5 MiB payload)
  └─ scsi scan → locate GPT partition "userdata" (ext4)
       └─ ext4load /EFI/BOOT/BOOTAA64.EFI (systemd-boot)
            └─ /loader/entries/arch.conf
                 ├─ linux      /boot/Image
                 └─ devicetree /boot/sm8650-lenovo-tb710fu.dtb
```

Hold **Volume Down** during boot to enter the U-Boot maintenance menu (USB ACM console, Fastboot, EDL 9008, shell, reset, poweroff).

## Layout

| Path | Description |
| --- | --- |
| `configs/tb710fu.fragment` | Kconfig fragment on top of `qcom_defconfig` |
| `patches/0001-tb710fu-arch-uefi-uboot.patch` | Board/driver/EFI read-only ext4 patch against U-Boot `v2026.10` (`55084065`) |
| `overlay/` | Board DTS/dtsi, `board/qualcomm/tb710fu.env` (single-OS Arch), `edl.c`, `phy-pm8550b-eusb2.c` |
| `scripts/build.sh` | Builds `u-boot.bin` with clang/lld and optionally packs `boot_a` |
| `scripts/pack_uboot_bootimg.py` | Packs `u-boot.bin` into an AVB v4 `boot_a.img` using `build/tools/avbtool.py` |
| `scripts/extract_live_kernel_dtb.py` | Migration helper to extract `/boot/Image`, DTB, and `loader/entries/arch.conf` |
| `pkg/uefi-setup` | Tablet-side setup helper for `systemd-boot` and `/loader/entries/arch.conf` |

## Build

```bash
git clone --depth 1 --branch v2026.10 https://source.denx.de/u-boot/u-boot.git src/u-boot
git -C src/u-boot apply ../../patches/0001-tb710fu-arch-uefi-uboot.patch
cp -a overlay/. src/u-boot/
make -C src/u-boot ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- qcom_defconfig
./src/u-boot/scripts/kconfig/merge_config.sh -m -O src/u-boot src/u-boot/.config configs/tb710fu.fragment
make -C src/u-boot ARCH=arm CROSS_COMPILE=aarch64-linux-gnu- olddefconfig
BASE_BOOT_IMG=/path/to/stock_boot_a.img ./scripts/build.sh
```
