# tb-wowtype —— 并存模式启动 fcitx5 + WowType

## 为什么需要它

fcitx5 的 `ibusfrontend` 模块会抢占 D-Bus 名字 `org.freedesktop.IBus`，
把 GNOME 正在用的 ibus-daemon 挤掉 → 屏幕键盘候选和 libpinyin 全失效，
且 GNOME 不报任何错。

`tb-wowtype` 启动时用 `--disable ibusfrontend,xim,fcitx4frontend` 避开，
并在启动后自检 IBus 名字没被抢。

## 安装

```bash
scp tb-wowtype root@<平板>:/usr/local/bin/
ssh root@<平板> chmod 755 /usr/local/bin/tb-wowtype
```

## 用法

```bash
tb-wowtype start
tb-wowtype stop
tb-wowtype status
tb-wowtype log
```

## 用 WowType 打字

并存模式下程序要显式指定：

```bash
GTK_IM_MODULE=fcitx QT_IM_MODULE=fcitx XMODIFIERS=@im=fcitx <程序>
```

## 关键排查

```bash
busctl --user list | grep 'org.freedesktop.IBus '
# 出现 fcitx5 = 出事了，ibus 已失效
```

详见 `reports/tb710fu-wowtype-install-20261124.md`
