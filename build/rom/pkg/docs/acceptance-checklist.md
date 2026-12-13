# 验收测试清单与日志模板

每台设备一次完整验收应逐项打勾;命令均在平板(控制台/ssh)执行,除非注明电脑侧。

## A. 包与刷入(电脑侧)

| # | 项目 | 方法 | 通过判据 |
| --- | --- | --- | --- |
| A1 | 包完整性 | `sha256sum -c checksums.txt` / `check_env.ps1` | 全部 OK,无 mismatch |
| A2 | 设备识别 | `fastboot getvar product/unlocked/current-slot` | topaz_prc_wifi / yes / a |
| A3 | 刷入流程 | flash_single 或 flash_dual 全程 | 平板屏显 INSTALL-OK,脚本输出 done |
| A4 | boot_a 写入校验 | 安装器屏幕 | `boot_a verified: <sha>` 与期望一致 |

## B. 开机与系统形态

| # | 项目 | 方法 | 通过判据 |
| --- | --- | --- | --- |
| B1 | single 首启 | 直接开机 | 8 s 内进 GNOME,无菜单 |
| B2 | dual 首启菜单 | 开机按住音量键选择 | ZUXOS/Arch 两项;默认 Arch;选 ZUXOS 能进 Android 出厂 OOBE |
| B3 | dual 切换 | 反复两侧各重启 ≥3 次 | 无进 fastboot 循环(slot-retry 正常) |
| B4 | 挂起/唤醒 | 短按电源(熄屏锁屏)→ 再按唤醒 | 可唤醒;长按 ≥1 s 出菜单 |

## C. 容量识别(见 storage-matrix.md)

| # | 项目 | 通过判据 |
| --- | --- | --- |
| C1 | `lsblk` arch 容量 ≈ 矩阵值(±5%) | |
| C2 | `df -h /` 与 lsblk 一致 | |
| C3 | dual:userdata 存在且类型 GUID 为 A03A;Android 设置→存储 与分配一致 | |
| C4 | 安装器屏幕打印的 `userdata extent`/`planned arch` 已记录进日志模板 | |

## D. 排除项(必须全部不存在)

| # | 项目 | 命令 | 通过判据 |
| --- | --- | --- | --- |
| D1 | 包级断言 | `tb-verify-clean.sh` | `VERIFY-CLEAN: PASS` |
| D2 | pacman 库 | `pacman -Qs 'localsend|linuxqq|zcode'` | 空 |
| D3 | 本体 | `ls /opt` | 无 localsend/QQ/ZCode;`which zcode` 无结果 |
| D4 | 桌面条目 | `ls /usr/share/applications ~/.local/share/applications` | 无 zcode/localsend/qq/droidloom-5a64840e*.desktop |
| D5 | 数据残留 | `find /home /var/lib -iname '*localsend*' -o -iname '*zcode*' -o -iname '*qq*'`(排除 Steam) | 空 |
| D6 | 荒野乱斗 | cell 初始化后 `droidloomctl list` / Android 抽屉 | 无该应用;`ls /var/lib/droidloom/users/1000/data` 初始仅出厂 |

## E. 隐私(首启即干净)

| # | 项目 | 通过判据 |
| --- | --- | --- |
| E1 | Steam 首启 | 出现登录窗;`ls ~/.local/share/Steam` 无 userdata/config/ssfn*/loginvdf;steamapps 空 |
| E2 | Firefox 首启 | 全新 profile(无书签/登录/扩展);`ls ~/.mozilla` 此时才新建 |
| E3 | Wi-Fi | 系统连接列表为空,需手动连接 |
| E4 | 蓝牙 | 无配对记录 |
| E5 | 身份标识 | 首次开机后 machine-id/SSH host key 重新生成(装机前为空) |

## F. 保留项可用

| # | 项目 | 通过判据 |
| --- | --- | --- |
| F1 | Firefox/Nautilus/Console/设置/软件中心(Shelly)/APK 安装器 | 能启动、能基本操作 |
| F2 | Steam | 能登录(输入自己的账号),下载 ARM64 原生游戏 |
| F3 | droidloom | 首次拉起几分钟初始化 cell;装 APK 可运行 |
| F4 | 自动亮度/刷新率/旋转/电源键 | 与 README §5 一致 |

## G. 回滚与校验

| # | 项目 | 通过判据 |
| --- | --- | --- |
| G1 | boot 回滚演练(可选,用备用机/备份) | 原厂 boot_a 可回刷并进 ZUXOS |
| G2 | 全部产物 SHA256 | checksums.txt + 包 .sha256 记录在案 |

## 日志模板(每次验收复制一份)

```
设备型号/TB710FU 区域版本:
RAM/存储配置:            (8/12 GB,128/256/512 GB)
刷入模式:                single | dual
包版本/sha256(archive):
刷入日期/时间:
安装器打印 userdata extent: / planned arch:
A1..A4: ☐ ☐ ☐ ☐
B1..B4: ☐ ☐ ☐ ☐
C1..C4: ☐ ☐ ☐ ☐
D1..D6: ☐ ☐ ☐ ☐ ☐ ☐
E1..E5: ☐ ☐ ☐ ☐ ☐
F1..F4: ☐ ☐ ☐ ☐
G1..G2: ☐ ☐
异常与截图路径:
验收人:
```
