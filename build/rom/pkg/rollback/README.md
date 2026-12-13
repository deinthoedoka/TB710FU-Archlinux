# 回滚指引

**本目录故意不附带任何原厂固件镜像。** 回滚素材必须来自**你自己的刷机前 EDL 备份**
(全分区 readback,至少 `boot_a.img`、`vbmeta_a.img`、`super`、GPT)。发布包不含
Lenovo/Qualcomm 原厂镜像,也绝不能用来回滚别人的机器。

## 可回滚层

| 层 | 操作 |
| --- | --- |
| 启动链 | `fastboot flash boot_a <你的原厂boot_a.img>`(bootloader 下执行)→ `fastboot reboot` 回全 Android。若原厂 boot 依赖原厂 vbmeta 且你曾被替换过 vbmeta:一并回刷 `vbmeta_a` |
| 分区表 | 安装器/prepare 脚本每次改动前都备份 GPT(`arch` 系统内 `/root/gpt-sda-before-*.gpt`、`/root/gpt-sda-before-reinstall-*.gpt`)。恢复表:`sgdisk -B <备份> /dev/sda`(高级;先 `sgdisk -p` 核对;表恢复 ≠ 内容恢复) |
| 重新安装 | 本链路可重复执行,大多数"刷坏了"用 prepare-reinstall + 重刷解决 |

## 不可回滚层(再强调)

- **Android 用户数据**:格式化/头部清零后不可恢复。
- **旧 userdata dump 禁止回刷**:QTEE 防回滚会让 PIN/指纹永久失效(`IKMHal_sendCmd -30`)。
- 重要分区(persist/modemst/…)本包从不写,不需要回滚路径。

## 彻底起不来

进 9008 用 EDL 恢复启动链:`docs/rescue-edl.md`;或官方线刷包回到全出厂(放弃 Linux 侧)。
