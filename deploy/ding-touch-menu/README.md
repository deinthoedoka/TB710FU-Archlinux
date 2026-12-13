# ding-touch-menu：DING 桌面触摸长按 = 右键菜单

2026-11-19。用户反馈"桌面长按不弹出菜单栏"。

## 根因

DING（`gnome-shell-extension-desktop-icons-ng` 51.4.0-1）**全部代码没有任何
`GestureLongPress`**（grep 实锤），菜单只挂在 `Gtk.GestureClick` 的 button=3 上。
纯触摸设备（本平板）没有右键 → 桌面空白区和图标都无任何途径弹菜单。
上游没有这个功能；Nautilus 自己实现了长按，DING 没跟。

## 修法

给两个文件各加一个 `Gtk.GestureLongPress`（`touch_only = true`，
`PropagationPhase.BUBBLE`），触发时调用与 button=3 完全相同的处理函数：

- `desktopIconItem.js`（构造函数里 menu controller 之后）→ `_doButtonThreePressed(controller, 1, x, y)`
- `desktopGrid.js`（空白区，menu controller 之后）→ `desktopManager.onPressRightButton(controller, x, y, this._container)`

`onPressRightButton(controller, x, y, grid)` 只用 x/y（desktopManager.js:608），
`_doButtonThreePressed` 里的 `controller.set_state()` 对 LongPress 手势同样合法。

与拖拽的竞争：图标的拖拽源是 `Gtk.DragSource`（desktopIconItem.js:422）。按住不动
→ LongPress 赢（GTK 对同一 widget 的手势竞争仲裁）；手指移动 → 拖拽，长按被取消。
和 Nautilus 的长按实现同理。

## 注意

- **直接替换 Arch 包的两个 JS 文件**（DING 的 JS 是磁盘上的真实文件，不在
  gresource 里）。DING 升级（含 GNOME 52 换版）会覆盖补丁——JS 无版本兼容层，
  届时按新源码重打；原件备份在 `/var/backups/tb710fu-ding-touch/`。
- **注销重登生效**：DING 是 shell 登录时拉起的 gjs 进程
  （`gjs -m .../app/ding.js`）。
- 长按默认延迟 0.5s（GTK 默认值）。
- 语法校验用 `gjs -m`：裸 gjs 没有 shell 资源，`ImportError` 属预期；
  只有 `SyntaxError` 才是真错。

## 相关

- `deploy/add-to-desktop`（同一轮需求：应用图标菜单「添加到桌面」，其 v2 补
  执行位 + `metadata::trusted` 才能让 DING 显示图标并允许启动）。
- DING 对 `.desktop` 的信任链：`fileItem.js:981 trustedDesktopFile` =
  解析合法 + `access::can-execute` + `metadata::trusted` + 非他人可写；
  不满足时无应用图标（emblem-unreadable），双击报
  `Invalid Permissions on Desktop File`（中文界面「桌面文件权限无效」）。
