# 风险与不可逆操作清单

**本包不做任何"绕过锁/绕过 FRP/绕过账号"的操作。** 解锁 Bootloader 只应通过
官方/合法途径完成;未解锁机型请勿强行刷写。

## 不可逆操作

| 操作 | 后果 | 可否恢复 |
| --- | --- | --- |
| 改写 GPT(dual 缩 userdata/建 arch;single 改名扩展) | 原分区边界改变 | 有 GPT 备份(安装器自动存 `/root/gpt-sda-before-*.gpt`)可恢复表,但**内容不可恢复** |
| 格式化 `userdata`(single)/清零头部(dual 恢复出厂) | **Android 用户数据全部丢失** | **不可恢复**。禁止回刷旧 userdata dump:QTEE 防回滚(`IKMHal_sendCmd -30`)会让 PIN/指纹永久失效 |
| 写 `boot_a`(安装期写 install 镜像,装完写最终镜像) | 启动链替换 | 可用你自己的原厂 boot_a 备份回滚(fastboot 或 EDL) |
| 写 `misc` BCB(`bootonce-bootloader`) | 一次性重启信号 | 系统内 `tb-clear-bcb` 自动清,或 set_active a 覆盖 |

## 绝对禁写分区(本包不碰,你也别碰)

`persist` `modemst1` `modemst2` `fsg` `fsc` `devinfo` `frp` `keystore` `ssd`
`secdata` `uefivarstore` `cdt` `ddr` `super` `boot_b` `vbmeta_a/b`
`vbmeta_system_a/b` `dtbo_a/b` `init_boot_a/b` `vendor_boot_a/b` `xbl*` `tz*` `abl*`

## 刷机前必须确认

1. 机型:TB710FU(`getvar product` = `topaz_prc_wifi`);型号/区域与备份一致。
2. 电量 ≥ 50%;安装全程不拔线、电脑不休眠(建议插电并关闭睡眠)。
3. 已做 EDL 全分区备份(至少 boot_a/super/GPT);**没备份 = 没有救砖路径**。
4. 双系统:Android 侧数据已迁移;Android 将以出厂态首启。
5. 刷后纪律:不做系统 OTA、不跑官方线刷包(会重写 GPT,毁掉 Arch)。

## 失败处置

- **安装超时/报错(平板还在 NBD root)**:不拔线;看平板屏幕错误与 `work\nbd.log`;
  多数情况重跑脚本即可(GPT 只备份未改写)。安装器在写分区失败时"什么都不写"并停在屏幕上。
- **装完进不了系统(反复 fastboot)**:`fastboot set_active a` + `fastboot reboot`;
  仍异常 → 回滚原厂 boot_a(见 rollback/)。
- **彻底起不来(黑屏无 fastboot)** → EDL 9008 救砖:`rescue-edl.md`。

## 其他风险

- `nbdserver.exe`/脚本未代码签名,SmartScreen/杀软可能拦截;完整性由 checksums.txt 保证。
- 分发含 Lenovo/Qualcomm 固件,版权责任归分发者(见 CREDITS.md)。
- 8 GB 内存机型跑 GNOME + droidloom 较紧,本 v3 未在 8 GB 机上做长时稳定性验证。
