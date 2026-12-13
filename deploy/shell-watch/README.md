# gnome-shell 崩溃取证（deploy/shell-watch）

2026-11-19。用户报：刷 Firefox 时 gnome-shell 突然消失，屏幕出现"黑底白字"（内核
文本控制台接管），随后回到 GDM 密码界面。

## 一、已确认的事实（来自 core，不是猜测）

崩溃点：**12:29:26，gnome-shell PID 4541，SIGSEGV**，core 24.8 MB
（`coredumpctl list` / `/var/lib/systemd/coredump/`）。

```
PC = 0x28364                       ← 跳到了一个没有代码的地址
LR = libglib-2.0.so +0x6a568       ← g_main_context_prepare: blr x23
x23 = 0x28364
```

顺着 `source->source_funcs` 找到对象：`0xffff834d0060` = **libshell-51.so 的
.data 段 +0x60**，正是 `src/shell-camera-monitor.c` 里的：

```c
static GSourceFuncs pipewire_source_funcs = {   /* 不是 const，落在 .data */
  pipewire_loop_source_prepare,   /* +0x00 */
  /* check */ NULL,               /* +0x08 */
  pipewire_loop_source_dispatch,  /* +0x10 */
  pipewire_loop_source_finalize,  /* +0x18 */
};
```

core 里这张表的内容是 `0x28364 / 0 / 0x2842c / 0x283d0`——这三个数是
prepare/dispatch/finalize 在 libshell 里的**链接期偏移**，不是 `基址+偏移` 的
运行期地址。核对代码：

```
libshell +0x28364:  mov w2,#-1 ; mov w0,#0 ; str w2,[x1] ; ret
```

正是 `pipewire_loop_source_prepare()`（`*timeout = -1; return FALSE;`）。

继续比对 core 和磁盘文件：**libshell 的整个可写段（vaddr 0x30d000–0x311000，
4 页，240 条 `R_AARCH64_RELATIVE`）与 /usr/lib/gnome-shell/libshell-51.so
逐字节相同**。同一个 core 里 libglib / libmutter / libgjs 的 .data 页都是正常
重定位后的地址（如 `0xffff82b96690`），所以不是 core 读取的假象。

结论：**进程里 libshell 的可写段退回了"没做过动态重定位的原始文件内容"**，
于是主循环下一次 `prepare` 就跳到 0x28364 崩掉。

## 二、排除掉的方向

| 方向 | 证据 |
| --- | --- |
| OOM / 内存耗尽 | 崩溃时可用内存 8.6 G，全开机无 oom-kill |
| swap / 页面回收 | `pswpin=0 pswpout=0 pgscan_kswapd=0 pgsteal=0`（本次开机从未回收） |
| GPU / IOMMU / 内存错误 | dmesg 在 12:29 前后无 SMMU/DPU/GPU fault、无 ECC/Uncorrected 记录 |
| Firefox 带崩 | 不同进程；Wayland 客户端死不会杀合成器 |
| 音量键 / 右侧 OSD 扩展 | 崩溃 12:29:26，扩展 12:38 才安装；旧 shell 没加载过它（日志为空） |
| 普通 GNOME/JS 逻辑 bug | JS 异常只会打 `JS ERROR`，不会让整页重定位消失 |

也就是说：这是**页级内存异常**。内核侧无 swap、无回收，所以最可能是用户态往这段
地址发了 `madvise(MADV_DONTNEED)`（会丢掉私有副本、下次访问重新从文件读，正好
产生"整段变回原始文件内容"而 VMA 权限不变），或者是 `munmap`/`mmap(MAP_FIXED)`/
`mremap` 把映射换掉了。一次性的 core 无法再往下定性，所以部署本取证包。

## 三、装了什么

### 1. `tb-shell-watch`（root 系统服务，常驻）

每 10 秒读一次运行中 gnome-shell 的 `/proc/<pid>/mem`：

- **libshell 专项**：检查 `pipewire_source_funcs` 三个非空槽是否仍指向 libshell
  的代码段；并把整个可写段和磁盘文件比对——整段一模一样就是复发了（这是崩溃
  的直接前兆）。
- **通用金丝雀**：每个 `.so` 的 `rw-p` 映射首页，统计"看起来像指针"的 qword
  （`>= 0xffff000000000000`，本机库和栈都在这个区间，堆在 0xaaab…）。相对基线
  骤降（≥8 掉到 ≤1/4）就报警。可覆盖 libshell 之外的库。
- **映射布局**：已跟踪的 `.so` 映射地址/权限变化时报警（运行期 dlopen 新模块
  只登记，不算异常）。

命中时把现场写到 `/var/lib/tb-shell-watch/<时间>-pid<N>-<类型>/`：
`report.txt` + `maps.txt`（命中时的完整映射表）。**不崩溃也能抓到那一刻**。

### 2. `libtb-shell-trace.so`（LD_PRELOAD 进 shell）

只对 `comm == gnome-shell` 的进程生效，记录：

- `madvise(addr,len,advice)` —— 首要嫌疑
- `munmap(addr,len)`
- `mmap`（仅 `MAP_FIXED`）
- `mremap`

**只记录落在共享库映射里的操作**：SpiderMonkey 的 GC 每秒十几次
`madvise(MADV_DONTNEED)`（它自己的 JIT chunk）、JIT 每秒几次
`mmap(MAP_FIXED, len=0x10000)`，全记会把 journal 刷满（实测 ~11 行/秒）。
探针在构造函数里解析一次 `/proc/self/maps`，只保留路径含 `.so` 的区间，
操作与区间不相交就丢弃。启动时打一行 `probe loaded pid=… lib_ranges=N`
（N=解析到的库区间数，0 表示没解析到、退化成不过滤）。

写到 stderr，journald 归在 shell 的 `_PID` 下，可以和金丝雀报警按时间对齐。
其它进程直通；实现上只用 `syscall()`、不 dlsym、不 malloc，避免递归和死锁。

**drop-in 要注销重登才进到 shell**（systemd 只在单元启动时读 drop-in）：

```sh
loginctl terminate-user alarm
```

## 四、安装 / 验证 / 回滚

```sh
./install.sh              # root，在平板上跑；幂等
DRY_RUN=1 ./install.sh
```

验证：

```sh
systemctl status tb-shell-watch
journalctl -b -u tb-shell-watch -f
tb-shell-watch --check            # 立刻跑一轮，0=正常
journalctl -b _COMM=gnome-shell | grep shell-trace   # 重登后应看到 probe loaded
```

发现现场后：

```sh
ls /var/lib/tb-shell-watch/
```

回滚：

```sh
systemctl disable --now tb-shell-watch
rm -f /usr/local/lib/tb-shell-trace.so \
      /etc/systemd/user/org.gnome.Shell@user.service.d/50-tb-shell-trace.conf
systemctl daemon-reload
```

## 五、已知边界

- 金丝雀读的是 `/proc/<pid>/mem`，需要 `CAP_SYS_PTRACE`（root 有；服务未加沙箱）。
- 探针只覆盖 `madvise/munmap/mmap(MAP_FIXED)/mremap`；`mprotect` 故意不拦
  （JIT 的 W^X 切换太频繁）。
- 如果根因在内核（COW/PTE 路径），探针什么也拦不到、金丝雀会直接报
  `libshell-pristine` —— 那本身就是结论，下一步才需要动内核。

## 六、2026-11-19 19:39 第二次崩溃：取证包自身的两个盲点（已修）

第二次崩溃（`19:39:51`，PID 4528，SIGSEGV）的 core 与 12:29 的**完全同签名**：

```
PC=0x28364  LR=libglib+0x6a568  x23=0x28364
GSourceFuncs 表 = 0x28364 / 0 / 0x2842c / 0x283d0
libshell RELRO+.data 4 页与磁盘文件逐字节相同（0/16384 差异）
同 core 的 libglib .data 正常重定位（与文件差 1202 字节）
```

健康对照：当前 shell 的同样 4 页与文件差 **7027 字节**（热重定位），所以
"0 差异"确实是异常状态。

**但两个取证组件当时都没有在工作**（都已修复并重新部署）：

1. **金丝雀从来没比对过。** `libshell` 有 4 个 VMA：`r-xp` / `---p` /
   `r--p` / `rw-p`。脚本按"文件偏移窗口"与每个 VMA 求交集，`---p` guard
   （off 0x2f4000–0x30d000）与窗口 0x2fd000–0x301000 重叠，于是脚本对
   PROT_NONE 地址做 `pread` → `EIO`。`tick()` 用一个 `try` 包住 libshell
   检查和通用检查，异常被吞掉 → **两项检查每轮都直接 abort**，`--check`
   打印的"正常"是假阴性。修复：跳过无 `r` 的 VMA、逐映射 `try/except`、
   两项检查分开 `try`。修完后 `--check` 会打印
   `libshell 可写段 16384 字节已比对，差异 7027 字节`。
2. **探针的库区间表只解析了前 64KB。** `load_lib_ranges()` 只做一次
   `read(2)`（最多 64KB），而 gnome-shell 的 `/proc/self/maps` 有 **165KB**，
   `libshell` 在第 ~164KB 处 → 过滤表只有 **34** 条，libshell 不在其中，
   落在它上面的 `madvise/munmap/...` 全被当成"不在库里"丢掉。修复：循环
   读到 EOF（256KB 缓冲）、`MAX_RANGES` 2048、截断时打 `TRUNCATED`；
   `install.sh` 增加了"3000 条假 maps"的回归测试。重登后
   `probe loaded … lib_ranges=` 应该是数百，而不是 34。

另有两处取证增强：金丝雀改为 **1 秒采样 `GSourceFuncs` 表**（只读 32 字节、用缓存
地址；深查整段仍是 10 秒一次），因为崩溃是“表坏掉 → 下一次 prepare 跳飞”，空闲时
最多隔 5 秒（ALS 定时器）就有一次 prepare，10 秒深查大概率错过，1 秒采样才有机会
在崩溃前抓到“坏掉但还没跳飞”；主循环也不再多每秒全扫 `/proc`（只在 pid 消失时
重扫，实测 ~0.9% 单核）。金丝雀在 shell 消失时打印“最后一次深查正常在 N 秒前”
（把回退窗口卡到 ≤10s）；`--check` 打印本轮细节（比对字节数/差异数）。

**时间窗口结论**：崩溃前的最后一次深查（≤10s 之前）表还是好的 → 回退发生在
最后 <10 秒内，而 GLib 主循环下一次 `prepare` 就会崩，所以**轮询永远追不上
"坏掉的那一刻"**，必须靠探针抓动作。探针只在启动时解析一次 maps（之后
dlopen 的库不在表里），且只拦 libc 符号（glibc 内部调用、`syscall()` 直连
看不到）。如果修复后的探针仍然沉默，下一步是 `strace`（本机已装 7.3，
`--seccomp-bpf` 过滤四个系统调用）在 syscall 层取证。

