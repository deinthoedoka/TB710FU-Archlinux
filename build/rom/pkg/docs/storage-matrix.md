# 存储自适应矩阵(四种配置)

机制:刷机包内**不含固定分区表**。rootfs 以 NBD 从电脑读出,安装器在平板上按
**实机 GPT 里 `userdata` 的真实扇区范围**现场划分:

- dual:`userdata` 缩小但至少留 **40 GiB** 给 Android;尾部新建 `arch`(≥**32 GiB**,
  否则安装器拒绝并保持原样);Android 类型 GUID/unique GUID 原样保留。
- single:`userdata` 改名 `arch` 并扩展到磁盘可用末尾(之前 dual 留下的空隙一并并入)。
- 安装器在平板屏幕(tty)打印 `userdata extent` 与 `planned arch` 的精确扇区/容量,
  以此为准。

rootfs 展开约 20 GiB,远小于任何合法分支的 arch 容量 → 四种配置都不会装不下。

| 机型 | userdata(约) | dual → Arch | dual → Android | single → Arch |
| --- | --- | --- | --- | --- |
| 8 GB + 128 GB | ~100 GiB | ~59 GiB | ≥40 GiB | ~100 GiB |
| 8 GB + 256 GB | ~215 GiB | ~174 GiB | ≥40 GiB | ~215 GiB |
| 12 GB + 256 GB | ~215 GiB | ~174 GiB | ≥40 GiB | ~215 GiB |
| 12 GB + 512 GB | ~390 GiB | ~350 GiB | ≥40 GiB | ~390 GiB |

具体数字随固件版本/super 占用浮动,以安装器打印为准。

## 每种配置×形态的验证方法(刷入后)

```sh
# Arch 侧(平板控制台或 ssh)
lsblk -o NAME,SIZE,TYPE,MOUNTPOINTS,PARTLABEL /dev/sda   # arch 容量≈表内值;dual 还应看到 userdata
df -h /                                                  # ext4,容量与 lsblk 一致
sudo sgdisk -p /dev/sda                                  # 分区名/边界与安装器打印一致
```

```sh
# Android 侧(dual):设置 → 存储 显示的总容量应接近 userdata 分配值(十进制 GB)
# 首次启动能正常完成 OOBE、拍照/相册写入不受 Arch 影响(两侧互不挂载)
```

**失败判据**:容量与表内值偏差 >5%、`arch` 不在最后一个分区、dual 下 userdata
类型 GUID 不是 `1B81E7E6-F50D-419B-A739-2AEEF8DA3335`、ZUXOS 首启要求格式化失败
→ 按 `risks.md` 失败处置处理。

## 8 GB 机型备注

GNOME + Firefox + droidloom 并存时 8 GB 内存较紧(登录 90 s 后 `tb-background-trim`
会释放软件商店/索引/联系人后台 ≈200–400 MB);不建议同时跑 Steam 与大型 Android
应用。8 GB 机型未做长时稳定性验证(README §8.6)。
