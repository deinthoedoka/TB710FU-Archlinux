# WPS 内嵌 CEF 修复（新建文档/登录页一直「加载中」）

wps-office-cn 12.1.2.29183 在 TB710FU（Arch aarch64，glibc 2.43）上，
点「新建」出来的文档页、右上角「登录」页、模板页全部卡在「加载中」，
刷新后是 WPS 自带错误页「页面加载失败，错误码 -1002」；而**打开本地文件、
编辑器里 Ctrl+N 都完全正常**。

本包不改 WPS 本体，只把一个文件从它的库搜索路径里挪走 + 装一个 pacman
hook 防止升级后复发。

## 根因（源码/动态链接器级实锤）

1. `/usr/lib/office6/wpsoffice` 的 RPATH 是
   `$ORIGIN:$ORIGIN/addons/cef:$ORIGIN/addons/kcef`
   —— **`addons/cef` 排在系统库目录前面**。
2. `addons/cef/` 里随包带了一个 Debian 旧 glibc 的 `libm.so.6`
   （导出的符号只到 `GLIBC_2.31`）。
3. CEF 需要系统 `libcups.so.2`，而 Arch 的 libcups 要 `GLIBC_2.38` 的 libm
   符号。动态链接器先命中旧的 bundled libm，于是：
   ```
   /usr/lib/office6/addons/cef/libm.so.6: error: version lookup error:
     version `GLIBC_2.38' not found (required by /usr/lib/libcups.so.2) (fatal)
   ```
4. `promecefpluginhost`（CEF 的浏览器宿主）在这个 fatal 下根本起不来，
   主进程里的 `libcef.so` 也就永远不加载 —— 所有网页只剩占位骨架。
   主进程随后在退出路径上再抛 `std::range_error: wstring_convert::to_bytes`
   → `SIGABRT`，留下那些 `coredumpctl` 里的 core（**是症状，不是病因**）。

取证命令（已复现过）：

```sh
# 看 loader 真正报的错（在 WPS 启动时抓）
LD_DEBUG=libs LD_DEBUG_OUTPUT=/tmp/lddbg /usr/lib/office6/wpsoffice /prometheus
grep -A3 "trying file=/usr/lib/office6/addons/cef/libm.so.6" /tmp/lddbg.*

# CEF 是否活着
pgrep -af promecefpluginhost        # 正常应有 --type=zygote / --type=gpu-process
grep -c libcef /proc/$(pgrep -x wpsoffice|head -1)/maps

# 单独验证库本身没问题（应该输出 104）
python3 -c 'import ctypes;print(ctypes.CDLL("/usr/lib/office6/addons/cef/libcef.so").cef_version_info(0))'
```

## 修复

把 `addons/cef/libm.so.6` 挪到 `/var/backups/tb710fu-wps/`（带时间戳），
让链接器回退到系统 `libm`：

```sh
./install.sh            # root，在平板上；幂等；可 DRY_RUN=1 预演
```

装了两样东西：

| 路径 | 作用 |
|---|---|
| `/usr/local/bin/tb-wps-cef-fix` | 发现旧 libm 就挪走（幂等，可手动重跑） |
| `/etc/pacman.d/hooks/wps-cef-libm.hook` | `wps-office-cn` 安装/升级后自动重跑上面那个脚本 |

**装完要重启 WPS**（脚本不会替你杀窗口）。

## 验证

```sh
pgrep -af promecefpluginhost                       # 有 zygote/gpu-process = CEF 活了
systemctl restart gdm  # 不必要；只需重启 WPS
```

界面上：点「新建」→ 选「文字」直接出空白文档；右上角「立即登录」弹出
微信扫码页（之前是白屏/骨架）。

CEF 日志在 `/usr/lib/office6/addons/cef/debug.log`（CEF 自己写的，
`--log-severity=disable`，通常只有启动几行）。

## 回滚

```sh
mv /var/backups/tb710fu-wps/libm.so.6.* /usr/lib/office6/addons/cef/libm.so.6
sudo rm /etc/pacman.d/hooks/wps-cef-libm.hook   # 不想自动重做的话
```

（回滚后网页功能会重新坏掉——那份旧 libm 就是病因。）

## 已知的伴生现象（与本病无关，别混）

- 启动日志 `[KPaintEnv] parse bundled hardacc json failed:
  .../kpaintconfig/mui/linux/1.3.json "object is missing after a comma"`
  → WPS 自己的硬加速配置解析失败，退到 Raster/CPU 渲染。
  再加上 `skip GPU without PCI id, drm=/dev/dri/renderD128`（SoC 的
  DRM 节点没有 PCI id，WPS 认不出 Adreno 750），所以**始终没有 GPU 加速**。
  只影响流畅度，不影响功能。
- 文档左下角「缺失字体」：WPS 内置字体不全，需要另装中文字体（如
  `wqy-microhei` / `noto-fonts-cjk`）。
- 崩溃现场那条 `std::range_error: wstring_convert::to_bytes` 是**退出路径**
  的二次异常，修好 CEF 后不再出现；不要拿它当根因。

## 文件

| 路径 | 说明 |
|---|---|
| `files/usr/local/bin/tb-wps-cef-fix` | 挪走旧 libm 的脚本 |
| `files/etc/pacman.d/hooks/wps-cef-libm.hook` | 升级后自动重做 |
| `install.sh` | 安装 + 立即修复 + 校验 |
| `SHA256SUMS` | payload 校验 |
