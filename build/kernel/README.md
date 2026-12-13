# TB710FU Kernel Overlay, DTS & Slim Config (7.2.6-tb710fu)

Latest board device trees, slim kernel configuration (`7.2.6-tb710fu #10`, 2026-11-27/29), and driver sources for Arch Linux ARM on Lenovo Xiaoxin Pad Pro GT (`TB710FU` / SM8650).

## Layout

| Path | Description |
| --- | --- |
| `dts/sm8650-lenovo-tb710fu.dts` | Base board DTS (includes RTC SDAM offset, cameras, panel, audio, Wi-Fi, UFS) |
| `dts/sm8650-lenovo-tb710fu-camera.dtsi` | Rear (`gc13a2` + `gt9772b` AF + `gc02m1`) and front (`ov13b10`) camera sensors |
| `dts/sm8650-lenovo-tb710fu-pogo-pen.dtsi` | Original 3-pin Pogo keyboard (`serial@a9c000`) + active pen integration |
| `dts/sm8650-lenovo-tb710fu-kshim.dts` | Top-level board DTS compiled into `/boot/sm8650-lenovo-tb710fu.dtb` (GPU 903 MHz OPP, cover hall wakeup, DP0, **2026-11-29 WCD939x dual-mic `swr2 1` fix**) |
| `config/tb710fu-slim.config` | Kernel slimming fragment (`Image` 43 MB → 23 MB, modules 101 MB → 14 MB ZSTD) |
| `config/config-7.2.6-tb710fu-slim` | Full `.config` snapshot from the verified `7.2.6-tb710fu #10` build |
| `overlay/` | In-tree drop-in driver sources (`drivers/...`, `sound/...`: camera sensors `gc13a2`/`gc02m1`/`gt9772b`/`ov13b10`, `mhi` wake speed, `wcd939x-usbss` / `dwc3-qcom` / `eusb2` / `ucsi` USB & charging fixes, `qcom-qmp-combo` & `dp_display` DP-cast suspend/resume, `msm_kms` / `panel-nt36532`, `wcd939x-sdw`, `i2c-qcom-cci`, `qcom_battmgr`) |

## Out-of-Tree Modules

- **Pogo keyboard & NT36532 active pen / gesture wake**: [`deploy/pogo-pen/kernel/`](../../deploy/pogo-pen/README.md)
- **Rear camera flash / torch DT overlay module**: [`deploy/torch/kernel/`](../../deploy/torch/) (`tb_flash_overlay.c`, `tb-flash.dtso`)
- **VA-API iris patches (v1.2+)**: [`build/patches/000[1-6]-*.patch`](../patches/)

## Applying Over a `linux-7.2.6` Tree

1. Apply the base SM8650 + TB710FU patch chain (`build/patches/000[1-6]-*.patch`).
2. Copy `dts/*.dts*` into `arch/arm64/boot/dts/qcom/` and `overlay/.` into the kernel root.
3. Copy `config/config-7.2.6-tb710fu-slim` to `.config` (or merge `config/tb710fu-slim.config`), and build with `ARCH=arm64 LLVM=1 CROSS_COMPILE=aarch64-linux-gnu- LOCALVERSION=`.
