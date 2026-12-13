# Device-side modules (`deploy/`)

Modular fixes, GNOME 51 extensions, daemons, and kernel driver sources for Arch Linux ARM on TB710FU.
Individual modules are deployed over SSH or packaged for the on-device OTA updater (`deploy/system-updater/` → `deinthoedoka/tb710fu-update`).

> Prebuilt binaries (`.ko`, `.so`, ELF executables, `.onnx` models, `.dtb`) are excluded from Git.
> Build them on the tablet/cross-host from the included sources/patches or pull prebuilt packages from the OTA repo.

## Core hardware & kernel modules

| directory | what it provides |
| --- | --- |
| `pogo-pen/` | Original 3-pin Pogo keyboard (`lenovo_keyboard.ko`) + NT36532 active pen driver, patches & merged DTS |
| `mic/` | Built-in dual-microphone bring-up (`wcd939x` `swr2 1` DTS patch, `tb-mic-route`, PipeWire `52-tb710fu-mic.conf`) |
| `gyro/` | On-demand D-Bus gyroscope bridge (`org.tb710fu.Gyroscope` over `libssc`, 15 s idle exit) |
| `camera/`, `cam-cci/`, `cam-libcamera/` | Camera AF helper (`tb-camera-af`/`tb-snapshot-af`), libcamera soft-AGC patch, CCI rebind & crash recovery |
| `torch/` | Rear LED flashlight daemon (`org.tb710fu.Torch1`), GNOME Quick Settings toggle, and `tb_flash_overlay` kernel module/DTBO |
| `dp-cast/` | USB-C DP external display casting/mirror daemon, GNOME Quick Settings toggle, DING patch & DP suspend/resume kernel patches |
| `dexhid/` | Virtual touchpad/keyboard configs, TB710FU device layout & GNOME fullscreen patches for external displays |
| `mtp/`, `usb-toggle/` | USB3 SuperSpeed MTP-only `umtprd v1.10.2` patches (MS OS 1.0 + FFS EP0), lock-screen auto-lock & GNOME USB mode toggle |
| `cover/`, `cover-suspend/`, `power-key/`, `gesture-wake/` | Flip-cover hall suspend/wake, power-key lock/wake stack, double-tap wake/sleep daemon + GNOME Settings page |
| `als/`, `als-toggle/` | Ambient-light auto-brightness (GNOME + GDM sync) and Quick Settings toggle (`tb-als-toggle@tb710fu`) |
| `face-unlock/` | Front-camera GNOME lock-screen face unlock, `pam_tb_face` PAM auth, GNOME Settings page & socket on-demand memory tuning |
| `audio/`, `audio-race-fix/` | ADSP audio init race fix (`tb-audio-init`, `tb-adsp-audio-check.service`) & stress tool |
| `vaapi/`, `r25-kernel/`, `q6v5-handover/`, `phantomkey-wake/` | VA-API video decode/encode (`qcom-va-driver`), iris IOVA v2, q6v5 warm-reset handover & phantom-key wake fixes |
| `charging/`, `bt-state/`, `gamut/`, `sensors/`, `system/` | USB-C/PD charging diagnostics, BT state persistence, Display P3 ICC gamut switcher, `hexagonrpcd`, UFS PM & udev/modprobe rules |

## Performance, boot & stability

| directory | what it provides |
| --- | --- |
| `power-tuning/`, `input-boost/`, `power/`, `sched/` | Latest `tb-gpu-boost` + `tb-powerprofiles`, UFS I/O scheduler, zram/VM/gamemode tuning & 1+4+1 CPU scheduling |
| `initramfs-init/`, `boot-speed/`, `session-speed/` | `userdata`-only initramfs repacker and boot/session latency optimizations |
| `resume-speed/`, `backlight-dpms/`, `sleep-sentinel/` | Fast s2idle resume (`tb-wifi-suspend`/`resume`, `tb-ufs-recover`), wake backlight DPMS & suspend diagnostics |
| `display-heal/`, `libgvc-patch/`, `mutter-touch-fix/`, `shell-watch/` | Boot black-screen self-heal, deterministic `libgvc` null-deref & `mutter` touch SIGSEGV fixes, crash forensics |
| `rotate-threshold/`, `rotation/`, `gdm-monitors-sync/` | `iio-sensor-proxy` rotation threshold/debounce patch, rotation animation extension & GDM monitor layout sync |
| `panel-144hz/`, `dpu-highrefresh/`, `refresh-mode/` | High-refresh investigation patches (panel defaults to 120 Hz) & refresh-mode utilities |

## GNOME 51 desktop, input & system tools

| directory | what it provides |
| --- | --- |
| `system-updater/` | Native GNOME Settings → System Updates (`tb-updaterd`, `tb-updater-ctl`, `flash-bootimg`, `publish/tb-publish`) |
| `ubuntu-desktop/`, `add-to-desktop/`, `ding-touch-menu/`, `app-grid/` | Ubuntu-style left Dash-to-Dock + DING desktop icons, long-press context menu, "Add to Desktop" & 72 px app grid |
| `touch-gestures/`, `edge-guard/`, `volume/`, `tray/`, `hw-info/` | Full-screen touch gestures, edge palm rejection + Settings UI, vertical right-side volume OSD, AppIndicator tray & GNOME About hardware info |
| `osk-toolbar/`, `osk-candidates/`, `osk-rime/`, `wowtype/` | OSK editing toolbar, IBus candidate bar, Rime / 9-key T9 OSK extension & fcitx5/IBus coexistence |
| `goverlay-layers/`, `wps-cef-libm/`, `steam/` | aarch64 `vkBasalt`/`vkSumi` recipes, WPS CEF glibc libm fix & Steam desktop integration |
| `diagnostics/`, `slot/`, `test-rig/` | Device diagnostic scripts, A/B slot helpers & test harness |
| `plasma/`, `monitor/`, `droidloom/`, `android-launch/`, `android-windows/`, `apk-installer/`, `r26-compositor/` | Historical v1.x KDE Plasma / Denial / Droidloom modules (retained for reference) |

## Notes

- All scripts are designed to be idempotent and avoid touching Android partitions (`super`, `persist`, `modemst*`, etc.).
- `deploy_all.sh` covers the core v1.x baseline over SSH (`TB_SSH_KEY` defaults to `~/.ssh/id_ed25519`); newer GNOME 51 modules each include their own `install.sh` / `README.md` or OTA packaging metadata.
