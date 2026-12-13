<p align="right"><b>English</b> · <a href="README.zh-CN.md">简体中文</a></p>

# Arch Linux ARM for the Lenovo Xiaoxin Pad Pro GT (TB710FU)

Daily-driver **Arch Linux ARM + GNOME 51** port for the Lenovo Xiaoxin Pad Pro GT
(Snapdragon 8 Gen 3 / SM8650), booted natively via **ARM64 UEFI U-Boot → systemd-boot**
and installed via **pure Fastboot** (no kShimC, no NBD).

**Supported hardware**: TB710FU (Xiaoxin Pad Pro GT, SM8650, 128 GB / 256 GB / 512 GB)
with an unlocked bootloader only. Do not flash this on any other device.

> **v2.0 Architecture Update**: The active mainline moved from the historical
> KDE Plasma 6 + kShimC + NBD setup (v1.0–v1.4) to **GNOME 51 + native UEFI U-Boot +
> pure Fastboot + slim kernel 7.2.6-tb710fu**. Legacy `build/rom/`, `deploy/plasma/`,
> and `deploy/droidloom/` directories remain in-tree for reference with older tags.

---

## Hardware support status

| Subsystem | Status | Notes |
| --- | --- | --- |
| Built-in display 3200×2000 | ✅ | Dual DSI + DSC @ **120 Hz**, Display P3 ICC gamut switch, fast wake DPMS |
| Touch & active stylus | ✅ | NT36532 touch + Lenovo Tab Pen Plus (pressure/tilt/buttons) + double-tap wake/sleep |
| Original Pogo keyboard | ✅ | Native 3-pin `lenovo_keyboard.ko` + merged DTS (`deploy/pogo-pen/`) |
| GPU & Video VPU | ✅ | Adreno 750 (up to 903 MHz OPP, freedreno Vulkan/GL), iris v4l2m2m + VA-API decode/encode |
| External DP display | ✅ | USB-C DisplayPort Alt-Mode casting & mirror (`deploy/dp-cast/`) + virtual touchpad (`deploy/dexhid/`) |
| Speakers & microphones | ✅ | 4× AW882xx TDM speakers + **built-in dual microphones** (`wcd939x` `swr2 1` DAI fix, `deploy/mic/`) |
| Cameras & rear flash | ✅ | Rear (`gc13a2` + `gt9772b` AF + `gc02m1`) & front (`ov13b10`) via libcamera/PipeWire + LED torch (`deploy/torch/`) |
| Face unlock & PAM | ✅ | Front-camera GNOME lock-screen unlock & optional sudo/polkit PAM (`deploy/face-unlock/`) |
| Wi-Fi 7 & Bluetooth | ✅ | WCN7850 (`ath12k`, fast `mhi` resume) + BT state persistence (`deploy/bt-state/`) |
| USB3 MTP storage | ✅ | SuperSpeed MTP-only (`umtprd v1.10.2` + MS OS 1.0 + lock-screen auto-lock + Quick Settings toggle) |
| Sensors & gyroscope | ✅ | ADSP ambient light + accelerometer (tuned rotation threshold) + on-demand **gyroscope** D-Bus bridge (`deploy/gyro/`) |
| Flip-cover hall sensor | ✅ | GPIO66 wakeup: close → lock + suspend, open → wake (`deploy/cover-suspend/`) |
| Charging, RTC & suspend | ✅ | PMIC `current_inverted=1`, USB-C/eUSB2/UCSI fixes, **RTC SDAM offset** (persists across cold boot), fast s2idle resume |
| OTA system updates | ✅ | Native GNOME Settings → System Updates backed by `deinthoedoka/tb710fu-update` pacman repo (`deploy/system-updater/`) |
| Fingerprint | ❌ | No Linux driver |
| 144 Hz panel mode | ⚠️ | Panel defaults to 120 Hz; 144 Hz research kept in `deploy/panel-144hz/` & `deploy/dpu-highrefresh/` |
| Cellular / GPS | ❌ | Wi-Fi tablet, no modem |

---

## Highlights (v2.0)

### Boot & slim kernel (`build/uboot/`, `build/kernel/`, `build/rom-fastboot/`)

- **Native UEFI U-Boot**: `boot_a` (~1.5 MiB AVB-signed `u-boot.bin`) scans UFS for
  `userdata` (ext4) and chainloads `/EFI/BOOT/BOOTAA64.EFI` (`systemd-boot`) →
  `/loader/entries/arch.conf` → `/boot/Image` + `/boot/sm8650-lenovo-tb710fu.dtb`.
  Hold **Volume Down** at boot for the U-Boot maintenance menu (USB ACM console, Fastboot, EDL 9008).
- **Slim kernel (`7.2.6-tb710fu #10`)**: `Image` reduced from 43 MB → 23 MB and modules from
  101 MB → 14 MB (ZSTD); embedded `initramfs` probes `userdata` directly (~0.43 s kernel stage).
- **Latest DTS & kernel fixes**: RTC SDAM offset, rear/front cameras + `tb_flash_overlay`,
  Pogo keyboard + active pen, GPU 903 MHz OPP, DP-cast PHY/resume patches, `mhi` fast wake,
  USB-C/eUSB2/UCSI/WCD939x charging & glitch fixes, and dual-microphone `swr2 1` DAI routing.
- **Pure Fastboot flashing**: Windows (`.bat`/PowerShell) and Linux (`flash.sh`) scripts write
  only `misc`, `boot_a`, and `userdata` (`super` and all critical partitions stay untouched).

### GNOME 51 tablet experience (`deploy/`)

- **Desktop & navigation**: Left-dock + desktop icons (`ubuntu-desktop`, `add-to-desktop`,
  `ding-touch-menu`, `app-grid`), Android-style full-screen touch gestures (`touch-gestures`),
  edge palm rejection (`edge-guard`), top-bar AppIndicator tray (`tray`), native volume key
  direction + vertical right-side OSD (`volume`), and GNOME About hardware info (`hw-info`).
- **Quick Settings & GNOME Settings integrations**:
  - Quick Settings toggles: Auto-Brightness (`als-toggle`), USB Mode MTP/Charge (`usb-toggle`),
    Rear Flashlight Torch (`torch`), and DP Cast (`dp-cast`).
  - Native GNOME Settings sub-pages: System Updater (`system-updater`), Face Unlock & PAM
    (`face-unlock`), Edge Guard (`edge-guard`), and Double-Tap Wake/Sleep (`gesture-wake`).
- **On-screen keyboard & input**: OSK edit toolbar (`osk-toolbar`), IBus candidate bar
  (`osk-candidates`), Rime / 9-key T9 OSK (`osk-rime`), and fcitx5/IBus coexistence (`wowtype`).
- **Performance, memory & stability**: On-demand socket/D-Bus activation for `tb-updaterd`,
  `tb-face-daemon`, `tb-torch`, `tb-gyro`, and DP-hotplug `tb-dp-mirror`/`dexhid`; CPU/GPU
  touch boost & three power profiles (`power-tuning`, `sched`); boot/session/resume speedups
  (`boot-speed`, `session-speed`, `resume-speed`, `backlight-dpms`, `initramfs-init`);
  `libgvc` null-deref & `mutter` touch crash fixes (`libgvc-patch`, `mutter-touch-fix`, `display-heal`).

---

## Repository layout

```text
build/
  uboot/          Native ARM64 UEFI U-Boot patch, board DTS/env, fragment, and AVB packer
  kernel/         Latest 2026-11-29 board DTS/dtsi, slim kernel config, and driver overlay
  patches/        Base SM8650/TB710FU & VA-API iris kernel patches (0001–0006)
  rom-fastboot/   Pure Fastboot ROM builder, OOBE cleaner, verifier, and Windows/Linux flash scripts
  rootfs/         Base rootfs payload (audio, Wi-Fi, USB3 MTP + tb-usb-mgr, GNOME toggles)
  initramfs/      Minimal userdata-only initramfs script
  rom/            Legacy kShimC + NBD ROM tooling (historical, v1.x)
deploy/           Modular device-side fixes, GNOME 51 extensions, daemons, and kernel modules
apps/             Optional desktop & application notes (Steam / FEX / QQ / WeChat)
packages/         Historical reference pacman list (v1.x)
docs/             Install, hardware, features, known issues, troubleshooting (v1.x baseline)
release/          Firmware injection and image packing scripts
third_party/      hexagonrpc sources and sensor config
```

See [deploy/README.md](deploy/README.md) for the full catalog of device-side modules,
[build/uboot/README.md](build/uboot/README.md) for U-Boot builds, and
[build/kernel/README.md](build/kernel/README.md) for the slim kernel & DTS overlay.

---

## Quick start

1. **Prerequisites**: Unlocked TB710FU bootloader and a full EDL backup kept safely offline.
2. **Build U-Boot (`boot_a`)**: Follow [build/uboot/README.md](build/uboot/README.md) using your
   own stock `boot_a.img` as the AVB header template.
3. **Build slim kernel & DTB**: Follow [build/kernel/README.md](build/kernel/README.md) to build
   `/boot/Image`, modules, and `/boot/sm8650-lenovo-tb710fu.dtb`.
4. **Flash via Fastboot**: Use `build/rom-fastboot/linux/flash.sh` (Linux) or
   `build/rom-fastboot/windows/flash.bat` (Windows) — see
   [build/rom-fastboot/windows/README.zh-CN.md](build/rom-fastboot/windows/README.zh-CN.md).
5. **Apply modular updates**: Deploy individual modules from `deploy/` over SSH, or receive
   incremental device updates directly in **Settings → System → System Updates**
   (`deinthoedoka/tb710fu-update`).

---

## What is NOT in this repository

To keep this repository clean and publishable, the following are excluded:

- SSH private keys, Wi-Fi passwords, GitHub/account tokens, and personal user data
- Device serials, `socinfo/`, EDL full-partition backups, and `super.img`
- Vendor firmware blobs and sensor registries (extract from your own device via `build/collect_firmware.sh`)
- Large prebuilt binaries, ROM `.img`/`.7z` images, compiled `.ko`/`.so`/ELF artifacts, ONNX models
  (see `deploy/face-unlock/README.md`), and large Rime dictionaries
- Proprietary app binaries (Steam / QQ / WeChat / WPS) and retired experimental folders

---

## Credits & License

See [CREDITS.md](CREDITS.md) for upstream projects and acknowledgments. Scripts and docs are
MIT-licensed ([LICENSE](LICENSE)); kernel and U-Boot patches/sources follow GPL-2.0; upstream
components retain their original licenses.

## Disclaimer

Flashing is risky and comes with no warranty. **Never** erase or overwrite `persist`,
`modemst*`, `fsg`, `fsc`, `devinfo`, `frp`, `keystore`, `ssd`, `secdata`, `uefivarstore`,
`cdt`, `ddr`, or restore an old raw Android `userdata` image (QTEE anti-rollback will
permanently break the Android PIN).
