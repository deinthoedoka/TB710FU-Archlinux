# Ubuntu 风格桌面：左侧 dock + 桌面文件图标（TB710FU / GNOME 51）

2026-11-18。用户要求「实现 Ubuntu GNOME 那种形式」：左侧一栏应用 dock，
桌面能放文件和文件夹快捷方式。主题/字体/墙纸不动（用户选择「只做布局」）。

## Ubuntu 实际用的两个组件，以及本机的替代

| Ubuntu 组件 | 本机做法 | 说明 |
|---|---|---|
| Desktop Icons NG（DING，`ding@rastersoft.com`） | `extra/gnome-shell-extension-desktop-icons-ng 51.4.0-1` | 就是同一份东西，Arch 打包版本与 GNOME 51.1 对齐，pacman 直接装 |
| Ubuntu Dock（`ubuntu-dock@ubuntu.com`） | **上游 Dash to Dock v110**（本包 `files/`）+ Ubuntu 默认值 | Arch 仓库没有 dash-to-dock（只有 Windows 风格的 dash-to-panel）；`ubuntu-dock@ubuntu.com` 在 extensions.gnome.org 上是**空壳**，安装说明里明写 "does nothing" |

Dash to Dock v110 的 metadata 声明支持 GNOME 45–51，与本机 shell 51.1 匹配；
扩展与其 GSettings schema 装在 `/usr/share`（发行版包的标准位置），不写用户目录。

## 写死的 Ubuntu 默认值（`install.sh` §5）

Dash to Dock 自己 schema 的默认是**底部 + 自动隐藏**，和 Ubuntu 完全相反，
所以每一项都显式设置：

| 键 | 值 | 理由（Ubuntu 行为） |
|---|---|---|
| `dock-position` | `LEFT` | Ubuntu dock 在左侧 |
| `extend-height` | `true` | 整列拉满，不是悬浮小条 |
| `autohide` | `false` | 常驻显示（用户选择） |
| `dock-fixed` | `true` | 窗口最大化时让出空间，不压住 dock |
| `intellihide` | `false` | 关掉「窗口靠近就藏」 |
| `dash-max-icon-size` | `48` | Ubuntu 默认图标尺寸 |
| `show-show-apps-button` | `true` | 底部九宫格「显示应用程序」 |
| `show-apps-at-top` | `false` | 按钮在**底部**（Ubuntu 的样子） |
| `running-indicator-style` | `DOTS` | Ubuntu 的运行指示点 |
| `click-action` | `minimize-or-previews` | 点已聚焦的应用：最小化/预览 |
| `transparency-mode` | `DYNAMIC` | Ubuntu dock 的动态透明（有窗口贴近变实） |
| `apply-custom-theme` | `false` | 不套自定义 dock 主题，跟随系统 |
| `show-trash` / `show-mounts` | `false` | Ubuntu dock 里没有回收站/挂载卷 |
| `show-favorites` / `show-running` | `true` | 收藏 + 运行中的应用 |
| `isolate-workspaces` | `false` | 不按工作区过滤 |
| `scroll-action` | `switch-workspace` | 在 dock 上滚动切工作区 |
| `disable-overview-on-startup` | `true` | 登录后直接是桌面，不弹 Activity 概览 |

DING 侧（用户选择「只显示 ~/桌面 里的东西」）：

| 键 | 值 |
|---|---|
| `show-home` | `false` |
| `show-trash` | `false` |
| `show-volumes` | `false` |
| `show-network-volumes` | `false` |

其余 DING 默认保留（`icon-size 'standard'`、`start-corner 'top-left'`、
按名称排序），可在 DING 设置里随时改。

桌面目录是 XDG 的 `~/桌面`（`$HOME/桌面`，中文 locale 下 `xdg-user-dir DESKTOP`
就指向这里），目录已存在。DING 只显示这个目录里的东西。

## 必须重新登录才生效

和 `deploy/tray/` 同一个坑：GNOME Shell 只在启动时扫描扩展目录，之后不重扫。
两个扩展装好后，运行中的 shell 仍然不认识它们，`enabled-extensions` 写了也不加载。
Wayland 下无法只重启合成器 → 注销重登（GDM 已开 alarm 自动登录，约 15–30 秒回桌面）。

`install.sh` 会检测运行中的 shell 是否已经认识这两个 uuid，并给出提示，但**不会自己注销**。

## 安装

```sh
scp -r deploy/ubuntu-desktop/ root@<tablet>:/tmp/tb-ubuntu-desktop
ssh root@<tablet> -- /tmp/tb-ubuntu-desktop/install.sh
# 然后注销重登一次
```

幂等：DING 用 `pacman --needed`；扩展按 `metadata.json` 的 version 比对，
同版本不重拷；schema 先 `cmp` 再装；gsettings 全是赋值；`enabled-extensions` 只补缺。

## 踩坑（都已在 install.sh 里处理，重装前别删那几行）

1. **`metadata.json` 是 600**：extensions.gnome.org 的 zip 里这个文件权限是
   `-rw-------`，`cp -a` 会原样带过去。shell 以 alarm 身份扫描时读不到，
   日志报 `Failed to load metadata.json: 权限不够`，表现是扩展**"不存在"**。
   install.sh 复制后统一 `755/644`。
2. **`schemas/gschemas.compiled` 必须在扩展目录内**：GNOME 45+ 的
   `getSettings()`（`sharedInternals.js:101`）从 `<扩展目录>/schemas` 加载 schema，
   e.g.o 的 zip 只带 `.gschema.xml`。不编译就直接 `State: ERROR`，日志
   `打开 .../schemas/gschemas.compiled 失败`。install.sh 会跑
   `glib-compile-schemas "$dst/schemas"`；系统级 schema 只是给 CLI 用的副本。
3. **shell 启动只扫一次，ERROR 也是快照**：修好文件后，运行中的 shell 不会重试
   （`ReloadExtension` 未实现、disable/enable 也不会重新加载），必须重新登录。
   本次因此连续重登了三次 —— 教训：**先在一次性重登前列好所有前置条件
   （权限 + 编译 schema），或者重登后立即确认 `gnome-extensions info` 是
   `State: ACTIVE` 再让用户继续用**。

## 验证

```sh
gnome-extensions info dash-to-dock@micxgx.gmail.com   # State: ACTIVE
gnome-extensions info ding@rastersoft.com             # State: ACTIVE
gsettings get org.gnome.shell.extensions.dash-to-dock dock-position   # 'LEFT'
gsettings get org.gnome.shell enabled-extensions
busctl --user list | grep -i StatusNotifier                            # 托盘宿主仍在
ls ~/桌面                                                              # 放个文件试试
```

## 回滚 / 调整

- 临时关 dock：`gnome-extensions disable dash-to-dock@micxgx.gmail.com`（立即生效）
- 关桌面图标：`gnome-extensions disable ding@rastersoft.com`
- 调整外观：`gnome-extensions prefs dash-to-dock@micxgx.gmail.com`（图标大小、
  位置、自动隐藏等都有开关；本包只是把默认值设成 Ubuntu 的样子）
- 完全移除：`pacman -Rns gnome-shell-extension-desktop-icons-ng`，
  删 `/usr/share/gnome-shell/extensions/dash-to-dock@micxgx.gmail.com`、
  `/usr/share/glib-2.0/schemas/org.gnome.shell.extensions.dash-to-dock.gschema.xml`，
  `glib-compile-schemas /usr/share/glib-2.0/schemas`，再从 `enabled-extensions` 摘 uuid

## 刻意没做

- **Yaru 主题/图标/字体**：用户选「只做布局」，保留当前主题与字体。
- dock 上的回收站/挂载卷：Ubuntu 也没有。
- 桌面「主文件夹/回收站」图标：用户选「只显示 ~/桌面 内容」。
