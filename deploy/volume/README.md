# 音量键方向 + 右侧竖向音量 OSD（deploy/volume）

2026-11-19。用户报两件事：

1. **物理音量加 → 系统减，物理音量减 → 系统加**，要恢复原来的方向。
2. 按音量键时屏幕下方的**横向音量条要挪到屏幕右侧、改成竖向**。

## 一、音量键反向：`tb-volume-swap` 是错的

设备上原本跑着 `tb-volume-swap.service`（`deploy/system` 在 11-01 装进去的）：
抓 `gpio-keys` 和 `pmic_resin`，用 uinput 重发时把
`KEY_VOLUMEUP` / `KEY_VOLUMEDOWN` 对调。它假设"DTS 写反了"。

实测结论是**这个假设不成立**，DTS 和物理按键本来是对齐的：

| 来源 | 事件设备 | 键码 |
| --- | --- | --- |
| PM8550 GPIO6（按键板音量+） | `gpio-keys` | `KEY_VOLUMEUP` = 115 |
| PMIC resin（按键板音量−） | `pmic_resin` | `KEY_VOLUMEDOWN` = 114 |

DTS 也是这个映射（`key-volume-up { linux,code = <KEY_VOLUMEUP>; }`、
`&pon_resin { linux,code = <KEY_VOLUMEDOWN>; }`）。交换服务一开，
物理"+"发出去就是 `KEY_VOLUMEDOWN`，与用户看到的现象完全一致。

修法：停用、禁用并删除服务和二进制。副作用是好的——
`tb-event-watch`（phantom 按键监控）之前被 `EVIOCGRAB` 挡着，删除后
又能看到 event0/1/2 的原始事件了。

回滚备份：`/var/backups/tb710fu-volume/<ts>/`。

## 二、OSD 改到右侧竖向：只能做扩展

GNOME 51（Arch 的 `gnome-shell 1:51.1-1`）**不再安装散装 JS**：
`pacman -Ql gnome-shell` 里没有 `/usr/share/gnome-shell/js/`，
全部 JS 被编译进 `libshell-51.so` 的
`.gresource.shell_js_resources` 段（未压缩，`strings` 能直接看到源码）。
所以不能像以前那样改一个 `.js` 文件就完事，改系统文件等于重打包二进制。

改成运行时拦截。音量 OSD 的唯一入口是 `js/ui/status/volume.js`：

```js
Main.osdWindowManager.showAll(gicon, null, level, maxLevel);
```

扩展 `tb-volume-osd@tb710fu.local` 在 `enable()` 里替换
`Main.osdWindowManager.showAll`：

- `gicon` 是 `audio-volume-*-symbolic`（`muted/low/medium/high/overamplified`）
  → 显示自己的竖向 OSD，并让系统自带的横向 OSD 退场；
- 其他图标（切换器、其他 OSD）→ 原样调用保存下来的原函数。

`disable()` 会还原原函数并销毁自己的 actor，完全可逆。

竖向 OSD 的布局：

```
        ┌──────┐
        │  🔊  │  ← 32px 图标
        │  ▓   │
        │  ▓   │  ← 竖向进度条 10×200，从下往上长
        │  ▓   │     超过 100%（放大音量）画红色
        │  ░   │
        └──────┘
           ↑ 右边缘，垂直居中，离边 24 逻辑像素
```

- 背景沿用系统 OSD 的深灰胶囊（`#2e2e33`，圆角 999px）；
- 进度条是自己注册的 `St.DrawingArea` 子类（`VerticalBar`）。系统自带的
  `BarLevel` 只会横着画，而且它的 `vfunc_repaint` 在 `registerClass` 时就
  固定进 GObject vtable，运行期改不了；
- 动画/超时和系统一致：数值 100ms 缓动、淡入淡出 100ms、1.5 秒后消失。

## 部署

```sh
./install.sh            # root，在平板上跑；幂等
DRY_RUN=1 ./install.sh
```

脚本做四件事：校验 sha256 → 移除 `tb-volume-swap` → 安装扩展 →
把 uuid 加进 `org.gnome.shell enabled-extensions`。

**音量键方向立即生效；OSD 必须注销重登**（GNOME Shell 只在启动时扫描
扩展目录，Wayland 下不能单独重启合成器）：

```sh
loginctl terminate-user alarm     # GDM 自动登录，15-30 秒回桌面
```

## 验证

```sh
# 按键方向（不依赖重登）
grep -E "Volume Rocker|gpio-keys|pmic_resin" /proc/bus/input/devices
# 应该没有 "TB710FU Volume Rocker"，只剩 gpio-keys / pmic_resin

# 扩展
gnome-extensions info tb-volume-osd@tb710fu.local   # 以 alarm 身份跑
journalctl -b _COMM=gnome-shell | grep -i tb-volume  # 应有 [tb-volume-osd] enabled

# 重登后按音量键：右侧竖向条；<=100% 白色，>100% 红色
```

## 2026-11-19 部署后实测

- 扩展 `state=1`（ACTIVE），当前 shell 无 JS 错误。
- journal 里的首帧几何日志：`[tb-volume-osd] monitor=1280x800 osd=58x274 at 1198,263`
  - 58×274 是 stage/逻辑单位；x = 1280 − 58 − 24 = 1198（右边距 24），
    y = (800 − 274) / 2 = 263（垂直居中），与设计一致；
  - 面板 3200×2000，stage 1280×800（缩放 2.5）。
- 音量键原始映射：`gpio-keys` = KEY_VOLUMEUP(115)，`pmic_resin` = KEY_VOLUMEDOWN(114)。

### 踩的坑

1. **GNOME 51 的 `St.BoxLayout` 没有 `vertical` 属性**。写成 `{vertical: true}`
   会让扩展加载失败：`GetExtensionInfo` 返回 `state=3`、
   `error: No property vertical on StBoxLayout`。必须用
   `orientation: Clutter.Orientation.VERTICAL`（系统自己的 osdWindow.js 也这么写）。
2. 扩展装好或改完代码都必须**注销重登**。运行中的 shell 会缓存扩展的加载结果，
   改了文件也不会重新读；`GetExtensionInfo` 只反映当前 shell 的认知。
3. `/sys/class/input/inputN/name` 才是输入设备名；`inputN/device/name` 指向平台
   父设备（gpio-keys 那边根本没有 name），按键位图校验一开始因此误报 FAIL。

## 回滚

```sh
# 恢复音量键交换（如果确实想要回来）
cp -a /var/backups/tb710fu-volume/<ts>/tb-volume-swap.service /etc/systemd/system/
cp -a /var/backups/tb710fu-volume/<ts>/tb-volume-swap /usr/local/sbin/
systemctl daemon-reload && systemctl enable --now tb-volume-swap

# 关掉 OSD 扩展
runuser -u alarm -- gsettings set org.gnome.shell enabled-extensions \
  "$(runuser -u alarm -- gsettings get org.gnome.shell enabled-extensions | sed "s/, *'tb-volume-osd@tb710fu.local'//;s/'tb-volume-osd@tb710fu.local', *//")"
```

## 已知边界

- 扩展只拦 `Main.osdWindowManager.showAll`，`showOne`/`show` 走原实现。
  当前版本的音量只会走 `showAll`（`status/volume.js:289`）；如果以后改了，
  需要在 `enable()` 里一起拦。
- OSD 固定显示在**主显示器**。本机只有内屏，不需要多屏逻辑。
- 紫色/浅色主题下背景仍用系统 OSD 的深灰 `#2e2e33`（GNOME 自己的
  light/dark 两套主题里 OSD 也都是这个色）。
