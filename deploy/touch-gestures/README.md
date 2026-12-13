# TB710FU 触屏全面屏手势

GNOME Shell 51 扩展 `tb-touch-gestures@tb710fu.local`：给平板加一套安卓式手势导航，
返回、回桌面不用再到处找小按钮。

```
   ┌───────────────────────────────────────────┐
   │  GNOME 顶栏                                │
   │  ↓ 顶边下滑（顶栏下沿往下 40px）= 快捷设置   │
   │                                           │
   │          应用内容 / 桌面                     │
   │                                           │
   │ ← 左边缘内滑 = 返回      右边缘内滑 = 返回 → │
   └───────────────────────────────────────────┘
                    ↑ 底边上滑 = 多任务总览
```

> 「应用网格」没有做独立手势：GNOME 一弹出总览就拿模态 grab，扩展从此收不到这一笔
> 触摸的后续事件（见下文），做不出"继续往上滑进应用网格"。用总览里 dock 上的
> 「显示应用程序」按钮即可。

## 手势

| 手势 | 动作 | 实现 |
|---|---|---|
| 左/右边缘往内滑 | **返回** | 发 `Alt+←`（和 OSK 工具条的「返回」同一个键） |
| 底边往上滑 | **多任务总览** | `Main.overview.show()` |
| 顶边往下滑 | **快捷设置** | `Main.panel.toggleQuickSettings()` |

判定：主方向位移 ≥ `swipe-threshold`（默认 56 px），且主方向要压过次方向
（`主 - 1.4×次 > 0`，斜着滑不会误判）。返回手势会显示一个跟随手指滑入的箭头胶囊
（`show-indicator` 可关）。

## 触摸事件在 GNOME 51 里是怎么流动的（决定了一切设计）

1. mutter 的触摸分发在 `src/wayland/meta-wayland-touch.c`：
   `meta_wayland_touch_handle_event()` 把 `TOUCH_*` 发给 Wayland 客户端之后
   **永远返回 FALSE**（指针事件处理成功时返回 TRUE）。所以事件会继续走 Clutter
   stage 分发，**扩展能看见每一下触摸，哪怕落在应用窗口上**（shell 自己的
   `dnd.js` 靠的就是这一点）。
2. 反过来不成立：事件在 `clutter_event_add_filter()` 阶段就已经交给客户端了，
   `captured-event` 再返回 `EVENT_STOP` 也收不回来。所以本扩展**从不拦截事件**，
   只做观察：位移过阈值就执行动作，应用照常收到这段触摸。
   好处是"边缘 24px 内点一下"依然是正常点击，没有安卓那种窄条死区。
3. **多指必须分开记账**：平板是拿在手上的，手指常搭在屏幕边缘。那些静止的触摸
   如果和正在滑动的那根混在一个状态里，坐标和结束时机全会乱（实测就是这样：
   左手在 x=0、右手在 x=1600，把注入的那一笔顶掉）。这里用 mutter 的
   per-sequence 对象 `ClutterSprite` 当 key，身份稳定（`backend.get_sprite(stage, event)`，
   `dnd.js` 也是这么区分手指的）。

## 起手位置与"接不到"的地方

分类（黑名单式，其余一律放行）：

| 分类 | 判据 | 手势 |
|---|---|---|
| `panel` | 是 `Main.panel` 的子孙 | 不接（见下） |
| `dock` | 祖先里有 `name === 'dashtodockContainer'` **且**按在应用图标上（`app` 属性 / `app-well-app`） | 不接（免得把图标拖起来） |
| `shell` | 在虚拟键盘 actor 里面 | 不接 |
| `content` | 其它：窗口、桌面、桌面图标、dock 的空白背景 | 全部手势 |

几个实测踩到的坑（都会让手势"没反应"）：

- **顶栏本身接不到**：面板上有 `Clutter.ClickGesture`，触摸序列一被它 claim，
  stage 的 `captured-event` 就收不到后续 UPDATE（只有 BEGIN）。所以顶边手势的
  感应带是"顶栏下沿往下 `top-band`（默认 40px）"；全屏应用没有顶栏时就是屏幕最上面
  那一条。
- **shell 菜单/弹窗打开时全部手势失效**：`Main.pushModal` 的模态 grab 会让
  captured-event 收不到事件（GNOME 自己的注释：*the capturing phase doesn't happen
  when you've grabbed the pointer*）。点一下别处关掉菜单即恢复。
- **总览打开时手势失效**：同上，而且是有意跳过（`Main.overview.visible`）。
- **DING 桌面背景下拖拽中途会被 claim**：桌面上的横/竖拖动会启动 DING 的框选手势，
  序列被它抢走（我们收到 `TOUCH_CANCEL`）。因为底边手势是**过阈值立即**开总览，
  不受影响。
- **不要在虚拟键盘弹着时从键区起滑**：底边手势会因为这个被跳过；键盘上的滑动
  本来就该交给键盘。

## 设置（全部即时生效，不用重登）

```sh
S=org.gnome.shell.extensions.tb-touch-gestures

gsettings set $S swipe-threshold 56     # 触发位移（24–240），调小更灵敏
gsettings set $S edge-width 24          # 左右边缘感应宽度（8–80）
gsettings set $S bottom-band 20         # 底边感应高度（8–80）
gsettings set $S top-band 40            # 顶栏下沿往下的感应带（4–120）
gsettings set $S show-indicator true    # 返回手势的箭头胶囊
gsettings set $S back-enabled true      # 三个手势可以单独关：
gsettings set $S home-enabled true
gsettings set $S top-enabled true
gsettings set $S debug-log false        # true = 每次触摸的判定写进 journal（排障）
```

`gsettings reset $S <key>` 恢复默认。

## 安装

```sh
./install.sh              # root，在平板上；幂等；旧文件备份到
                          # /var/backups/tb710fu-touch-gestures/<ts>/
DRY_RUN=1 ./install.sh    # 只打印动作
```

装完**必须注销重登**（扩展目录只在 shell 启动时扫描；改 `extension.js` 也一样，
shell 会把模块缓存住）。重登时若撞上黑屏，`tb-display-watch` 会照常 ~5 s 治愈。

## 验证

```sh
# 扩展是否加载（重登后）
setpriv --reuid=1000 --regid=1000 --clear-groups env HOME=/home/alarm USER=alarm \
  XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus \
  gnome-extensions info tb-touch-gestures@tb710fu.local

# 每次手势触发一行；开 debug-log 后每次触摸的判定也会打印
journalctl -b _COMM=gnome-shell | grep tb-touch-gestures
```

没有手指也能验：`deploy/test-rig/tb_touch.c` 编出的 `/tmp/tb_touch` 用 uinput 发
`down/move/up`（注意它建完设备要等，序列前加 `sleep 2500`，否则头几条会被丢掉）。
注入坐标按虚拟屏 `0..1599 × 0..999` 映射。

## 卸载

```sh
rm -rf /usr/share/gnome-shell/extensions/tb-touch-gestures@tb710fu.local
# 再把它从 enabled-extensions 里去掉，然后注销重登
```

## 已知限制

- 手势是"观察式"的：应用会同时收到这段触摸。在文本框里从边缘横滑，应用自己也
  可能动一下光标，然后我们才发 `Alt+←`。这是固有代价（抢不走事件）。
- 「返回」是 `Alt+←`，不是安卓返回键：不认这个快捷键的应用（Steam、部分游戏）没反应。
- 「多任务」是 GNOME 总览，不是安卓的卡片式最近任务；应用网格要从总览里点。
- 顶边手势只在"顶栏下沿那一段"和全屏应用的最上面生效，顶栏本身接不到（见上）。
- 左 dock 的全高背景可以起手，但**按在 dock 图标上不起手**；图标上横滑仍然是图标拖拽。
- 锁屏时扩展不加载（`session-modes: ["user"]`）。
- 没有做多指手势（三指之类）——触屏上单指导航才是安卓的做法。

## 文件

| 路径 | 说明 |
|---|---|
| `files/.../metadata.json` | 扩展元数据（uuid、settings-schema、shell-version 51、仅 user 会话） |
| `files/.../extension.js` | 全部逻辑（按 sprite 分指跟踪、方向判定、动作、返回胶囊、debug-log） |
| `files/.../stylesheet.css` | 返回手势胶囊样式 |
| `files/usr/share/glib-2.0/schemas/org.gnome.shell.extensions.tb-touch-gestures.gschema.xml` | 上表所有设置 |
| `install.sh` | 安装/编译 schema/启用（含总闸检查与校验） |
| `SHA256SUMS` | payload 校验 |
