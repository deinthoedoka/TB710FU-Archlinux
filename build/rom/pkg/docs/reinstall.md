# 重装 / 单↔双互换

安装专用 boot 的 initramfs 会**优先启动 UFS 上已存在的 `arch` 分区**(而不是走
NBD 安装器),并且 dual 安装器遇到 `arch` 会拒绝执行。因此任何"设备已经刷过本包"
的再安装(重装单系统、single→dual、dual→single)都要先在**运行中的平板**上做一步
GPT 改名:

```sh
# 平板上(控制台或 ssh root)
sudo CONFIRM=yes /usr/local/bin/tb-prepare-reinstall.sh
```

它做的事:

1. 备份当前 GPT 到 `/root/gpt-sda-before-reinstall-<时间>.gpt`(打印 sha256);
2. 把 `arch` 分区条目改名回 `userdata`,并把类型 GUID 恢复为 Android userdata
   (`1B81E7E6-F50D-419B-A739-2AEEF8DA3335`,dual 时 ZUXOS 才会接管格式化);
3. **只改 GPT 元数据**,文件系统与字节不动 —— 旧系统此刻还能继续用,直到下一次
   安装把整块格式化。

之后:关机 → 电源+音量下 进 bootloader → 插 USB → 跑 `flash_single` 或 `flash_dual`。
两条路径都会把它当作"stock 布局"处理:

- `single`:改名回 `arch`、扩展到磁盘可用末尾、mkfs、rsync;
- `dual`:缩 userdata(Android ≥40 GiB)、尾部建 arch、清零 userdata/metadata 头部
  (Android 恢复出厂)。

## 常见场景

| 现在 | 想要 | 步骤 |
| --- | --- | --- |
| single 已装 | single 重装 | prepare-reinstall → flash_single |
| single 已装 | dual | prepare-reinstall → flash_dual(Android 出厂首启)|
| dual 已装 | single | prepare-reinstall → flash_single |
| dual 已装 | dual 重装 | prepare-reinstall → flash_dual |
| 出厂 stock | 任意 | 直接 flash,无需 prepare |

prepare 脚本检测到已经是 `userdata` 时是幂等的(直接退出);检测到 `arch` 与
`userdata` 并存(异常布局)会拒绝并提示看 `risks.md`。
