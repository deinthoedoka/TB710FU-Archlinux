# 启动慢 / 唤醒慢修复 — 只替换 initramfs 的 /init

日期：2026-11-26 23:56 → 2026-11-27 00:05
平板：TB710FU（SM8650），rootfs `/dev/sda14` PARTNAME=userdata

## 结论（一句话）

慢的根因是 initramfs 的 `/init` 先轮询 `arch`、`steamos` 才轮到 `userdata`，每个
名字白等 15s → U-Boot 之后 30s 黑屏。**修复只改了这一个文件**：以平板当时运行的
内核镜像为基底，把编进 Image 里的 `/init` 换掉，其余 44 MB 内核代码一个字节没动。

## 为什么不用「重编内核」

新编一个 Image 来修一行 shell 脚本，会引入一个不必要的风险：编出来的代码取决于
编的那一刻源码树里有什么。树里若是旧基准，`wcd939x-usbss` 的 D+/D- 毛刺修复、
eusb2 repeater 的 `EUSB2_EN_CTL1=0`、`dwc3-qcom` 的 `has_eusb2_phy` 等后续改动就
可能被悄悄盖掉。这次改成「以已运行的镜像为唯一基底」，从原理上消除了这个风险 ——
**不是靠 diff 检查代码有没有变，而是根本没有代码被重新生成。**

实测证据：新镜像与平板原运行镜像逐字节比对，initramfs 区块（`0x22613d0` 起
1 354 871 字节）之外**差异字节数 = 0**。

## 根因

`try_partition()` 对每个候选名轮询 15 次、每次 `sleep 1`：

```
while [ $n -lt 15 ]; do
  for b in /sys/class/block/sd*; do grep -q "^PARTNAME=$want$" $b/uevent && dev=/dev/...; done
  [ -n "$dev" ] && [ -b "$dev" ] && break; sleep 1; n=$((n+1))
done
```

- 本板 root 的分区名是 `userdata`
- 旧 `/init` 顺序 `arch steamos userdata` → 前两轮必然空转 = 30s
- 单调时钟实证：sda 在 `[0.315s]` 全部就绪，`/init` 在 `[0.338s]` 启动，
  但 rootfs 直到 `[33.690s]` 才挂载

黑屏是因为 backlight 要等 `msm/dpu` 的 `[drm] Initialized`，而 dpu 的 probe 要等
根文件系统；唤醒慢是 panel prepare/handover 走同一条路。

## 修复

`distro-arch/tb710fu-archlinux/build/initramfs/init`

```diff
-for want in arch steamos userdata; do try_partition $want && break; done
+for want in userdata arch steamos; do try_partition $want && break; done
```

`userdata` 排第一 → 本板**第一轮就命中，零轮询**；`arch`/`steamos` 保留为兜底，
双系统（从 userdata 尾部切出 arch 分区）的布局照样能启动。

> 上一轮我把它改成了「只探测 userdata」，虽然本机效果一样，但把双系统兜底删掉了。
> 这次恢复兜底并把快路径放前面 —— 顺序决定延迟，存在与否不决定。

## 落地方式（关键）

`repack_init.py` 做的事情：

1. 读入**平板正在运行的** `Image`，校验 sha256（拒绝在意外基底上动刀）
2. 靠 gzip magic + 完整解压成功来定位内嵌 initramfs（不写死 offset）
3. 解析 newc cpio，逐条原样保留，只替换 `init`
4. **重算 cpio 头里的 filesize 字段**（第一次尝试漏了这步，后面条目全部错位）
5. 重新 gzip（`mtime=0`、OS 字节 `0x03`，与原构建器一致），
   必须塞进原压缩块占用的空间（本次 1 349 459 ≤ 1 354 871，余量 5 412 字节）
6. 流结束后的剩余空间补零 —— 内核在 `Z_STREAM_END` 就停，尾部多余字节被忽略
   （`lib/decompress_inflate.c:173`），不是假设，是对着源码确认的

产物：`Image-init-userdata.img`
- sha256 `10e8846d2339342d4b1a719e87d368478bbe8e9372779c13a18553ec62223455`
- 大小 44 673 536（与原镜像完全一致）

## 验证（都在刷机前做完，且刷完又在平板本机复测一遍）

| 检查 | 结果 |
|---|---|
| 两镜像大小相同 | 44 673 536 == 44 673 536 |
| arm64 Image magic | `ARMd` |
| initramfs 偏移不变 | `0x22613d0` |
| 区块前缀逐字节相同 | 通过 |
| 区块之后的 7 268 793 字节相同 | 通过 |
| cpio 条目集合相同（15 条） | 通过 |
| 只有 `/init` 变化 | 通过（其余 14 条逐一比对哈希一致） |
| 变化字节全部落在 initramfs 区块内 | 通过（区块外 = 0） |
| 内核等价解包（平板本机，对已写入的 `/boot/Image`） | gzip 头 OK、inflate 到 clean EOF、15 条 cpio、TRAILER 存在 |
| 新 `/init` POSIX sh 语法 | `sh -n` 通过 |
| 探测计时模拟 | 命中 `userdata` 于第 0 秒（旧顺序 30s） |

## 防复发

1. `check_image_init.py` —— 刷机前读**产物里实际编入的** `/init` 探测顺序，
   顺序不对直接 exit 1 并打印「DO NOT FLASH THIS IMAGE」。
   对旧镜像返回 1、对新镜像返回 0（已作为测试固定下来）。
2. `work/restore-20261117/new_initramfs/DO-NOT-USE-AS-BUILD-SOURCE.txt` ——
   给那份 11-17 的旧快照打了标记，说明它为什么不能用、正确源在哪。
3. `test_all.sh` —— 五条回归，全部在普通 x86_64 Linux 上可跑，不需要平板。

## 回滚

平板侧备份：`/root/tbflash-20261126/backup/Image-b-clean.bak`
（sha256 `cb0d4ab54130f69395ac9426730460df6e23f320cfd26d804c526d2ea50bc77c`，即原来运行的 #7）

```sh
cp /root/tbflash-20261126/backup/Image-b-clean.bak /boot/Image.new
sync && mv /boot/Image.new /boot/Image && sync
```

本地同一份留档：`work/initspeed-fix-20261126/Image-base-running.img`

## 待验证（需要重启，用户拍板）

刷入的镜像已经躺在 `/boot/Image`（2026-11-27 00:04:23）。**下次重启**时确认：

```sh
systemd-analyze                       # 期望内核阶段从 ~34s 回到 ~1s
dmesg | grep "partition userdata"     # 期望 "after 0s"，而不是 "after 15s"
```

唤醒变慢应该在同一个修复里一起好转（同一个分区等待）。

## 顺带发现，未处理

- `work/rtc-fix/build/linux-7.2.6/arch/arm64/boot/Image`（23:48 那次重编，`#8`）
  与平板运行的 `#7` 有 13 页差异：2 页是版本串（`#7`→`#8`、编译时间），
  11 页是几十字节的重定位/build-id 噪声。配置完全一致
  （`extract-ikconfig` 两万三千行 diff 为空）。这棵树**含**今天的修复，
  但正因为「跑起来的是 #7、编出来的是 #8」这种不确定，才没有采用它。
  如需改用重编路径，先跑 `check_image_init.py` 再刷。
