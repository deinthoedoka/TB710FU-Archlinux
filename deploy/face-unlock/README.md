# face-unlock — Front-Camera Face Unlock, PAM Auth & Memory Tuning

GNOME 51 lock-screen face unlock and optional `sudo` / `polkit` PAM authentication using the TB710FU front camera (`ov13b10` via `libcamera` / PipeWire) and OpenCV YuNet + SFace ONNX models.

## Layout

| Path | Description |
| --- | --- |
| `tb-face-daemon` | Latest memory-optimized face recognition daemon (2026-11-25, socket on-demand activation, 45 s idle exit) |
| `tb-face-daemon.service` | systemd user unit |
| `tb-settings-face.c` | GNOME Control Center native settings page (independent lock-screen & PAM toggles, enrollment & test UI) |
| `extension/` | GNOME Shell 51 lock-screen extension |
| `pam/` | `pam_tb_face.c`, `Makefile`, `polkit-1.pam`, `tb-face-pam` helper & tmpfiles config |
| `mem/` | Memory optimization drop-in (`10-mem.conf`), patch, report, rollback script, and regression tests |

## Models (Not Checked Into Git)

Download the two OpenCV Zoo ONNX models and place them under `models/` (or `/usr/share/tb-face-unlock/models/`):

- `face_detection_yunet_2023mar.onnx` (~228 KiB)
- `face_recognition_sface_2021dec.onnx` (~37 MiB)

Source: [opencv/opencv_zoo](https://github.com/opencv/opencv_zoo) (`models/face_detection_yunet` and `models/face_recognition_sface`).
