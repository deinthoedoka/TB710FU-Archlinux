# libgvc.so null-deref 补丁（TB710FU）

修 gnome-shell 在本机反复崩溃的问题。**崩溃是确定性的，不是偶发。**

## 现象

gnome-shell 在登录后约 1 秒 SIGSEGV，栈顶永远是同一个位置：

```
Signal: 11 (SEGV) si_code: SEGV_MAPERR
#0  libgvc.so + 0xcaf8
#1  libpulse.so.0 + 0x1e0e8
#2  libpulsecommon-17.0.so + 0x47060
#3  pa_pdispatch_run
...
#11 meta_context_run_main_loop (libmutter-51.so.0)
```

后果是 GNOME 的崩溃保护（`org.gnome.Shell-disable-extensions.service`）
把 `disable-user-extensions` 置为 `true`，**所有扩展全部关闭** ——
表现就是「侧边栏（dash-to-dock）突然消失」「自动亮度不工作」。

2026-11-24 当天崩了 2 次（12:06:45、12:36:42），两次栈完全一致。

## 根因

libgvc 在 `update_card()` 里调用：

```c
gvc_mixer_card_set_profile (card, info->active_profile->name);
```

没有检查 `info->active_profile` 是否为 NULL。而 libpulse 的文档明确写了
`pa_card_info.active_profile` **可以为 NULL**，PipeWire 的 pulse 兼容层在
设备还在初始化时就会这样上报。

**本机 100% 触发**：平板没有耳机孔，`output:stereo-fallback` 因为
`analog-output-headphones` 端口不可用而整体 `available: no`，只剩 `pro-audio`
可用。PipeWire 上报 pro-audio 时 `n_sinks` 与实际 sink 数不一致：

```
mod.protocol-pulse: card 50 port 0 profiles inconsistent (0 < 1)
```

同一次回调里 `active_profile` 也是 NULL → 解引用 → 段错误。

反汇编确认（`libgvc.so`）：

```
caf8:  f9400021   ldr  x1, [x1]     ; x1 = active_profile->name  <-- 崩这里
```

前面没有任何判空分支。

## 上游修复

[linuxmint/cinnamon-desktop#280](https://github.com/linuxmint/cinnamon-desktop/pull/280)
（2026-11-02 合并）就是两处判空：

```diff
-  is_default = (g_strcmp0 (pi.name, info->active_profile->name) == 0);
+  is_default = (info->active_profile != NULL &&
+                g_strcmp0 (pi.name, info->active_profile->name) == 0);

-  gvc_mixer_card_set_profile (card, info->active_profile->name);
+  if (info->active_profile != NULL)
+          gvc_mixer_card_set_profile (card, info->active_profile->name);
```

Arch 的 `gnome-shell 1:51.1-1` 构建于 **2026-10-15**，早于该修复，所以没带上。

## 补丁内容

只动 `update_card` 里调 `set_profile` 那一小段，ARM64，改 6 条指令中的 5 条：

```asm
; 原
cae8:  ldr  x1, [x27, #48]      ; x1 = info->active_profile
caec:  mov  x0, x19             ; x0 = card
caf0:  adrp x2, 0x3f000
caf4:  ldr  x2, [x2, #2328]     ; x2 = gvc_mixer_card_set_profile (via GOT)
caf8:  ldr  x1, [x1]            ; x1 = active_profile->name   <-- 崩
cafc:  blr  x2
cb00:  cbnz w21, 0xd7c8         ; if (is_new) ...

; 补丁后
cae8:  ldr  x1, [x27, #48]      ; 不变
caec:  cbz  x1, 0xcb04          ; ★ active_profile == NULL -> 跳过调用
caf0:  mov  x0, x19
caf4:  ldr  x1, [x1]            ; 安全：x1 已确认非空
caf8:  bl   0x91e8              ; ★ 直接 bl 本库内的 set_profile
cafc:  nop
cb00:  cbnz w21, 0xd7c8         ; 不变
```

**关键点**：`gvc_mixer_card_set_profile` 是本库导出的函数（`0x91e8`），
同一 `.text` 段内，26 位相对 `bl` 直接可达，不需要经过 GOT ——
正好省出两条指令的空间放 `cbz`（否则 7 条指令塞不进 6 个槽位）。

`0xcb04` 是安全的跳转目标：`cbnz` 的 `0xd7c8` 分支最后一条是 `b cb04`，
所以两条路径都汇合到 `cb04`。

## 验证

| 检查项 | 结果 |
|---|---|
| 只改 19 字节，全在 `0xcaec..0xcaff` | ✓ |
| ELF 结构 / 符号表 / 重定位表 | 与原始完全一致 ✓ |
| `bl` 偏移指向 `0x91e8`（同段内） | ✓ |
| `cbz` 偏移指向 `0xcb04` | ✓ |
| `dlopen` 加载 + `dlsym` 解析 | ✓ |
| **整机重启（原本必崩场景）** | 无崩溃 ✓ |
| 反复切 card profile ×5 | shell PID 不变 ✓ |
| 重启 wireplumber / pipewire | 无崩溃 ✓ |
| 90 秒 / 9 轮音频扰动 | shell PID 不变，0 崩溃，0 警告 ✓ |

## 用法

```sh
tb-libgvc-patch-apply --status   # 查看状态
tb-libgvc-patch-apply            # 应用（幂等）
tb-libgvc-patch-apply --revert   # 还原（从备份）
tb-libgvc-patch-apply --quiet    # 静默（pacman hook 用）
```

安装位置：

| 文件 | 作用 |
|---|---|
| `/usr/local/lib/tb/mklibgvc.py` | 补丁生成器 |
| `/usr/local/lib/tb/libgvc-patch-apply` | 应用/还原/查询 |
| `/etc/pacman.d/hooks/99-tb-libgvc-patch.hook` | gnome-shell 升级后自动重打 |
| `/var/lib/tb/libgvc-patch/libgvc.so.orig-*` | 原版备份 |

## 注意事项

- **`pacman -Syu` 升级 gnome-shell 后**：hook 会自动重打。但如果上游
  `gnome-shell` 版本里 `update_card` 的代码位置变了，`mklibgvc.py` 会
  因「指令与预期不符」而拒绝打补丁并报错——**这是有意为之**，此时需要重新
  分析新版二进制，不要盲目强制。若新版本已含上游修复，`mklibgvc.py`
  不会误伤（它会检测到 `0xcaf8` 处不是 `ldr x1,[x1]` 就退出）。
- **重启 gnome-shell / 重新登录后生效**。补丁安装后当前进程仍用旧映射。
- 还原：`tb-libgvc-patch-apply --revert`，或 `pacman -S gnome-shell` 重装。
- 这是**对发行版文件的篡改**。如果将来 Arch 的 gnome-shell 更新到含
  上游修复的版本，建议先 `--revert` 再升级，然后确认
  `mklibgvc.py` 报告「已是补丁版」还是「拒绝打补丁」。

## 相关

- 报告：`reports/tb710fu-gnome-shell-crash-gvc-20261124.md`
- 相关会话内排查记录：`~/.config/alma/memory/2026-11-24.md`
- 上游 issue：[cinnamon-desktop#279](https://github.com/linuxmint/cinnamon-desktop/issues/279)
- 上游 PR：[cinnamon-desktop#280](https://github.com/linuxmint/cinnamon-desktop/pull/280)
