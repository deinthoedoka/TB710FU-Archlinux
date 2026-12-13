# 致谢与许可

这个移植建立在众多开源项目与社区贡献者的工作之上。仓库里仅保留本项目的脚本、配置、扩展、守护进程与自有补丁/驱动；上游代码与大体积模型/固件按各自文档获取并遵循原许可。

## 上游项目与参考

| 项目 | 用途 | 许可 |
| --- | --- | --- |
| [lich-wang/tb710fu-hyperos-steamos](https://github.com/lich-wang/tb710fu-hyperos-steamos) | TB710FU 板级支持、内核补丁基线 | 见仓库 |
| [mydanyi/armadaos-freedom](https://github.com/mydanyi/armadaos-freedom) | SM8650 内核补丁基线 | 见仓库 |
| [MeteoricmeteorLL/tb710fu-linux](https://github.com/MeteoricmeteorLL/tb710fu-linux) | DTS、面板/触摸/音频/Wi-Fi 与 ALSA 拓扑 | 见仓库 |
| [fakerUZI/tb710fu-repair-catalog](https://github.com/fakerUZI/tb710fu-repair-catalog) | 原装 Pogo 键盘驱动基线、双麦克风 `swr2 1` DAI 根因与路由参考 | 见仓库 |
| [U-Boot](https://source.denx.de/u-boot/u-boot) (`v2026.10`) | 原生 ARM64 UEFI 引导（取代历史 kShimC） | GPL-2.0+ |
| [Arch Linux ARM](https://archlinuxarm.org/) | 基础发行版与 `systemd-boot` / `pacman` | 各包许可 |
| [GNOME](https://www.gnome.org/) & [Dash to Dock](https://github.com/micheleg/dash-to-dock) & [DING](https://gitlab.com/rastersoft/desktop-icons-ng) | 现行桌面环境（GNOME 51）与左侧 Dock / 桌面图标扩展 | GPL/LGPL |
| [Viveris/uMTP-Responder](https://github.com/viveris/uMTP-Responder) | USB3 FunctionFS MTP 守护进程（`umtprd v1.10.2`） | GPL-3.0 |
| [DexHid](https://github.com/dexhid/dexhid) | 外接屏虚拟触控板/键鼠模式 | 见仓库 |
| [linux-msm/hexagonrpc](https://github.com/linux-msm/hexagonrpc) & `libssc` | ADSP 传感器 FastRPC 守护与陀螺仪桥接依赖 | GPL-3.0 / LGPL |
| [OpenCV Zoo](https://github.com/opencv/opencv_zoo) | YuNet / SFace 人脸检测与识别 ONNX 模型（需自行下载） | MIT / Apache-2.0 |
| [ibus-rime](https://github.com/rime/ibus-rime) & `ibus-osk-optimization` | Rime 输入法与屏幕键盘候选栏/九宫格扩展基线 | GPL-3.0 / BSD |
| AOSP `avbtool` / `mkbootimg` & `testkey_rsa4096.pem` | `boot_a` AVB 签名与打包（公开 AOSP 测试密钥） | Apache-2.0 |
| [sunflower2333/kShimC](https://github.com/sunflower2333/kShimC)、[DualBootKernelPatcher](https://github.com/Project-Aloha/DualBootKernelPatcher)、[KDE Plasma](https://kde.org/plasma-desktop/) | v1.x 历史双系统与早期桌面方案（已由 U-Boot + GNOME 51 取代） | GPL/LGPL |

## 固件

`qcom/`、`ath12k/`、`novatek/`、`awinic/` 下的固件不在仓库里，也不能从别人机器复制：
用 `build/collect_firmware.sh` 从你自己设备的 `super.img` 备份提取（vendor 分区的
`firmware/`，加上 super 之外的 modem 分区镜像的 `image/`；ADSP/CDSP 的 `.mbn` 由设备
自带的 `mdt+bXX` 原位拼装）。`Lenovo-TB710FU-tplg.bin` 是唯一例外——它不存在于任何原厂
分区，主线 ALSA 拓扑来自 [MeteoricmeteorLL/tb710fu-linux](https://github.com/MeteoricmeteorLL/tb710fu-linux)，
脚本通过 `TPLG_SRC=` 注入并就地打 `I2S_SINK→TDM_SINK` 补丁。
GPU 的 `sqe/aqe/gmu`、Wi-Fi 的 `m3/board-2`、蓝牙的 `hmt*` 由 rootfs 里的 `linux-firmware` 包提供。
这些文件受 Lenovo / Qualcomm / Novatek / Awinic 的许可约束，只允许在你自己拥有的设备上使用。

## 本项目

脚本、配置、扩展和文档：MIT（见 [LICENSE](LICENSE)）。
内核补丁/驱动（`build/patches/`、`build/kernel/`、`deploy/pogo-pen/kernel/`、`deploy/torch/kernel/`）与 U-Boot 补丁（`build/uboot/`）遵循 GPL-2.0。

## 特别说明

- 本项目和 Lenovo、Qualcomm、Valve、腾讯均无关联。
- Steam 客户端、QQ、微信、WPS 等闭源软件二进制，以及人脸识别 ONNX 模型和大词库不随仓库分发。
- 早期 KDE Plasma、Denial、kShimC/NBD、Waydroid、OpenFDE 等已由现行 **GNOME 51 + U-Boot + Fastboot** 方案取代。
