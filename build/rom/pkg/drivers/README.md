# USB 驱动(Windows fastboot 识别)

本包**不内置**驱动(许可与签名原因)。`fastboot devices` 看不到设备时装 Google USB Driver:

1. 下载:https://developer.android.com/studio/run/win-usb
   (`Android SDK USB DriverPackage`,zip 内是 `android_win_usb_driver\`)。
2. 平板保持在 bootloader(电源+音量下)插 USB。
3. 设备管理器 → 带感叹号的 "Android Bootloader Interface / Gadget Set / QHSUSB" →
   右键"更新驱动" → "从计算机选择" → 指向解压出的 `android_win_usb_driver\`。
4. 验证:`tools\fastboot.exe devices` 出现序列号 + `fastboot`。

部分联想/高通机出厂自带 Qualcomm 驱动,可能无需额外安装;9008 救砖口显示为
`QHSUSB_BULK`(见 docs/rescue-edl.md)。

若公司机禁止装未签名驱动:用你自己的另一台个人电脑完成刷机操作。
