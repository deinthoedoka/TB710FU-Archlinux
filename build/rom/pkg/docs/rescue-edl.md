# 救砖(EDL 9008)

本包把最坏情况限制为"boot_a 起不来"——其余分区零写入,所以救砖只需恢复启动链。
前提:**你手里有刷机前的 EDL 备份**(boot_a/vbmeta/GPT/super)与 firehose loader。
没有备份就不要刷机(risks.md 第 3 条)。

## 进入 9008

关机、拔线 → 长按电源 15–20 s(彻底断电) → 同时按住 **音量+ 与 音量−** 插 USB。
Windows 设备管理器出现 `QHSUSB_BULK` / `Qualcomm HS-USB Diagnostics 9008` 即成功。

## 方案 A:bkerler/edl(开源)

1. 装 Python 3 + `pip install docopt pyusb`(或直接用发行包内已验证的 edl 发行版)。
2. 确认 loader:TB710FU 的 `prog_firehose_ddr-TB710FU.melf`(来自你购买的 HyperOS
   移植包或官方 EDL 包;本包不附带固件工具)。
3. 只读确认连接:

   ```bat
   edl --loader=prog_firehose_ddr-TB710FU.melf --memory=ufs printgpt
   ```

4. 恢复启动链(**只写这两个分区**):

   ```bat
   edl --loader=... --memory=ufs w boot_a    <你的原厂boot_a.img>
   edl --loader=... --memory=ufs w vbmeta_a  <你的原厂vbmeta_a.img>
   edl --loader=... --memory=ufs reset --resetmode=reset
   ```

5. 进不去 bootloader/system 时先 `edl ... gpt backup_gpt_dir` 再考虑 GPT 修复;
   **不要**往 persist/modemst/fsg/fsc/devinfo/frp/keystore/ssd/secdata/uefivarstore
   写任何东西。

## 方案 B:厂商工具

联想官方线刷包(含 EDL 模式)可把机器整体恢复出厂——注意这会重写 GPT,
等于放弃 Linux 侧,是"回到全 Android"的终极手段。使用官方包前把 EDL 备份保留好。

## GPT 修复(高级)

安装器/prepare 脚本每次都会留下改前 GPT 备份(新系统 `/root/gpt-sda-before-*.gpt`、
`/root/gpt-sda-before-reinstall-*.gpt`)。恢复分区表可用 gptfdisk 的备份装载
(`sgdisk -B <备份文件> /dev/sda`),**但分区里的数据不会因此回来**;优先选择
重新跑一次安装(链路本身可重复),而不是手改 GPT。
