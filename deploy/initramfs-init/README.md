# initramfs-init — 只在已运行的 Image 里换掉 `/init`

修 TB710FU「开机黑屏 30s+ / 唤醒慢」的工具集。根因是 initramfs 的 `/init` 按
`arch → steamos → userdata` 轮询分区名，而本板 root 是 `userdata`，每个名字白等 15s。

详细背景与实证见 `REPORT.md`。

## 为什么不重编内核

重编出的 Image 取决于编的那一刻源码树里有什么，可能把后续的驱动修复悄悄盖掉
（wcd939x-usbss 的 D+/D- 毛刺修复、eusb2 `EUSB2_EN_CTL1=0`、dwc3-qcom
`has_eusb2_phy` 等）。这套工具改成**以平板正在运行的镜像为唯一基底**，
只替换内嵌 initramfs 里的一个文件，其余字节（约 44 MB 内核代码）原样保留。
原理上就没有代码被重新生成，不依赖 diff 检查来说服自己。

## 用法

```sh
# 0. 拿到平板正在跑的镜像（这就是基底，别用别的）
scp root@<tablet>:/boot/Image ./Image-base-running.img

# 1. 先看它现在是什么顺序（应该报 MISMATCH，因为还没修）
python3 check_image_init.py Image-base-running.img

# 2. 改源里的 init：确保探测行是 userdata 在前
grep -n "for want in" ../distro-arch/tb710fu-archlinux/build/initramfs/init
#   -> for want in userdata arch steamos; do try_partition $want && break; done

# 3. 只换 /init，生成新镜像
python3 repack_init.py Image-base-running.img \
    ../distro-arch/tb710fu-archlinux/build/initramfs/init \
    -o Image-init-userdata.img \
    --expect-sha256 <基底的确切 sha256>

# 4. 验收：新镜像必须通过
python3 check_image_init.py Image-init-userdata.img
python3 test_decompress.py Image-init-userdata.img

# 5. 刷入（原子替换，先写 .new 再 mv）
scp Image-init-userdata.img root@<tablet>:/tmp/
ssh root@<tablet> '
  cp /tmp/Image-init-userdata.img /boot/Image.new && sync &&
  mv /boot/Image.new /boot/Image && sync
  sha256sum /boot/Image'
```

## 换别的文件也行

`repack_init.py --new-init-name <条目名>` —— initramfs 里任何条目都能换，
只要新内容压缩后仍塞得进原压缩块占用的空间。

## 硬约束

- **压缩后必须适配原压缩块的空间**。剩下的补零是安全的：内核在 `Z_STREAM_END`
  就停止解压，尾部多余字节被忽略（`lib/decompress_inflate.c:173`）。
- **cpio 不需要与原来等长**。内核按 `TRAILER!!!` 结束。
- **改条目内容必须重算 cpio 头里的 filesize 字段**（8 位 hex，偏移 54）。
  漏了这步，后面所有条目会错位 —— `repack_init.py` 已处理。

## 回归

```sh
./test_all.sh          # 五条，全部在普通 x86_64 Linux 上跑，不需要平板
```

`test_all.sh` 用 `BASE` / `OUT` 两个环境变量指定镜像；默认取同目录下的
`Image-base-running.img` 与 `Image-init-userdata.img`。

## 回滚

平板侧：`/root/tbflash-20261126/backup/Image-b-clean.bak`（sha `cb0d4ab5…`，原 #7）

```sh
cp /root/tbflash-20261126/backup/Image-b-clean.bak /boot/Image.new
sync && mv /boot/Image.new /boot/Image && sync
```
