# tb-face-daemon 内存优化 — 诊断与方案（2026-11-25）

## 1. 现状（生产实例 PID 18088，`~/.config/systemd` 用户服务 `tb-face-daemon.service`）

| 指标 | 值 |
|---|---|
| VmRSS | 215.4 MB（Anon 168.1 / File 47.3 / Shmem 0.0） |
| Pss | 193.5 MB |
| USS(Private_Dirty) | 168.1 MB |
| VmSize | 1.86 GB / VmData 904 MB |
| AnonHugePages(THP) | 84.0 MB |
| Threads | 19（Python 主 1 + cv2/OpenBLAS 池 10 + GLib pool-spawner/gmain/gdbus 3 + PipeWire worker 5） |
| FD | 8（无泄漏） |
| cgroup | `app.slice/tb-face-daemon.service`，`memory.max=current=max`，无限制，oom_kill=0 |
| CPU | utime 0.35s / stime 0.22s（49 分钟）→ 空闲时几乎零占用，靠 select 1s 轮询唤醒 |

历史峰值（systemd `Consumed` 记录）：**未用过摄像头 ≈ 68–73 MB；用过摄像头 ≈ 232–275 MB**。

## 2. 分层分解（平板实测，独立进程，不动生产实例）

| 阶段 | RSS |
|---|---|
| 裸 python3.14 | 12.0 MB |
| + numpy | 30.3 |
| + cv2（含 ffmpeg/openblas 依赖库） | 43.9 |
| + YuNet(232 KB onnx) | 47.9 |
| + SFace(38.7 MB onnx) | **119.1** ← 单这一步 +71 MB |
| + Gst/Gio/GLib init | 134.9 |
| + 一次 detect | 152.3 |
| **完整摄像头会话后**（模拟生产 `_handle_verify`） | **210.3** |

生产当前 215 MB 与该曲线吻合。归因：

1. **OpenCV DNN 权重常驻 ≈ 83 MB**（fp32，SFace 为主）。不可压缩而不改精度 → 硬约束禁止动。
2. **GStreamer/PipeWire 管线 ≈ 55 MB**，首次开摄像头时分配，之后**平台稳定不再增长**（6 次连续会话：210.3 / 210.4 / 210.5 / 209.6 / 210.3 → 无泄漏）。这部分是 Gst registry / buffer pool / PipeWire GLib main context + 新建 malloc arena，`malloc_trim(0)` 只能回收 ~1.3 MB。
3. **glibc malloc arena 碎片 ≈ 10–20 MB**。19 个线程各自抢 arena（默认上限 8×6=48），VmData 904 MB / VmSize 1.86 GB 主要来自 10 段 63 MB `---p` 保留区与 arena 空闲区（RSS 0，不占物理内存，但产生 PTE 784 KB 与 RSS 内的碎片）。
4. **THP 84 MB**：内核 `transparent_hugepage=always/madvise`，`libpython3.14` 在 arena 分配时主动 `MADV_HUGEPAGE`（strace 实锤：`_PyType_AllocNoTrack`/`PyBytes_FromStringAndSize` 调用栈）。THP 本身不额外占 RSS（它是 RSS 的一部分），但 2 MB 粒度会造成**内部碎片**（部分使用的大页无法拆回 4 KB，trim 也切不动），放大峰值。
5. 线程栈 15×8 MB **保留**但 RSS 各仅 16–40 KB → 不是内存问题。
6. **无 FD 泄漏、无线程泄漏、无 OOM、无增长趋势**：journal 与采样器均确认；人脸数据仅 1 条注册（5 个 128 维向量）。

## 3. 结论：不是"高占用异常"，而是 fp32 模型常驻 + 多媒体管线常驻

真正可回收的只有第 3、4 项（分配器层），约 15–30 MB。模型权重和 GStreamer 常驻不可在不违反硬约束（不改精度/不关功能）的前提下压缩。

## 4. 优化方案（低风险 → 高风险）

| # | 方案 | 预期收益 | 风险 | 回滚 |
|---|---|---|---|---|
| 1 | `MALLOC_ARENA_MAX=2`（unit 里 Environment=） | −10~13 MB RSS，峰值 −15%；CPU 无损（实测 25.2 vs 25.3 ms/session） | 多线程分配竞争，极端并发下略慢 | 删 drop-in |
| 2 | `glibc.malloc.thp_size_thresh=-1` 关闭 glibc 侧大页；可选 `glibc.pthread.stack_hugetlb=0` | THP 86→84 MB，减少内部碎片 | 大页减少可能轻微增加 TLB 压力（可忽略） | 删 drop-in |
| 3 | 代码：会话结束（`finally`）调用 `malloc_trim(0)` | 峰值后 −1.3~2 MB 常驻 | 一次 syscall，可忽略 | 还原脚本 |
| 4 | 代码：帧处理复用 scratch buffer（`cv2.rotate/flip/resize` 的 dst 参数、去掉 `info.data[:n]` bytes 拷贝、`feat.flatten().astype()` 冗余拷贝） | 峰值 −8~15 MB，减少 arena 增长与碎片 | 需保证语义与像素完全一致；缓冲区归属需避免消费者读到被覆写帧 | 还原脚本 |
| 5 | `cv2.setNumThreads(n)` 限制 OpenCV 并行度 | 可能 −5~15 MB（线程私有 scratch） | **会降低推理速度 → 触碰"不降低能力"边界**，需实测耗时后再决定 | 还原 unit |
| 6 | 空闲期把模型 unref（`del` + trim），下次会话重加载 | 空闲可省 ~80 MB | 首次解锁延迟 +~1s、冷启动路径改变；属高风险，默认不做 | 还原脚本 |

## 5. 待验证项（进行中）
- 影子实例（`XDG_RUNTIME_DIR=/tmp/…` 独立 socket）跑补丁版脚本，与生产并测，避免重启生产服务。
- 功能回归：verify / enroll / get_state / set_config / PAM socket / 取消断连 / 日志输出。
- 30–60 min RSS/PSS/USS 曲线对比（采样器 `/tmp/tbmem-*.csv`）。
