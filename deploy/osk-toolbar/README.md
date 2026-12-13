# TB710FU 虚拟键盘编辑工具条

GNOME Shell 51 扩展 `tb-osk-toolbar@tb710fu.local`：在**屏幕键盘（OSK）上方**加一行
按钮，平板没有物理键盘时不用再外接键盘做编辑动作。

```
┌───────────────────────────────────────────────┐
│ 全选  剪切  复制  粘贴  剪贴板  撤销  重做  返回 │  ← 新增（键盘顶部）
├───────────────────────────────────────────────┤
│                  GNOME 虚拟键盘                │
└───────────────────────────────────────────────┘
```

## 每个按钮做什么

| 按钮 | 动作 | 实现 |
|---|---|---|
| 全选 | `Ctrl+A` | 虚拟键盘设备发键 |
| 剪切 | `Ctrl+X`（随后把剪贴板抓进历史） | 同上 |
| 复制 | `Ctrl+C`（随后把剪贴板抓进历史） | 同上 |
| 粘贴 | `Ctrl+V` | 同上 |
| 剪贴板 | 弹出**历史列表**，点一条 = 设为剪贴板并粘贴 | St.Clipboard + `Ctrl+V` |
| 撤销 | `Ctrl+Z` | 同上 |
| 重做 | `Ctrl+Shift+Z` | 同上 |
| 返回 | `Alt+←` | 同上 |

按键注入走 `Clutter.VirtualInputDevice`（`seat.create_virtual_device(KEYBOARD_DEVICE)`
+ `notify_keyval`），和 shell 自己 OSK 的 Shift/Ctrl 是同一条通路，不需要 root、
不需要 uinput、不需要 D-Bus 助手。

## 剪贴板历史

- 内存里保存最近 **20** 条文本（去重，同一内容复用会提到最前），**不落盘**，注销即清空。
- 来源：① 点「复制」「剪切」后 0.4 s 抓一次；② OSK 显示期间每 2 s 读一次当前剪贴板
  （`St.Clipboard.get_text`，异步回调，不会卡 compositor）。
- 面板里「清空」清空历史；点任意一条 = 写回剪贴板 + 发 `Ctrl+V`。
- 单条上限 4000 字符；面板里只显示前 200 字符（单行省略）。

## 布局做法（为什么键区不会变小）

`Main.keyboard.keyboardActor` 是竖排 `St.BoxLayout`（建议条 + 键区），高度由
`Keyboard._relayout()` 固定为屏幕高度的 1/3（横屏）或 1/4（竖屏）。扩展把工具条插成
它的**第一个子节点**，并**包了一层 `_relayout()`**：shell 算完高度后，把工具条这
一行的高度加回去。

为什么必须包 `_relayout` 而不是事后改高度：`_open()` 的顺序是
`_relayout()` → `_animateShow()`，后者把 `translation_y` 缓动到 `-height`。事后改
`height` 会让键盘整体下移、最后一排键滑出屏幕；在 `_relayout` 里面改，缓动目标、
input-panel group 的范围、Chrome 让出的工作区三者天然一致。

结果：**键区保持原尺寸**，键盘整体比默认高出一行，工具条就在键区正上方，不会挡
应用内容，也不动 shell 的动画逻辑。

## 键盘高度（可调，即时生效）

`keyboard-scale`（gsettings，double，0.6–1.6，默认 1.0）：

```sh
# 默认：shell 原本的高度 + 工具条一行（键区原尺寸）
gsettings set org.gnome.shell.extensions.tb-osk-toolbar keyboard-scale 1.0
# 再高 20%（上限仍是屏幕高度的一半）
gsettings set org.gnome.shell.extensions.tb-osk-toolbar keyboard-scale 1.2
# 想小一点
gsettings set org.gnome.shell.extensions.tb-osk-toolbar keyboard-scale 0.9
```

扩展监听这个键，改完**立刻**按新比例重排（不用注销）。上限 `monitor.height / 2`。



## 安装

```sh
./install.sh              # root，在平板上；幂等；旧文件备份到
                          # /var/backups/tb710fu-osk-toolbar/<ts>/
DRY_RUN=1 ./install.sh    # 只打印动作
```

装完**必须注销重登**（扩展目录只在 shell 启动时扫描）。重登时如果撞上黑屏，
`tb-display-watch` 会照常 ~5 s 自动治愈。

## 验证

```sh
# 扩展是否加载（重登后）
setpriv --reuid=1000 --regid=1000 --clear-groups env HOME=/home/alarm USER=alarm \
  XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus \
  gnome-extensions info tb-osk-toolbar@tb710fu.local

# 有没有 JS 报错
journalctl -b _COMM=gnome-shell | grep -i tb-osk-toolbar
```

点一个输入框（如「设置」里的搜索框）弹出键盘，键盘最上一行就是按钮。

## 卸载

```sh
rm -rf /usr/share/gnome-shell/extensions/tb-osk-toolbar@tb710fu.local
# 再把它从 enabled-extensions 里去掉，然后注销重登
```

## 已知限制

- **X11 应用（Steam 等）根本收不到 OSK**（mutter 51 没有 XIM/Xwayland IME 桥），
  所以那里也不会有这行按钮——和 OSK 本身同样的边界。
- 「撤销/重做」用标准 `Ctrl+Z` / `Ctrl+Shift+Z`；少数应用只认 `Ctrl+Y`，不会生效。
- 「返回」是 `Alt+←`（浏览器/文件管理器/部分应用的后退），不是 Android 的返回键。
- 剪贴板历史在 OSK 显示期间才采集，OSK 收起时在别处复制的内容，下次弹出键盘时会
  作为「当前剪贴板」被抓到（但不会补回更早的条目）。
- 改 `extension.js` 后同样要注销重登；改 `stylesheet.css` 也一样（主题只在 enable 时加载）。

## 文件

| 路径 | 说明 |
|---|---|
| `files/.../metadata.json` | 扩展元数据（uuid、settings-schema、shell-version 51、仅 user 会话） |
| `files/.../extension.js` | 全部逻辑（工具条、高度补回、按键注入、剪贴板历史、面板） |
| `files/.../stylesheet.css` | 工具条与面板样式（运行时 `St.Theme.load_stylesheet`） |
| `files/usr/share/glib-2.0/schemas/org.gnome.shell.extensions.tb-osk-toolbar.gschema.xml` | `keyboard-scale` 设置 |
| `install.sh` | 安装/编译 schema/启用（含总闸检查与校验） |
| `SHA256SUMS` | payload 校验 |
