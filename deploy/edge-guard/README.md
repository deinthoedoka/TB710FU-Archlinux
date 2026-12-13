# TB710FU 触摸屏边缘防误触（deploy/edge-guard）

解决平板双手握持时手掌/拇指误触屏幕边缘的问题，并原生集成至 **GNOME 设置 → 显示器 → 边缘防误触**。

## 架构

1. **`tb-edge-guard`**（`/usr/local/bin/tb-edge-guard`，系统级 systemd 服务）：
   - 通过 `EVIOCGRAB` 独占物理触摸屏 `NVTCapacitiveTouchScreen`，过滤后再经 `/dev/uinput` 输出虚拟触摸屏 `TB710FU TouchScreen`（`INPUT_PROP_DIRECT`、保持 32000×20000 原生分辨率与 10 点触控）。
   - **不影响手写笔**：不抓取 `NVTCapacitivePen`。
   - **断电/退出安全**：守护进程退出或异常时内核自动释放 `EVIOCGRAB`，立即回退到物理触摸屏，不会断触。
   - **三种模式**：
     - `block_tap`（标准屏蔽，默认）：拦截误触区内的点击与握持，允许从边缘向屏幕内滑动（滑出误触区 +2mm 自动放行）。
     - `strict`（严格屏蔽）：完全拦截误触区起始的一切触控（含滑动）。
     - `smart`（智能放行）：拦截握持（>220ms）、大面积手掌接触以及多指搭边，允许单指快速轻点（抬起瞬间回放干净点击）与边缘向内滑动。
   - 配置文件持久化于 `/etc/tb-edge-guard/config.json`，实时 IPC 套接字位于 `/run/tb-edge-guard/control.sock`。

2. **`tb-edge-orient`**（`/usr/local/bin/tb-edge-orient`，用户级 systemd 服务）：
   - 监听 `org.gnome.Mutter.DisplayConfig` 的 `MonitorsChanged` 信号（尊重旋转锁定），实时将屏幕方向 `transform`（0..3）同步到 `tb-edge-guard`。

3. **`libtb-settings-edge.so`**（`/usr/local/lib/libtb-settings-edge.so`）：
   - 通过 `/usr/local/bin/gnome-control-center` 动态加载全部 `/usr/local/lib/libtb-settings-*.so` 插件（与 `libtb-settings-face.so` 通过 `RTLD_NEXT` 链式共存）。
   - 注入到 **设置 → 显示器**，提供总开关、可视化示意图、三种模式切换、快速预设、左右/上下或四边独立毫米滑块、跟随旋转开关，以及**全屏 1:1 实时预览与校准**（订阅守护进程实时触控流，以红圈标出被拦截的边缘误触、绿圈标出正常触控）。

## 安装与卸载

在平板上以 root 运行：

```bash
chmod +x install.sh uninstall.sh
./install.sh
```

卸载：

```bash
./uninstall.sh
```
