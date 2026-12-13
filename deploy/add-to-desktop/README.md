# add-to-desktop：应用图标菜单「添加到桌面 / 从桌面移除」

2026-11-19。用户需求："应用列表里的程序拖拽到桌面形成快捷方式"。

## 结论：拖拽这条路机制上不存在（不是 bug，无法"修"）

按排查顺序记下证据，别再重走：

1. **DING（桌面图标扩展，51.4.0-1，包名 `gnome-shell-extension-desktop-icons-ng`）没有
   这个功能**：`app/desktopManager.js onDragDataReceived` 只认三种载荷——
   `x-special/ding-icon-list`（DING 自己图标移动）、`x-special/gnome-icon-list` /
   `text/uri-list`（文件）、`text/plain`（存成文本/URL 文件）。全部代码 grep 不到
   "launcher"。上游 GNOME / DING 也都没有（官方建议就是手动拷 .desktop）。
2. **GNOME Shell 51 的拖拽出不了 shell 进程**：`js/ui/dnd.js`（libshell gresource）
   是纯合成器内部 Clutter DND——没有 mime 载荷、没有 `Gdk.ContentProvider`、没有
   跨进程数据源，落点只找 shell 自己 actor 的 `_delegate.acceptDrop`。Nautilus→桌面
   的拖拽能工作是因为那是 GTK 应用走真正的 Wayland DND，mutter 才有桥；shell 自己
   发起的 DND 根本不产生这个桥能用的数据源。
3. **总览全屏，桌面不可见**：拖动应用图标期间没有"拖到桌面上"这个动作时刻。
4. DING 51.x 是**原生 Wayland 客户端**（Xwayland 窗口表里只有 mutter guard window），
   连 X11 XDND 桥都不适用。

要把拖拽做通 = 重写 shell 拖拽子系统让 shell DND 发真实 Wayland DND + 改 DING 接收
载荷 + 解决总览期间桌面不可见的 UX。不值得。

## 落地方案：菜单开关（本包）

桌面快捷方式的真实载体：**把应用的 `.desktop` 拷进 `~/桌面`，DING 自动渲染成启动器**
（验证：`cp /usr/share/applications/org.gnome.Nautilus.desktop ~/桌面/`，图标即出现）。

扩展 monkey-patch `AppMenu.prototype.setApp` / `open`（shell 51 的 AppMenu，
`js/ui/appMenu.js`），在菜单「固定到快速启动」后面懒创建一个 `PopupMenuItem`：

- `~/桌面` 没有同名 `.desktop` → **添加到桌面**：`Gio.File.copy` 源文件过去
- 已有 → **从桌面移除**：`GLib.unlink`
- 应用没有 `.desktop` 源文件（罕见）→ 该项隐藏

`setApp` 只在菜单**首次创建**时被调用（`AppIcon.popupMenu()` 里 `if (!this._menu)`
块），所以文案刷新挂在 `open` 上，保证网格/Dock 两个入口互改后状态不过期。
disable() 恢复原方法。

影响范围：所有用 `AppMenu` 的入口——应用网格长按/右键、Dock 图标右键。
菜单结构（51）：打开窗口区 / 桌面动作区 / GPU 项 / 固定到快速启动 / **【本项】** /
应用详情 / 退出。

## 注意

- **装完必须注销重登**：shell 启动才扫描扩展目录（`gnome-extensions` 注册表是启动
  快照，ERROR 状态不重试）。install.sh 会检查运行中 shell 是否已认识扩展。
- 判别器：`gsettings get org.gnome.shell disable-user-extensions` 必须是 false，
  否则所有扩展全失效（总闸教训）。
- 中文文案按 `GLib.get_language_names()` 是否含 zh 选（没有单独 gettext 域）。
- 已打开的菜单在 disable() 后保持原样直到关闭，属预期。
- DING 渲染的是 `~/桌面/<app-id>.desktop`，图标/名称由该 .desktop 内容决定；
  手动删除即从桌面消失。

## 调试

```sh
# 扩展状态（1=ACTIVE 2=ERROR）
sudo -u alarm env DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus \
    gdbus call --session -d org.gnome.Shell.Extensions \
    -o /org/gnome/Shell/Extensions \
    -m org.gnome.Shell.Extensions.GetExtensionInfo add-to-desktop@tb710fu.local

# 扩展报错看这里
journalctl -b | grep -A5 "add-to-desktop"

# Shell 51 的 JS 在 libshell gresource 段，挖法：
# objcopy -O binary --only-section=.gresource.shell_js_resources \
#   /usr/lib/gnome-shell/libshell-51.so /tmp/shelljs.gresource
# 再用 python Gio.Resource.load 解出各 js（deploy/diagnostics 里无现成脚本，
# 本次用的是一次性 /tmp/extract_shelljs.py，思路见本 README 上一版提交记录）
```

## 相关

- memory `tb710fu-gnome-ubuntu-layout`（DING 配置）、`tb710fu-gnome-extensions-all-off`
  （总闸）、`tb710fu-app-grid-icon-size`（同为 shell 扩展形态的包）。
