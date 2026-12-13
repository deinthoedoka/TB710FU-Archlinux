# TB710FU 系统更新（GNOME 设置集成 + GitHub Releases 专属 Pacman 源）

为 TB710FU（Arch Linux ARM + GNOME 51）提供原生集成在 **设置 → 系统 → 系统更新** 的设备更新方案，后端复用标准 `pacman` + `repo-add` 机制，更新包托管在 [`deinthoedoka/tb710fu-update`](https://github.com/deinthoedoka/tb710fu-update) 的 GitHub Releases（`repo-aarch64` 标签）。

## 架构与安全设计

- **不重复造轮子**：版本比对、依赖校验、文件归属、卸载清理、GPG 校验、安装后钩子全部复用 Arch 原生 `pacman` / `repo-add` / `vercmp`。
- **绝对不跑整机 `pacman -Syu`**：使用隔离配置 `/etc/tb710fu-update/pacman.conf`（仅定义 `[tb710fu]` 源，不包含 `core`/`extra`/`alarm`/`aur`），不会动到平板上已打补丁的 `mutter`、`gnome-shell` 或上游包；检查更新时使用独立的 `checkdb` 目录，不锁也不写 `/var/lib/pacman/sync`。
- **安全刷写 `boot.img`**：`flash-bootimg` 仅允许写入 `/proc/cmdline` 检测到的活动槽位 `boot_a` 或 `boot_b`，写入前校验 `ANDROID!` 魔数、分区容量与 SHA256，自动备份当前槽位至 `/var/backups/tb710fu-update/`（保留最近 3 份，不动 `/boot/tbboot/`），写入后清缓存回读复验 SHA256，异常自动回滚；设置页内置一键回滚入口。
- **零常驻开销**：`tb-updaterd` 采用 systemd socket 按需激活（`/run/tb-updater/control.sock`），空闲 180 秒自动退出，平时零内存占用。
- **原生 GNOME 51 体验**：`libtb-settings-updater.so` 自动接入现有 `/usr/local/bin/gnome-control-center` 的 `libtb-settings-*.so` 链式加载，注入 **设置 → 系统** 入口并推入原生 `AdwNavigationPage` 子页；后台定时检查由 `tb-update-check.timer` 驱动，只弹通知不擅自自动装。

## 电脑端一键发版（`publish/tb-publish`）

### 1. 首次准备 GitHub Token

把具有 `deinthoedoka/tb710fu-update` `Contents: Read and write` 权限的 PAT 写入：

```bash
mkdir -p ~/.config/tb710fu
echo "ghp_你的token" > ~/.config/tb710fu/github_token
chmod 600 ~/.config/tb710fu/github_token
```

（也支持直接通过环境变量 `GITHUB_TOKEN=...` 或已登录的 `gh` CLI 自动读取。）

### 2. 发布用户态补丁包（无需手写 PKGBUILD）

把要推送的文件按目标根目录结构放进一个临时目录（例如 `stage/usr/local/bin/foo`、`stage/etc/systemd/system/foo.service`），一条命令打包并发布：

```bash
./publish/tb-publish patch \
  --name tb710fu-edge-guard \
  --version 2026.11.22-1 \
  --root ./stage \
  --desc "TB710FU 边缘防误触更新" \
  --changelog "优化边缘误触响应与校准界面" \
  --release-tag v2026.11.22
```

如需在升级后重启某个服务，加 `--install post.install`（标准 Arch `.install` 脚本）。

### 3. 发布内核 / `boot.img` 更新

```bash
./publish/tb-publish bootimg \
  --bootimg /path/to/boot_signed.img \
  --version 7.2.6.20261122-1 \
  --modules /path/to/lib/modules/7.2.6-tb710fu \
  --changelog "修复 kShim 9008 SDI 调试状态" \
  --release-tag v2026.11.22-kernel
```

平板安装该包时会自动校验、备份原槽位、刷写并回读复验 SHA256，并在设置页提示「需要重启以完成更新」。

### 4. 发布标准 PKGBUILD 或已有 `.pkg.tar.zst`

```bash
./publish/tb-publish pkgbuild ./my-pkg-dir --changelog "更新说明"
./publish/tb-publish add-pkg ./tb710fu-foo-1.0-1-aarch64.pkg.tar.zst
```

### 5. 可选：启用 GPG 强签名校验

```bash
# 电脑端生成专用 ed25519 密钥
./publish/tb-publish init-gpg
# 按屏幕提示把公钥导入平板并开启 Required 校验，之后发版加 --gpg-key <指纹> 或 export TB_GPG_KEY=<指纹>
```

## 平板端常用命令

```bash
tb-updater-ctl status              # 查看状态、源地址、已装包和待更新列表
tb-updater-ctl check               # 检查更新
tb-updater-ctl install             # 安装全部可用更新
tb-updater-ctl set-mirror https://ghfast.top/   # 切换加速镜像（none 为直连）
tb-updater-ctl rollback-boot       # 回滚最近一次 boot.img 备份
```
