# TB710FU 快捷设置「自动亮度」开关

在 GNOME 快捷设置网格里加一个自动亮度开关，位置在**手电筒那一行的正下方**（整行宽）。

## 它到底控制什么

开关直接 GSettings 双向绑定：

```
org.gnome.settings-daemon.plugins.power  →  ambient-enabled
```

就是「设置 → 电源 → 节能 → 自动屏幕亮度」那个开关，也是 `tb-als@tb710fu`
扩展里读的那个键。所以：

- 快捷设置里勾上 = 设置面板里也勾上（同一个键，不存在两份状态）
- 关掉 = `tb-als` 停止按环境光改亮度（背光保持当前值不动）
- 打开 = `tb-als` 进入快速追赶，约 0.5~1s 平滑到目标亮度

不需要额外 daemon、D-Bus 服务或 polkit 授权，纯 UI + 一个 GSettings 绑定。

## 实测证据

**位置**（shell 内读真实 `.quick-settings-grid`，`nColumns=2`）：

```
r6c1 span=1  RotationToggle "自动旋转"
r7c0 span=1  TorchToggle    "手电筒"
r8c0 span=2  AlsToggle      "自动亮度"     ← 正下方、整行
r9c0 span=1  QuickMenuToggle "投屏模式"
```

**功能**（关闭态背光 8 次采样，每 2 秒一次）：`2539 / 2539 / 2539 / 2539 / 2539 / 2539 / 2539 / 2539`
—— 完全不动，自动调节确实停用。

**恢复**（设回 true 后）：`tb-als: ambient-enabled=true` 与 `[user/fast] lux=125.6 -> 61.9%`
出现在日志里，调节恢复。

**零报错**：本次 shell 启动后本扩展无 `JS ERROR`、无 `placement failed`。

## 尺寸：和其他按钮一样大（span 1）

网格里所有按钮都是 `span=1`（半行宽，176×48）。手电筒也是。自动亮度如果做成
`span=2` 会横跨整行、比谁都大，用户明确要求对齐成一样大。

**实测最终布局**（平板 shell 内读真实网格）：

```
r8c0 span=1 wh=176x48  手电筒
r8c1 span=1 wh=176x48  投屏模式
r9c0 span=1 wh=176x48  自动亮度     ← 手电筒正下方、同列、同宽
```

## 位置约束（2 列流式布局的物理限制）

网格固定 2 列（`js/ui/panel.js: N_QUICK_SETTINGS_COLUMNS = 2`），布局按 child 顺序
流式填格（`js/ui/quickSettings.js: QuickSettingsLayout._getRows`）。三种情形：

| 手电筒位置 | 自动亮度落点 | 说明 |
|---|---|---|
| 左列、下面还有按钮 | **正下方同列** | 用户实拍的情形，最理想 |
| 左列、是最后一行 | 同行右边那格 | 下面没格子了，流式布局会填进右侧空格 |
| 右列、是最后一格 | 下一行行首 | 下面没格子；**不能**插它前面（会把**手电筒自己**推走） |

第三种要特别小心：想在它左边那格插队，`insertItemBefore` 会把后面所有 actor
顺序推后一位 —— 手电筒自己就换行了。所以只能追加。

## 踩过的两个坑（都写进代码注释了）

1. **`column-span` 必须用 `get_child_meta()` 读**
   `layout_manager.child_get_property(grid, child, 'column-span')` 读不出来，永远
   返回默认值 1。于是 2 格宽按钮被算成 1 格，行号全错，位置判断失效，还导致
   重复摆放抖动。正确写法与 shell 自己的 `_getColSpan` 一致：
   `const {columnSpan} = lm.get_child_meta(container, child)`

2. **"在手电筒下面"不能靠插在它后面一格**
   2 列布局里，手电筒在左列时「它后面一格」是同一行右边，不是下面。必须精确算目标
   格号再往那个格子的 actor 前面插。

3. **自己的位置会影响别人的位置**
   `insertItemBefore` 在目标之前插入等于把后面所有 actor 推后一位。所以：
   - 计算前先把自己摘下来，用「没有我」的网格算锚点（否则 start 整体偏一格）
   - 更不能插到手电筒前面去「抢」左边那格 —— 那会把手电筒自己推到下一行

4. **定时器回调里异常要自己兜住**
   最初只把「放置」那段包在 `try` 里，`cols` 的定义在 `try` 外，一个 `ReferenceError`
   直接冒到主循环，每次排程都刷一条 JS ERROR。现在整个方法体都在 `try` 里。

## 文件

```
install.sh                      # root 运行，装到 /usr/share/gnome-shell/extensions/
tb-als-toggle@tb710fu/
  metadata.json                 # uuid / shell-version 51 / session-modes: user
  extension.js                  # 全部逻辑（约 270 行，含详细注释）
  icons/als-auto-symbolic.svg   # 自绘：太阳 + 循环箭头（= 自动）
tests/
  test-extension.mjs            # mock 环境真实 enable()/disable()，覆盖 4 种手电筒位置
  test-layout.mjs               # 网格换行算法与 shell 源码逐例对照
```

## 安装

```bash
bash install.sh                      # 装到 /usr/share（推荐）
TARGET_USER=alarm bash install.sh    # 或装到指定用户目录
```

装完**必须重启 shell**才生效 —— GNOME Shell 只在启动时扫描扩展目录：

```bash
systemctl restart gdm      # 或整机重启
gnome-extensions info tb-als-toggle@tb710fu
```

## 验证

```bash
# 仓库内（不需要平板）
node tests/test-layout.mjs
node tests/test-extension.mjs

# 平板上
journalctl -b -o cat _COMM=gnome-shell | grep tb-als-toggle
# 期望：tb-als-toggle: placed at row N col 0 span 2 (torch row N-1, torch=found)
```

## 图标

自绘 `als-auto-symbolic.svg`：太阳缩在左上只留 3 道光芒，右下角一道 300° 循环弧加
箭头。刻意避开系统 `display-brightness-symbolic` 的造型（那是屏幕亮度滑块的图标，
会和下面的亮度条撞脸）。全部用 `currentColor`，深浅主题自动反色。

16px 下实测仍是「点 + 弧」两个可辨元素。**选中态不需要第二个图标** —— 主题里
`.quick-toggle:checked` 会切到系统强调色背景，视觉上已经分得很清楚。

## 卸载

```bash
rm -rf /usr/share/gnome-shell/extensions/tb-als-toggle@tb710fu
# 从 enabled-extensions 里去掉 uuid（或 gnome-extensions disable 后重启 shell）
```

不影响 `tb-als@tb710fu`、`torch@tb710fu` 或任何系统配置。
