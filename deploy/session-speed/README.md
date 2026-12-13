# 开机提速·会话段（deploy/session-speed）

2026-11-19 冷开机实测（journal 双锚点），把"图形目标→桌面"这段的黑屏拆开：

| 时间（上电起） | 屏幕现象 | 内容 |
| --- | --- | --- |
| 0 → ~38s | logo / KShim 菜单 | 固件窗口（XBL 0.83s，其余 ABL/shim 占比待视频分解，见 [[tb710fu-boot-speed]]） |
| 38.0 → 40.5s | **黑底白字"瞬间就没了"** | Arch 内核 fbcon（simpledrm），进来 3ms 就有字，只可见 **2.4s** |
| 40.5 → ~58.5s | **长黑屏 ~18s** | msm_drm 接管后控制台 blit 损坏（`sys_imageblit: framebuffer is not in virtual address space`）→ 面板 cycle（41.7-43.0）→ gdm 45.0 → **PAM 白等 10.3s** → shell 57-58.3 |
| ~58.5 → 61s | "白底黑字" | GNOME 桌面第一帧：浅色默认底+图标/顶栏，壁纸加载后转暗 |

本包处理黑屏段里两个 Linux 侧的洞：

1. **gdm-autologin keyring 白等 ~10.3s（大头）**
   证据链：`pam_gnome_keyring`（session 阶段 auto_start）等 keyring 守护进程
   握手；用户 socket 45.8s 就绪、`Started GNOME Keyring daemon` 每次开机都在
   **55.3-57.6s**，USER_START 随后才完成；解锁**必然失败**——自动登录没有口令，
   journal 里 gdm-autologin 的 "couldn't unlock the login keyring" 9 次开机全败，
   唯一一次成功是 gdm-password 手动登录（输入了口令）。
   修复：`/etc/pam.d/gdm-autologin` 遮蔽 `/usr/lib/pam.d/gdm-autologin`
   （gdm 51.1.1-1），去掉 `-session` 阶段两行 keyring 模块（gkr+oo7）。
   守护进程改由会话内首次访问 socket 激活按需拉起，功能不变（反正每次都解不开）。
   手动登录（gdm-password）的 keyring 集成不受影响。

2. **tb-audio-init 挪出 multi-user 关键路径（-1.9s）**
   critical chain：`multi-user ← tb-audio-init(+1.875s) ← sound.target`，
   audio-init 等 `/proc/asound/card0/pcm0p/sub0/status` 的 1s 轮询把
   multi-user→gdm→会话整条链拖慢。修复：want 从
   `multi-user.target.wants` → `graphical.target.wants`（与 gdm 平行跑；
   `After=sound.target` 与 after-sound.conf 排序保留）。

预期：USER_START 从内核+18.1s → ~+7.5s，桌面从内核 **+23.5s → ~+13s**；
黑屏段 ~18s → ~9s。

## 2026-11-19 部署后实测修正

- **tb-audio-init 挪链生效**：multi-user @6.83s，critical chain 头部变为
  tb-bt-state-restore(+2.33s)，音频不再挡 multi-user→gdm。
- **PAM keyring 结论修正**：去掉 `pam_gnome_keyring` 后 gdm worker 的
  PAM 会话段依旧 ~11s（44.56→55.55，与修复前 11.08s 持平）——keyring 守护进程
  的激活只是这 11s 的**伴随现象**（在卡点末尾才被连接），真正的 11s 在
  **gdm 内部**（journal 无声、无 greeter 会话、USER_START 是 gdm 自己的 audit）。
  本修复仍保留：省掉每次必然失败的 keyring 解锁尝试，守护进程改按需拉起，
  无副作用。11s 的定位手段 = `/etc/gdm/custom.conf` 加 `[debug] Enable=true`。
- 本次开机桌面实测 ~mono 78s 才可见：首帧 commit 失败（间歇性）由
  display-heal 10/20/35s 梯子拯救——梯子偏慢，收紧可减惩罚（未做）。

## 安装 / 回滚

```sh
./install.sh            # root，在平板上跑；幂等；下次开机生效
DRY_RUN=1 ./install.sh
```

回滚：

```sh
rm /etc/pam.d/gdm-autologin                     # 回到包内 PAM 文件
ln -s /etc/systemd/system/tb-audio-init.service \
      /etc/systemd/system/multi-user.target.wants/
systemctl daemon-reload
```

## 验证（下次开机）

```sh
journalctl -b -o short-monotonic | grep -E "USER_START|Started GNOME Keyring daemon|gkr-pam"
# 预期：USER_START 在 graphical.target 附近（<内核+10s），gkr-pam 消息消失
journalctl -b -o short-monotonic | grep "Started GNOME Keyring daemon"
# 预期：守护进程在会话内按需拉起（时间不定，不再挡 USER_START）
systemd-analyze critical-chain multi-user.target   # 预期不再有 tb-audio-init
systemd-analyze critical-chain gdm.service
```

## 已知未修（记录）

- **msm fbcon blit 损坏**（40.8s `sys_imageblit: framebuffer is not in
  virtual address space`）：msm_drm 的 fbdev 缓冲没有 CPU 映射，控制台从
  40.5s 起不再渲染任何东西——只是文字可见性问题（不省时间），修复要动内核
  msm fbdev vmap，暂不做。
- 内核文字窗口只有 2.4s（38.0→40.5）是 simpledrm→msm_drm 交接的固有行为，
  交接本身 ~0.3s，不动。
