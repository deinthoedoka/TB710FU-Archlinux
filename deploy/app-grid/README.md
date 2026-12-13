# 应用列表图标缩小（tb-app-grid）

GNOME 应用列表（Super 键 → 应用网格）的图标从默认 96 缩到 72，屏幕上一页
6×4 的排布不变，图标本身小 1/4，格子间距不变。

## 为什么是这样修的

- 图标尺寸在 shell 的 `js/ui/appDisplay.js` → `js/ui/iconGrid.js` 里：
  布局管理器 `IconGridLayout._findBestIconSize()` 从 `IconSize` 枚举
  （96 / 64 / 48 / 32 / 24 / 16）里挑“放得下”的最大值。本机 1600×1000
  逻辑像素（3200×2000 @2x）按 6×4 排，挑中的是 `LARGE = 96`。
- 布局管理器有 `fixed-icon-size` 属性（默认 -1 = 自动）：不是 -1 时直接
  返回该值，跳过自动选择。所以设成 72 即可，不需要改网格模式、列数、
  间距或主题。
- GNOME 51 的 shell JS 已编进 `libshell-51.so` 的 gresource 段，改文件
  要重打二进制；这里用 shell 扩展在运行时设属性，`disable()` 时恢复
  -1，完全可逆。

## 安装

```sh
ssh root@<tablet> # 或在工作站 scp 整个目录过去后执行
./install.sh            # 默认 72
ICON_SIZE=64 ./install.sh
```

扩展只在 shell 启动时扫描，**装完必须注销重登**（GDM 已开 alarm 自动
登录）。`install.sh` 不会自己注销。

## 调尺寸

尺寸存在 `/etc/tb-app-grid-size`（一行整数，16..96，96 = 原样）：

```sh
echo 64 > /etc/tb-app-grid-size
```

然后**重新打开一次应用列表**即可。扩展在概览显示、应用网格变可见时都会
重读这个文件，所以改尺寸不用注销、不用重装。（首次加载扩展仍需注销一次。）

## 回滚

- 临时恢复原样：`echo 96 > /etc/tb-app-grid-size`，重开应用列表。
- 彻底移除：

  ```sh
  gsettings set org.gnome.shell enabled-extensions "$(
      gsettings get org.gnome.shell enabled-extensions | sed "s/, 'tb-app-grid@tb710fu.local'//")"
  rm -rf /usr/share/gnome-shell/extensions/tb-app-grid@tb710fu.local
  rm -f /etc/tb-app-grid-size
  ```

  注销重登后 shell 不再认识这个扩展。

## 注意

- 扩展读的是 shell 私有结构（`Main.overview._overview.controls.appDisplay._grid`
  和 `IconGridLayout` 的 `_pageWidth/_pageHeight`）。gnome-shell 升级到
  52 之后这些名字可能变，`metadata.json` 的 `shell-version` 限了 51；
  升级后如果应用列表变回大图标，看 `journalctl /usr/bin/gnome-shell` 里
  有没有 `[tb-app-grid]` 或扩展加载错误。
- 锁定屏幕时 shell 会按 session-mode 卸载/重载扩展，`enable()`/`disable()`
  每次都重新应用/恢复，逻辑是幂等的。
- 只影响应用网格本身，不影响 Dash、文件夹弹窗和搜索结果的图标尺寸。
