# tb710fu-goverlay-layers — GOverlay 图层补齐（aarch64）

2026-11-19。GOverlay 1.9.4 的 **Libraries** 页有 4 项红色，本包解决其中能解决的两项。

| 项目 | 状态 | 原因 |
|---|---|---|
| vkBasalt | ✅ 本包装好 | 上游开源、代码架构无关，本机 meson 编 aarch64 |
| vkSumi | ✅ 本包装好 | 同上 |
| ReShade | ❌ 修不了 | GOverlay 装的是 Windows 代理 DLL（`dxgi.dll`/`d3d11.dll`），平板没有 wine/Proton |
| Korthos low latency | ❌ 不建议 | AUR 包 `vulkan-low-latency-layer`，自述"for AMD and NVidia"；Adreno/Turnip 没有它依赖的延迟扩展。本机已经有的 `VK_LAYER_MESA_anti_lag`（GOverlay 里叫 "AMD Anti-Lag 2 [MESA]"，绿色）就是同功能可用实现，装了反而与它互斥 |

## 为什么不能用 GOverlay 自带的 auto-install

它的下载地址是 GitHub release 里的预编译产物（`libVkLayer_vksumi.so`、
`reakjra/vkSumi` 的 `vksumi-*-x86_64.pkg.tar.zst`、`DadSchoorse/vkBasalt` 的
x86_64 包）。这些 .so 是 x86_64/i386 ELF，在 arm64 上 loader `dlopen` 直接失败，
GOverlay 却会因为"文件存在"把状态标成绿色——比红着更糟。所以必须本地编。

## 包内容

| 文件 | 作用 |
|---|---|
| `usr/lib/libvkbasalt.so` | vkBasalt 0.3.2.10（CAS / FXAA / SMAA / deband / ReShade FX） |
| `usr/lib/libVkLayer_vksumi.so` | vkSumi 0.1.0（饱和度/对比度/振动/色盲滤镜） |
| `usr/share/vulkan/implicit_layer.d/vkBasalt.json` | 图层 manifest；`library_path` 已改成绝对路径 `/usr/lib/libvkbasalt.so` |
| `usr/share/vulkan/implicit_layer.d/vksumi.json` | 同上 |
| `usr/bin/vksumi-toggle` | vkSumi 上游自带的开关脚本 |
| `usr/share/vkBasalt/vkBasalt.conf.example` | 上游默认配置示例（GOverlay 会在 `~/.config/vkBasalt/vkBasalt.conf` 自己写一份） |

两个 manifest 都带 `enable_environment`（`ENABLE_VKBASALT=1` / `ENABLE_VKSUMI=1`），
**系统级安装也不会影响任何没显式开启的 Vulkan 程序**。GOverlay 启动游戏时会自己加这些
环境变量。

## 构建方法（可复现）

在平板上（Arch Linux ARM，已装 `gcc` `meson` `ninja` `glslang` `vulkan-headers`
`spirv-headers` `libx11`）：

```sh
# vkBasalt 0.3.2.10 —— 用官方 release tarball（与 AUR 同源，sha256 一致）
curl -LO https://github.com/DadSchoorse/vkBasalt/releases/download/v0.3.2.10/vkBasalt-0.3.2.10.tar.gz
sha256sum vkBasalt-0.3.2.10.tar.gz   # eb196ff446fa36ec0ca99c4406d753c1fa210afddeec5e7a76e1c2e74ed605e3
tar xzf vkBasalt-0.3.2.10.tar.gz && cd vkBasalt-0.3.2.10
meson setup build --prefix=/usr --libdir=lib --buildtype=release
ninja -C build
DESTDIR=/tmp/stage-vkb ninja -C build install

# vkSumi 0.1.0
curl -LO https://github.com/reakjra/vkSumi/archive/refs/tags/v0.1.0.tar.gz
sha256sum v0.1.0.tar.gz              # f05b96b52a81b115d490a1959ffdcf7e3125be5d364139efa147c9802c5095ae（与 AUR 一致）
tar xzf v0.1.0.tar.gz && cd vkSumi-0.1.0
meson setup build --prefix=/usr --libdir=lib --buildtype=release
meson compile -C build
DESTDIR=/tmp/stage-vks meson install -C build
```

坑：vkBasalt 编 `src/reshade` 时需要 `spirv/unified1/spirv.hpp`，Arch ARM 上只有
`glslang` 不带它，得额外装 `spirv-headers`（纯头文件、无依赖、版本与 glslang 同为 1.4.363.0）。

产物 sha256（本次构建，`files/` 里的就是这两个文件）：

```
74fe2e65d94e2497ec04ed7b2b8ee9508f0115933733901953939fc07d268925  libvkbasalt.so
6de7a11fc0717815691cd5f703346ddda74b9aedeec885a6f893cd0b54cf545b  libVkLayer_vksumi.so
```

## 实测（2026-11-19，平板本机）

```
# vkBasalt：真实 swapchain，Turnip Adreno 750
ENABLE_VKBASALT=1 vkcube --c 20
  vkBasalt info: config file: /home/alarm/.config/vkBasalt/vkBasalt.conf
  vkBasalt info: toggleKey = Home / enableOnLaunch = True
  rc=0

# vkSumi
ENABLE_VKSUMI=1 vkcube --c 20
  [vksumi] config loaded (1 file)
  [vksumi] vksumi attached to swapchain 500x500 (format 97, 3 images)
  rc=0
```

loader 侧：`VK_LOADER_DEBUG=layer vulkaninfo --summary` 能看到
`Insert instance layer "VK_LAYER_VKBASALT_post_processing"` 和
`"VK_LAYER_vksumi_color_grading"`。vkBasalt 会有一条无害警告（图层声明 api 1.3，
应用用 1.4）。

## 安装

```sh
scp -r deploy/goverlay-layers root@<tablet>:/tmp/
ssh root@<tablet> -- /tmp/goverlay-layers/install.sh
```

幂等；被替换的文件备份到 `/var/backups/tb710fu-goverlay-layers/<时间戳>/`。

## 回滚

```sh
rm /usr/lib/libvkbasalt.so /usr/lib/libVkLayer_vksumi.so
rm /usr/share/vulkan/implicit_layer.d/vkBasalt.json /usr/share/vulkan/implicit_layer.d/vksumi.json
rm /usr/bin/vksumi-toggle /usr/share/vkBasalt/vkBasalt.conf.example
ldconfig
```

## 已知边界

- 这两个包**不受 pacman 管理**（Arch ARM 源里没有对应包），升级要重编重装。
- vkBasalt 的 ReShade FX 效果需要 `reshade-shaders`，GOverlay 会自己往
  `~/.config/vkBasalt/` 下同步；本包不带 shader。
- vkSumi 0.1.0 是早期版本，配置文件格式见上游 `vkSumi.conf.example`。
