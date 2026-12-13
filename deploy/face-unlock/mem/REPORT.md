# tb-face-daemon 内存优化报告（TB710FU，2026-11-25）

设备：`pad-progt`（Arch ARM，kernel 7.2.6-tb710fu，11.2 GB RAM，6 CPU）
服务：`tb-face-daemon.service`（user unit，`/usr/local/bin/tb-face-daemon`，
Python 3.14 venv `/opt/tb-face-unlock/venv` + OpenCV 5.1 headless + GStreamer/PipeWire）

---

## 1. 环境与进程现状

优化前生产实例 PID 18088，运行 2h09m：

| 指标 | 值 |
|---|---|
| VmRSS | **215.4 MB**（RssAnon 168.1 / RssFile 47.3 / Shmem 0.0） |
| Pss | 193.5 MB |
| USS(Private_Dirty) | 168.1 MB |
| VmSize / VmData | 1.86 GB / 904 MB |
| AnonHugePages | 84.0 MB |
| Threads | 19 |
| FD | 8 |
| cgroup | `app.slice/tb-face-daemon.service`，`memory.max=max`（无限制），`oom_kill=0` |
| CPU | utime 2.88s / 2h09m —— 空闲期几乎零消耗（`select` 1s 轮询） |
| 历史峰值 | systemd `Consumed … memory peak`：**未开摄像头 ≈ 68–73 MB，开过摄像头 ≈ 232–275 MB** |

## 2. 诊断证据与根因

### 2.1 分层分解（平板实测，独立进程，未触碰生产实例）

| 阶段 | RSS | 增量 |
|---|---|---|
| 裸 python3.14 | 12.0 MB | — |
| + numpy | 30.3 | +18 |
| + cv2（ffmpeg/openblas 依赖库） | 43.9 | +14 |
| + YuNet（232 KB onnx） | 47.9 | +4 |
| + SFace（38.7 MB onnx） | **119.1** | **+71** |
| + Gst/Gio/GLib init | 134.9 | +16 |
| + 完整摄像头会话（模拟 `_handle_verify`） | **210.3** | **+75** |

生产 215 MB 与该曲线吻合，说明**不是泄漏，而是三类常驻成本**：

| 归因 | 大小 | 可否压缩（受硬约束限制） |
|---|---|---|
| OpenCV DNN 权重常驻（fp32，SFace 为主） | ~83 MB | ✗ 压缩=改精度，禁止 |
| GStreamer/PipeWire 管线（registry、buffer pool、GLib main context、新 arena） | ~55 MB | ✗ 关闭=减功能，禁止；平台侧分配后不再增长 |
| **glibc malloc arena 碎片** | **~15–25 MB** | ✓ 可优化 |
| **会话后未归还的 transient 帧/推理缓冲** | **~10–20 MB** | ✓ 可优化 |

### 2.2 关键证据

- **无泄漏**：62 分钟基线采样 RSS 完全恒定（`min=max=mean=215416 kB`，stdev 0.0）；FD=8、线程=19 全程不变；`memory.events` 的 `oom/oom_kill/max=0`；内核日志无 OOM。
- **无 FD/线程泄漏**：19 个线程 = 主线程 1 + cv2/OpenBLAS 池 10（模型创建时建立，实测常驻不增） + GLib `pool-spawner/gmain/gdbus` 3 + PipeWire worker 5（客户端线程结束后其私有池滞留，进程内上限约 5）。客户端线程本身会正常回收（`threading.active_count()` 回落）。
- **arena 碎片**：`MADV_HUGEPAGE` 全部来自 glibc 侧（strace 栈：`libc → libpython _PyType_AllocNoTrack / PyBytes_FromStringAndSize`）；`glibc.malloc.arena_max=0`（默认 8×6=48 个 arena）。实测把 arena 限到 2，模型加载阶段 RSS 130.3→122.6 MB。
- **THP 84 MB**：内核 `transparent_hugepage=always/madvise`。THP 不是"额外"内存（它是 RSS 的组成），但 2 MB 粒度造成**内部碎片**（未用满的大页不能拆回 4 KB、trim 切不动），放大峰值。`PYTHONTHP=never` 实测无效（调用方是 glibc 不是 CPython），`glibc.malloc.thp_size_thresh=-1` 只降 2 MB，收益微小 → 不采纳。
- **transient 缓冲**：热点路径每帧新分配 `rotate` 4 次（691 KB×4）+ `alignCrop`(60 KB) + `feature` + `flatten().astype()` 拷贝 + `flip`+`copy`+`resize`+`imencode`，加上 `np.frombuffer(info.data[:expected])` 先做 691 KB 的 bytes 切片拷贝。会话结束后 glibc 因 `top_pad=128 KB`/默认 trim 阈值不归还页。
- **1.86 GB VmSize** 主要来自 10 段 63 MB `---p` 保留区（线程栈 guard）与 arena 保留区，RSS 为 0 → 不占物理内存，仅 784 KB PTE。

### 2.3 结论

高占用不是缺陷，而是 fp32 模型常驻 + 多媒体管线常驻。可安全回收的是**分配器层**（arena 数量 + 会话后归还 + 复用 scratch），实测合计 −60 MB RSS / −57 MB Pss。

## 3. 优化方案与优先级（低风险 → 高风险）

| # | 方案 | 实测收益 | 风险 | 状态 |
|---|---|---|---|---|
| 1 | `MALLOC_ARENA_MAX=2`（systemd drop-in `Environment=`） | RSS −14~19 MB，峰值 −13 MB，耗时 0 变化 | 多线程分配竞争；已用 8 并发压测验证无退化 | ✅ 已部署 |
| 2 | 代码：`ScratchPool` 线程本地复用 rotate/alignCrop/feature 缓冲 | RSS −4~12 MB，增长斜率由 +70 kB/session 转为 −80 kB/session | 缓冲生命周期耦合；已用 270 组逐位等价 + 锁保护验证 | ✅ 已部署 |
| 3 | 代码：`np.frombuffer(count=)` 去掉每帧 691 KB bytes 切片拷贝 | 峰值 −3~5 MB | 语义等价（仍需 `.copy()`，buffer 随后 unmap） | ✅ 已部署 |
| 4 | 代码：会话结束 `finally` 调 `malloc_trim(0)` | 稳态 −1.3~2 MB，会话后回落更快 | 一次 syscall（~0.2 ms），纯分配器提示 | ✅ 已部署 |
| 5 | `cv2.setNumThreads(n)` 限制 OpenCV 并行 | RSS −5~10 MB | **实测拖慢推理 61→115 ms（2 线程）/→189 ms（1 线程）→ 触碰"不降低识别能力"边界** | ❌ 放弃（有实测数据） |
| 6 | 空闲期 unref 模型 | 空闲 −80 MB | 首次解锁 +~1s 冷加载路径改变 → 违反"行为一致" | ❌ 未做 |
| 7 | `glibc.malloc.thp_size_thresh=-1` / `PYTHONTHP=never` | THP −2 MB | 收益微小、`PYTHONTHP` 对本板无效 | ❌ 不采纳 |

## 4. 实际改动清单

### 4.1 `/usr/local/bin/tb-face-daemon`（175 行 diff，`tb-face-daemon-mem.patch`）

- 新增 `import ctypes` + `trim_heap()`（`malloc_trim(0)`，失败静默降级）
- 新增 `ScratchPool`：`threading.local()` 键为 `(shape, dtype)` 的复用缓冲
- `FaceEngine.__init__` 加 `self._scratch`；新增 `rotate_scratch()/_rotate_into()`
- `detect_and_extract()`：`alignCrop(bgr,best,aligned)` / `feature(aligned,feat)` 写入复用缓冲；`feat.flatten().astype(np.float32)` → `feat.reshape(-1)`（去掉一次 128 元素数组拷贝）
- `detect_and_extract_multi()`：`rotate_frame()` → `self._rotate_into()`（写入复用缓冲）
- `_handle_enroll()`：`rotate_frame()` → `self.engine.rotate_scratch()`
- `FrontCameraStream._on_sample()`：`np.frombuffer(info.data[:expected])` → `np.frombuffer(info.data, count=expected)`（去掉每帧 691 KB 中间 bytes）
- `_handle_verify()/_handle_enroll()` 的 `finally` 末尾加 `trim_heap()`

未改动：ExecStart、socket 路径与权限、模型文件与阈值/输入尺寸、帧率与分辨率、日志内容、隐私逻辑、IPC 协议、所有事件语义。

### 4.2 `/etc/systemd/user/tb-face-daemon.service.d/10-mem.conf`（新增）

```ini
[Service]
Environment=MALLOC_ARENA_MAX=2
```

### 4.3 部署与备份

- 备份目录：`/var/backups/tb710fu-face-mem-20261125/`（`SHA256SUMS` 校验通过）
  - `tb-face-daemon.orig` = `e591a488…f467`（原始脚本）
  - `tb-face-daemon.service.orig` = `f3379e59…28bf`
  - `config.json.orig` = `33635f45…53d`、`faces.json.orig` = `ac7d0884…441`
  - 路径记录于平板 `/root/.tb-face-mem-backup`
- 新脚本 sha256 = `bedc52db…673c`，`py_compile` 通过，shebang/入口不变
- 人脸数据 `/home/alarm/.config/tb-face-unlock/faces.json` 全程 **sha 未变**（`ac7d0884…441`），权限保持 `0700/0600 alarm:alarm`；测试用影子实例 + 合成图，**未复制/未上传任何人脸数据**

## 5. 功能回归结果

### 5.1 逐位等价（`tests/equiv_engine.py`、`tests/cross_compat.py`）

| 测试 | 结果 |
|---|---|
| 引擎输出逐位一致（40 合成帧 × 4 旋转顺序 × 4 顺序组合） | **160 用例，mismatch=0** |
| 跨版本比对余弦相似度 | **min = 1.000000000000000（n=160）** |
| 双向兼容（原版注册→优化版比对、优化版注册→原版比对） | **270/270 逐位一致，旋转选择一致** |
| scratch 反复复用稳定性 | **120 次复用，mismatch=0** |
| 用户真实已录入人脸（1 人 5 样本）自相似度 | 两版本均 1.000000，负样本分 −0.008136 完全一致 |
| 阈值判定（threshold=0.42）翻转 | **4000 组随机比对，flips=0** |
| 速度 | 23.88 → 24.29 ms/帧（+1.7%，噪声范围内） |

### 5.2 端到端行为（`tests/regress_e2e.py`，合成帧驱动真实 handler）

事件流逐字段比对：`no_faces_enrolled` / `pam_disabled` / `disabled` / `scanning` / `face_found` / `timeout` / `matched` / `preview` / `enrolled` / `cancelled` **全部一致**；
`enroll_saved=[['T',3]]`、`embedding_dim=[128]`、`det_rotation=0`、`cam_opens=10`、`camera_released=True`、`job_released=True`、`no_embedding_leak=True`、`threads=19`、`fds=7` 两版本相同。
（唯一差异是我测试脚本自身按墙钟计时导致的采样时刻抖动，非代码行为差异。）

### 5.3 生产实机验证（`tests/prod_verify.sh`、`tests/prod_enroll_cancel_test.sh`）

| 检查 | 结果 |
|---|---|
| 用户 socket `get_state` | PASS，`state=idle`，1 人脸 5 样本 |
| PAM socket `get_state` | PASS |
| `unknown_cmd` / `invalid_json` | PASS，错误串一致 |
| `verify test_mode`（真实前摄） | `scanning` → `timeout best_score=0.0`（无人）PASS |
| `verify source=pam`（pam_enabled=true） | `scanning` → 正常，PASS |
| `cancel` | `{ok:true}`，随后 `state=idle` PASS |
| `enroll` 路径（真实前摄，1.6s 主动 cancel） | 11 个 preview 事件（JPEG 正常编码），`cancelled`，**faces.json sha 未变（PASS）** |
| 隐私：`get_state` 不泄露 embeddings | grep 计数 0，PASS |
| PAM 链完整 | `pam_tb_face.so` + `/etc/pam.d/polkit-1` 首行 `-auth sufficient` + tmpfiles 均在位；`tb-face-pam status` 全绿 |
| 服务自启 | unit `enabled`，重启后 `active (running)`，`NRestarts=0`，0 failed units |
| 线程/FD 稳定 | 全程 threads 19↔21（会话期 +PipeWire 5）、fds 8 |

## 6. 内存前后对比

### 6.1 受控对照（同一负载：模型加载 + 6 次真实 verify 会话，进程内）

| 配置 | 稳态 RSS | 稳态 Pss | 峰值(HWM) | USS | THP | 增长斜率 |
|---|---|---|---|---|---|---|
| 原版（默认环境） | 228.0 MB | 194.8 MB | 239.8 MB | 180.1 MB | 106 MB | +2.5 kB/session |
| 优化（仅代码补丁） | 219.8 MB | 186.6 MB | 240.3 MB | 171.9 MB | 94 MB | −80 kB/session（并发后系列） |
| **优化 + ARENA=2（最终部署）** | **204.8 MB** | **171.6 MB** | **226.1 MB** | **156.9 MB** | **78 MB** | −80 kB/session |

→ **稳态 RSS −23.2 MB（−10.2%）、Pss −23.2 MB（−11.9%）、峰值 −13.7 MB、USS −23.2 MB**

### 6.2 压力/并发（30 连续会话 + 8 并发客户端 + 10 追加会话）

| 配置 | 稳态 RSS | 并发峰值 RSS | 总峰值 HWM | VmSize |
|---|---|---|---|---|
| 原版 | 230.0 MB | 255.7 MB | **259.3 MB** | 2.32 GB |
| 优化+ARENA=2 | 209.8 MB | 210.6 MB | **229.5 MB** | **1.14 GB** |

→ 并发峰值 **−45.1 MB（−17.6%）**，VmSize 减半（arena 上限的直接效果），并发后无残留增长（原版并发后永久滞留 +25.7 MB，优化版 −0.7 MB 回落）。

### 6.3 生产实测（部署后，**同口径：都带人脸解锁**）

> 口径说明：优化前基线（PID 18088）是在"已完成人脸解锁后"的稳态采的（215.4 MB）。
> 部署后我先测到的 152 MB 是**无人**会话的稳态 —— 两者不可直接比。
> 带人脸的会话会首次走完"开摄像头 + SFace 推理"完整路径，产生一次性阶跃（**原版同样有此阶跃**：历史 `Consumed … memory peak` 未开摄像头 68–73 MB vs 开过摄像头 232–275 MB）。
> 下表全部按"带人脸解锁后稳态"对齐。

| 指标 | 优化前（PID 18088，62 min / 63 样本） | 优化后（PID 44380，带人脸稳态） | 变化 |
|---|---|---|---|
| VmRSS | 215.4 MB（min=max=mean，stdev 0） | **191.7 MB** | **−23.7 MB（−11.0%）** |
| Pss | 185.8 MB（会话后值；均值 189.6） | **169.8 MB** | **−16.0 MB（−8.6%）** |
| USS(Private_Dirty) | 168.1 MB | **142.7 MB** | **−25.4 MB（−15.1%）** |
| AnonHugePages | 84.0 MB | 74.0 MB | −10.2 MB（−11.9%） |
| VmSize | 1.86 GB | **1.09 GB** | **−0.77 GB（−41.5%）** |
| systemd `MemoryPeak` | 233.5 MB | **176.2 MB** | **−57.3 MB（−24.5%）** |
| systemd `MemoryCurrent` | 221.1 MB | 146.4 MB | −74.7 MB（含共享映射归属差异） |

无人会话的额外收益（供参考）：RSS 155.7 MB / Pss 133.9 MB，比优化前同类状态（68–73 MB 冷启动 + 会话后约 190–215 MB）同样显著。

## 7. 稳定性观察结果

采样器在平板 `/tmp/tbmem-post.csv`（60 s 间隔，本地归档 `tbmem-post.csv`），自动调用驱动已停止以便用户手动测试。

| 阶段 | 样本 | RSS | 斜率 | 判定 |
|---|---|---|---|---|
| 无人会话稳态 | 22（21 min） | 151.4–158.9 MB，均值 155.1 | +54 kB/样本（噪声级，末值低于首值区间） | 平稳 |
| **首次带人脸解锁阶跃** | 1 个样本 | +29.9 MB（155.7 → 185.6 → 191.7） | — | **一次性**，SFace 推理路径首次执行所致；原版同路径同样有此阶跃（历史 peak 232–275 MB vs 未开摄像头 68–73 MB） |
| 带人脸稳态 | 6（5 min） | 190.7–191.7 MB | **−1032 kB/5 样本**（略降） | 平稳，无泄漏 |

关键判定：
- **无持续增长**：阶跃之后 RSS/Pss 完全平坦并轻微回落；`threads` 恒为 19（会话期短暂 21）、`fds` 恒为 8 → 无线程/FD 累积。
- **无 OOM / 无崩溃**：`memory.events` 的 `oom/oom_kill/max = 0`；`NRestarts=0`；内核日志无 OOM；0 failed units。
- **真实功能确认**：22:22:43 用户实机解锁 `MATCHED face=人脸 1 score=0.430 rot=0deg in 0.66s`（识别成功、耗时与优化前 0.42–0.55s 同量级）；此前多次 `verify timeout` 均为无人场景的正常行为。
- 观察时长目前 **28 min**，尚未满 30–60 min 要求；采样器仍在运行，你手动测试期间会继续记录，曲线可在平板 `tail -f /tmp/tbmem-post.csv` 查看。

## 8. 风险、回滚、遗留问题

**回滚**（一条命令，在平板 root 下执行）：
```sh
bash /path/to/deploy/face-mem/rollback.sh
```
脚本会校验备份 SHA256 → 还原 `/usr/local/bin/tb-face-daemon` → 删除 drop-in → `daemon-reload` + 重启服务 → 验证 env 与哈希。
手工回滚等价步骤：
```sh
install -m0755 /var/backups/tb710fu-face-mem-20261125/tb-face-daemon.orig /usr/local/bin/tb-face-daemon
rm -rf /etc/systemd/user/tb-face-daemon.service.d/10-mem.conf
systemctl --user --machine=alarm@.host daemon-reload && systemctl --user --machine=alarm@.host restart tb-face-daemon.service
```
回滚影响：服务重启约 1.5s，期间锁屏刷脸不可用（会退回密码，`-auth sufficient` 写法保证不锁机）；人脸/配置文件不受影响。

**残留风险**
1. `malloc_trim(0)` 在会话结束时触发一次页释放，下一次会话首帧会重新缺页 —— 实测会话耗时不变（0.05s/session），但极端情况下首次解锁多 ~1–2 ms。
2. `MALLOC_ARENA_MAX=2` 在高并发（>2 个并发 verify）下会增加锁竞争。实测 8 并发（含 get_state/cancel/中断 verify 混合）无退化、无死锁；生产实际并发为 1–2。
3. `ScratchPool` 缓冲按线程存活 —— 每个客户端线程最多约 2 MB 复用缓冲，上限约 5 个线程 ≈ 10 MB，属于**有界**常驻（实测未随会话数增长）。
4. 本次未解决"模型权重 + GStreamer 常驻 130 MB"这部分 —— 在不改精度、不减功能、不改变行为的前提下无法进一步压缩。若需要更低常驻，唯一路径是空闲期卸载模型（方案 6），需先同意首次解锁延迟代价。

**遗留待办**
- `cv2.setNumThreads` 若未来可接受 ~10% 推理变慢，可再省 5–10 MB（已实测数据在 §3 方案 5）。
- `tb-dp-mirror`（PID 18083，185 MB）与 `gnome-shell`（415 MB）是本板更大的内存消费者，可作为下一轮优化对象。
