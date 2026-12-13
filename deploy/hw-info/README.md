# hw-info — GNOME「关于」页硬件信息修复（处理器 / 显卡）

2026-11-19。修「设置 → 系统 → 关于」里两行错误显示，**无刷机、可回滚**，只动两个
用户态文件（加两个验证小程序）。

| 现象 | 根因 | 修法 |
|---|---|---|
| 处理器一行为空 | GNOME 51 的 about 页用 `libgtop` 的 `glibtop_get_sysinfo()` 遍历 `/proc/cpuinfo`，只认 `model name`/`cpu`/`Processor`/`Model Name` 四个键；aarch64 的 cpuinfo 只有 `CPU implementer`/`CPU part` | 给 libgtop 打补丁：用 MIDR 合成 `model name` |
| 显卡显示 `FD750` | about 页先问 gnome-session 的 `Renderer`（本机为空），再退回 `/usr/lib/gnome-control-center-print-renderer`（EGL → `GL_RENDERER`），freedreno 驱动报的是内部代号 `FD750` | 帮助程序换成 wrapper，只把 `FD750` 翻成营销名 |

## 顺带修回的回归

libgtop 从 **2.41.3 升级到 2.41.4** 后 soname 从 `libgtop-2.0.so.11.1.0` 变成
**`11.1.1`**，旧包 `deploy/libgtop-cpu-holes/` 装的是 11.1.0，已经不生效；实测
`tb-libgtop-cpu-verify` 又变成 `ncpu=0`，系统监视器回到"只有 CPU1 有数据"。

本包重建同一个库，把两处补丁一起带上：

- `cpu-holes.patch` — `check_cpu_line()` 接受任意 `cpu<数字>` 行（cpu1/2 熔断导致
  `/proc/stat` 编号有洞）；细节见原 README 归档在本文件末尾。
- `arm-cpu-name.patch` — `sysinfo.c` 的 `init_sysinfo()` 在记录里没有上面四个键时，
  按 `CPU implementer`/`CPU part` 插入 `model name`。

## 关于页取数的源码依据（gnome-control-center 51.1）

- `panels/system/about/cc-about-page.c:get_cpu_info()`：`glibtop_get_sysinfo()`，
  键序 `{"model name", "cpu", "Processor", "Model Name"}`，同名计数后输出
  `"<名字> × <N>"`，单个不带 `× N`。
- 同一文件 `get_graphics_hardware_list()`：switcheroo（本机没装）→
  `org.gnome.SessionManager.Renderer`（本机是空串）→
  `LIBEXECDIR/gnome-control-center-print-renderer`（Arch 的 LIBEXECDIR=/usr/lib）。
- 字符串随后过 `info_cleanup()`：会去掉 `(...)` 里的 DRM/MESA/LLVM 字样等，
  所以 `Qualcomm Adreno 750` 不会被改坏。

## 包内容

| 文件 | 说明 |
|---|---|
| `files/usr/lib/libgtop-2.0.so.11.1.1` | 补丁版库（两个补丁；SONAME/NEEDED 与官方包逐项一致） |
| `files/usr/lib/gnome-control-center-print-renderer` | wrapper（`/bin/sh`），真程序在同目录 `.orig`；`TB_GPU_NAME` 可覆盖名称 |
| `files/usr/local/bin/tb-hwinfo-verify` | 按 about 页原算法复现 `Processor:` / `Graphics:` 两行 |
| `files/usr/local/bin/tb-libgtop-cpu-verify` | 分核洞修复验证（ncpu + 各槽数据） |
| `cpu-holes.patch` | libgtop 2.41.4 的 `check_cpu_line()` 补丁 |
| `arm-cpu-name.patch` | libgtop 2.41.4 的 `sysinfo.c` MIDR → 核心名补丁 |
| `install.sh` | 幂等安装器（sha 校验、cmp、备份、ldconfig、实机验证） |

MIDR 表覆盖 ARM implementer `0x41` 的常见核心；本机用到的是
`0xd80 Cortex-A520`（cpu0）、`0xd81 Cortex-A720`（cpu3-6）、`0xd82 Cortex-X4`（cpu7）。

## 构建（在平板上完成，2026-11-19）

```sh
# libgtop-2.41.4.tar.xz
#   https://download.gnome.org/sources/libgtop/2.41/libgtop-2.41.4.tar.xz
#   sha256 d3c18158549218835a00517d9c454a2de825ac7808efe84101a8b7e2a8ab6663
tar xf libgtop-2.41.4.tar.xz && cd libgtop-2.41.4
patch -p1 < ../cpu-holes.patch
patch -p1 < ../arm-cpu-name.patch
./configure --prefix=/usr --disable-static --disable-gtk-doc --enable-introspection=no
make -j6
strip --strip-unneeded lib/.libs/libgtop-2.0.so.11.1.1

# 验证工具（用系统里的 libgtop 头文件编译，运行时靠 ld.so 找到补丁库）
gcc -O2 -o tb-hwinfo-verify tb-hwinfo-verify.c $(pkg-config --cflags --libs libgtop-2.0)
```

`--enable-introspection=no` 只为绕开平板上缺 gobject-introspection；不替换系统已有的
`GTop-2.0.gir/typelib`（SONAME 未变，仍然有效）。

> 平板访问不了 `download.gnome.org`（连接被重置），tarball 是在工作站下载后 scp 上去的。

## 安装

```sh
scp -r deploy/hw-info/ root@<tablet>:/tmp/tb-hw-info
ssh root@<tablet> -- /tmp/tb-hw-info/install.sh
```

支持 `DRY_RUN=1` 预览；被替换的文件备份在 `/var/backups/tb710fu-hw-info/<时间戳>/`。
安装完会：

- 用 `tb-libgtop-cpu-verify` 确认分核洞修复生效；
- 用 `tb-hwinfo-verify`（在 `alarm` 会话环境里）确认两行是
  `Processor: Cortex-…` 和 `Graphics:  Qualcomm Adreno 750`。

**装完要完全关掉再重开「设置」**——已经在跑的 gnome-control-center 进程里
libgtop 的 `sysinfo` 是静态缓存，不会重读。

## 实测（2026-11-19）

```
库存 libgtop 2.41.4:
  Processor: (空)
  Graphics:  FD750

补丁后:
  Processor: Cortex-A720 × 4 Cortex-A520 Cortex-X4
  Graphics:  Qualcomm Adreno 750
```

核心名的顺序由 GNOME 里 `GHashTable` 的迭代顺序决定，不是硬件顺序；内容是对的
（4 个中核 + 1 小核 + 1 超大核 = 6 个在线核，cpu1/2 是固件熔断的）。

## 回滚

```sh
cp /var/backups/tb710fu-hw-info/<stamp>/libgtop-2.0.so.11.1.1 /usr/lib/ && ldconfig
cp /usr/lib/gnome-control-center-print-renderer.orig /usr/lib/gnome-control-center-print-renderer
# 或 pacman -S libgtop gnome-control-center（会丢掉补丁，需要时重跑安装器）
```

## 已知边界

- pacman 升级 `libgtop` / `gnome-control-center` 会覆盖修复，重跑 `install.sh` 即可
  （升级后 wrapper 场景下 `.orig` 会自动刷新）。
- 只改「关于」页的显示路径，不改 GL/Vulkan 的真实 renderer 字符串；
  其它工具（`glxinfo` 等）仍会看到 `FD750`。
- 处理器名来自 MIDR 查表；表里没有的新核心会保持原样（这一行继续为空），
  新增核心时补 `arm-cpu-name.patch` 的表即可。

## 归档：libgtop 分核洞修复（原 `deploy/libgtop-cpu-holes`）

原包只做了 `cpu-holes.patch`，修的是**系统监视器**"只有 CPU1 有占用率、其余永远 0%"：

- TB710FU 的 cpu1/2 被固件熔断（PSCI `cpu_on` 返回 -22），`/proc/stat` 的分核行是
  `cpu0, cpu3, cpu4, cpu5, cpu6, cpu7`——**编号有洞**。libgtop 的 linux 后端三处都
  硬假设编号连续（第 i 行必须是字面 `cpu<i>`），在第一个洞处停止解析：

  | 位置 | 后果 |
  |---|---|
  | `sysdeps/linux/open.c`（数 CPU） | `server->ncpu = 0` |
  | `sysdeps/linux/cpu.c`（填 xcpu[]） | 只有 slot[0] 有数据，其余槽永远 0 |
  | `sysdeps/linux/proctime.c`（进程分核耗时） | 同样只填第一个槽 |

- 修法：`check_cpu_line()` 放宽为接受任意 `cpu<数字>` 行，三个调用点一次全修好。
  修后 `server->ncpu=5`（6 槽），6 条线全部真数据。
- 界面编号（gnome-system-monitor 固有，不改）：CPU1=cpu0(小核)、CPU2~CPU5=cpu3~cpu6
  (中核)、CPU6=cpu7(超大核)，与物理核号错位一格。
- 2.41.4 升级后原 11.1.0 二进制失效、bug 回归（实测 `ncpu=0`），本包的
  `tb-libgtop-cpu-verify` 就是这条修复的验证器。
