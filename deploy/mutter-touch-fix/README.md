# mutter-touch-fix：gnome-shell 触摸激活窗口时 SIGSEGV 崩溃修复

2026-11-20。用户报告 gnome-shell 反复崩溃重启（11-19 12:29 / 19:39、11-19 23:39、
11-20 06:53）。

## 根因（core + 反汇编 + 上游源码比对，全链实锤）

11-20 06:53 的 core（pid 104682，SIGSEGV SEGV_MAPERR）：

```
#0  libmutter +0x26b884   ← touch_can_grab_surface：ldr x2,[x2]（x2=focus_surface=NULL）
#1  libmutter +0x26cf50   ← meta_wayland_touch_find_grab_sequence（g_hash_table_iter）
#2  libmutter +0x258ac0   ← meta_wayland_seat_get_grab_info
#3  libmutter +0x22c0d0   ← xdg_activation_v1.activate handler（impl 表 0x3d4848[2]）
#4  libffi → wl_closure_invoke → wl_event_loop_dispatch
```

调用链：**点击 dock/应用网格图标激活已运行的窗口** → GNOME Shell 用该次触摸的
输入 serial（core 里 =810）发 `xdg_activation.activate` → `token_can_activate` →
keyboard/pointer 校验不过 → `meta_wayland_seat_get_grab_info` →
`meta_wayland_touch_find_grab_sequence` 遍历 touch->touches 哈希表，命中
`slot_serial == 810` 的条目 → `touch_can_grab_surface(touch_info, surface)` 里
`touch_info->focus_surface->surface` 解引用 **NULL focus_surface** → 崩溃。

core 里崩溃的 `MetaWaylandTouchInfo`：slot 0、slot_serial=0x32a(810)、
start (134.5, 55.9) → (59, 19) —— 正是**左侧 dock 区域的一次触摸**；
focus_surface=NULL。

NULL 从哪来：mutter 51.x 的 `meta_wayland_touch_cancel` 会把哈希表里每个条目的
focus_surface 清空（g_clear_pointer）但**不删除条目**；条目里 slot_serial 保留。
之后任何客户端拿这条被取消触摸的 serial 去 activate 就中招。

上游 mutter main 已修（`touch_can_grab_surface` 开头加
`if (!touch_info->focus_surface) return FALSE;`）；51.0/51.1 没有。本包 = 该
一行修复的二进制回移。

## 补丁设计（mutter 51.1-1，/usr/lib/libmutter-51.so.0.0.0）

`touch_can_grab_surface` 入口 0x26b880 前 12 字节是 3 条 nop 填充——紧跟
`blr _Unwind_Resume`（不可返回），且全代码段 B/BL/B.cond/CBZ/TBZ 目标扫描
确认**无任何跳转或引用落入**，可安全用作跳板：

```
0x26b874: cbz x2, 0x26b930   ← focus_surface==NULL → return FALSE（上游语义）
0x26b878: ldr x2, [x2]       ← focus_surface->surface
0x26b87c: b   0x26b888       ← 回原流程
0x26b880: ldr x2, [x0]       ← 函数入口（不变）
0x26b884: b   0x26b874       ← 原 ldr x2,[x2] 改为跳入跳板
0x26b888: cmp x2, x1 …       ← 不变
```

## 注意

- **只对 mutter 51.1-1 有效**（整文件 sha256 锁定在 install.sh）。mutter 升级
  会同时覆盖补丁并使 hash 校验失败拒绝执行——升级后需按新版本重新定位偏移。
- 打补丁后**注销重登**（或重启）生效；运行中的 gnome-shell 映射的是旧页。
- 11-19 23:39 那次消失无 core（journal 当时被 Awinic 功放 reg_dump + KMS 调试
  日志刷屏），机制上同链路，本补丁一并覆盖。
- 顺带发现：KMS 调试日志与 Awinic aw_dev_reg_dump 在不停刷 journal，量很大
  （性能与取证噪音），与本崩溃无关，未处理。

## 相关

- `deploy/shell-watch`（崩溃取证守护，本轮提供的「消失前 1.0s 深查正常」 +
  崩溃时间戳）。
- `deploy/touch-gestures`（已卸载）当年研究过 mutter 触摸事件广播路径。
- core 取证产物（工作区外）：/tmp/tb-crash-20261120（core.dump、libmutter 原件、
  patched 验证件）。
