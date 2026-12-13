# GNOME 顶栏托盘（AppIndicator / KStatusNotifierItem）— TB710FU

2026-11-18。用户报「后台程序无法在状态栏中显示」：Watt Toolkit（Steam++）、
WPS 云、Steam 这类常驻后台、只靠托盘图标交互的程序，在 GNOME 顶栏完全看不到。

## 根因：有客户端，没有宿主

三个事实拼起来就完整了（设备上实测）：

```
$ busctl --user list | grep -i StatusNotifier
org.kde.StatusNotifierItem-106418-0   106418 dotnet   alarm :1.225   ← 客户端在，Watt Toolkit
                                                                    ← 没有 org.kde.StatusNotifierWatcher
$ ls /usr/share/gnome-shell/extensions
tb-als@tb710fu  tb-display-mode@tb710fu  tb-power-menu@tb710fu  tb-rotate-anim@tb710fu
$ pacman -Q libayatana-appindicator
libayatana-appindicator 0.6.1-1                                     ← 库在，程序能注册
```

- GNOME Shell **不实现** StatusNotifierItem 宿主（`org.kde.StatusNotifierWatcher`），
  这是上游长期策略；它的托盘支持全部来自 Ubuntu 的 appindicator 扩展。
- 本机 `libayatana-appindicator` 是装着的，所以程序照常把
  `org.kde.StatusNotifierItem-<pid>-<n>` 挂上会话总线 —— 只是没有任何东西来画这个图标。
- 因此症状不是「程序没启动」，而是「程序注册了，面板不显示」。日志里不会有报错。

## 修法

一个包 + 一个 gsettings 项，没有自研代码：

1. `pacman -S gnome-shell-extension-appindicator`（extra，`1:66-1`，`any` 架构）。
   依赖只有 `gnome-shell`，`pacman -Sp` 干跑只列它自己一个 URL —— 不牵动 110 个待升级包，
   不违反「平板不做部分升级」的红线。
2. 把 `appindicatorsupport@rgcjonas.gmail.com` 加进 alarm 用户的
   `org.gnome.shell enabled-extensions`。
3. **重新登录一次**（见下）。

`deploy/tray/install.sh` 把 1、2 做成幂等，并给出验证结果。没有 payload 文件，
所以本包不设 `files/`、也没有 `SHA256SUMS`（扩展本体来自官方仓库，由 pacman 校验签名）。

## 关键坑：Shell 的扩展注册表是启动快照

GNOME Shell 启动时扫一次扩展目录，之后**不再自动发现新扩展**（用户目录也不监听）。
实测证据：

- 往 `~/.local/share/gnome-shell/extensions/` 丢一个探针扩展，4 秒后
  `gnome-extensions list` 仍然看不到它；
- shell 的列表里还留着 `tb-android-windows@tb710fu` —— 该目录 09:23 就被删了，
  shell 从午夜起一直跑着，列表没更新过。

所以装完包之后 `gnome-extensions enable <uuid>` 会报
「Extension … doesn't exist」，写 gsettings 也不会当场生效。

Wayland 会话下没有「只重启合成器」的办法（合成器就是 shell，杀掉等于结束会话）。
**必须注销重登或重启**。本机 GDM 开了 `AutomaticLogin=alarm`
（`/etc/gdm/custom.conf`），注销后约 15–30 秒自动回到桌面，不用输密码。

副作用：注销会结束 alarm 的整个 user session，包括 **waydroid 会话**
（`waydroid status` 会变成 `Session: STOPPED`），Android 要从图标重新拉起；
WPS/Steam++/Firefox 等窗口也会关掉。

## 验证

```sh
# 宿主是否上线（应出现 org.kde.StatusNotifierWatcher，owner 是 gnome-shell）
busctl --user list | grep -i StatusNotifier

# 宿主自述
busctl --user get-property org.kde.StatusNotifierWatcher /StatusNotifierWatcher \
        org.kde.StatusNotifierWatcher IsStatusNotifierHostRegistered     # → b true

# 已注册的托盘项（程序运行时才有，空列表是正常的：说明还没程序注册）
busctl --user get-property org.kde.StatusNotifierWatcher /StatusNotifierWatcher \
        org.kde.StatusNotifierWatcher RegisteredStatusNotifierItems

# 扩展状态
gnome-extensions info appindicatorsupport@rgcjonas.gmail.com
```

2026-11-18 实测结果：重登后 watcher 由 `gnome-shell[179959]` 持有、
`IsStatusNotifierHostRegistered=true`、扩展 `Enabled: Yes` / `state=1` / `error=''`、
`journalctl` 无相关报错；当时没有程序在跑，所以 `RegisteredStatusNotifierItems` 为 `as 0`，
图标在对应程序启动后才出现。

## 已知细节

- 扩展声明的 `shell-version` 是 45…51，本机 `gnome-shell 1:51.1-1` 正好在列。
- `ProtocolVersion` 属性返回 `0`（KDE 规范里 0 表示未定义版本），不是故障。
- 扩展路径 `/usr/share/gnome-shell/extensions/appindicatorsupport@rgcjonas.gmail.com`；
  uuid 不是 Ubuntu 文档里常见的 `ubuntu-appindicators@ubuntu.com` —— Arch 包用的是
  上游 uuid，写 gsettings 时别抄错。
- 该扩展也有偏好设置（图标缩放、legacy tray 等），`gnome-extensions prefs <uuid>`。
