# 九宫格（T9）拼音 OSK 原型 — tb710fu

GNOME Shell 51.1 + ibus-rime 的九宫格方案，**零刷机、零重编 gnome-shell**。

## 为什么能这么做

上游 `js/ui/keyboard.js` 的布局加载是纯资源路径：

```
Keyboard._updateKeys()
  → controller.getCurrentGroup()        # rime 源返回 xkbId = 'us'
  → Keyboard._updateLayout(group, purpose)
  → new KeyboardModel(group)            # resource:///org/gnome/shell/osk-layouts/<group>.json
```

所以两条杠杆：

1. **GLib `G_RESOURCE_OVERLAYS`** 可以把 `zh-9key.json` 注入
   `/org/gnome/shell/osk-layouts/` 资源前缀（已在本机用 PyGObject 实验证实：
   新增文件可读、`us.json` 原文件不受影响、缺失文件正常抛错）。
2. 扩展里临时把 `getCurrentGroup()` 的返回值换成 `zh-9key`，其余（purpose 特殊布局、
   回退链）全部保持上游行为。overlay 没配时加载失败 → 上游自动回退 `us`，不炸。

## 组件

| 路径 | 作用 |
|---|---|
| `osk-overlay/zh-9key.json` | 九宫格布局（3×4 数字格 + 中文标点符层），每行宽度和 = 3.0 |
| `env.d/osk-9key.conf` | `G_RESOURCE_OVERLAYS` 环境变量（systemd user 会话读取） |
| `extension/` | v9.1 fork：加「九」开关按钮 + 布局劫持 |
| `optional-clover/` | 四叶草九宫格 schema + 词库（**备选，不装**） |

> **★ 平板自带 t9 了**：2026-11-24 装的 Dvel「中文九键」`t9.schema.yaml`
> （`__include: rime_ice.schema.yaml`，与雾凇同词库、同习惯），`build/t9.prism.bin` 已编译。
> 所以默认走它，`optional-clover/` 只在 t9 不可用时手动装。
>
> ⚠️ 另一个坑：`t9.schema.yaml` 的 `engine/processors` 里有 `t9_processor`，
> 而 Arch 的 librime 没有这个插件（只有 charcode/lua/octagram/predict/proto）。
> librime 对未知组件是**静默跳过**（deploy 退出码 0、无报错），所以输入框里
> 预编辑会显示原始数字串而不是拼音。前端补救靠 `lua/t9_preedit.lua`
> （仓输入法/iRime 用），ibus-rime 里需要在 schema 加
> `- lua_filter@*t9_preedit`。**这是上板后要盯的第一个现象。**

## 布局怎么选中九宫格

ibus-rime 只暴露一个 `rime` 引擎，当前 schema 名字在 `InputMode` 属性的 label 里
（「中文九键」/「雾凇拼音」）。扩展读这个 label：

- label 匹配 `九键|九宫|t9` → 强制 `zh-9key` 布局（该 button 隐藏，无需手动开）
- 其他 rime schema → 跟随候选栏「九」按钮手动开关（默认关）
- 非 rime 源（英文 xkb）→ 永远原生 QWERTY

## 九宫格原理（四叶草 schema 自带）

```yaml
speller:
  alphabet: 'zyxwvutsrqponmlkjihgfedcba1234567890'   # 数字也是合法输入
  algebra:
    - xlit|12345|+_*^0|                              # 1-5 = 声调消歧标记（可选）
    - xlit/abcdefghijklmnopqrstuvwxyz/222...9999/    # 字母 → 数字键
    - derive/[+_*^0]//                               # 声调标记可省略
```

即：按 `2` 等于按 `a|b|c`，按 `2 4 3` 可出「爱/才/白…」，加 `1`-`5` 补声调可精确收敛。
九宫格布局只是往引擎喂数字键，消歧全在 schema 里。

## 安装

```bash
cd work/osk-rime-20261129/ninekey
./install.sh          # 推布局 + env.d + rime 词库 + 扩展
```

然后平板上：

```bash
# 1. 注销重登（Wayland 必须重读 environment.d）
# 2. 启用扩展
gnome-extensions enable tb-osk-ninekey@tb710fu
# 3. 重建 rime（首次编译 prism 约 1-2 分钟）
ibus-daemon -drx
ls -la ~/.config/ibus/rime/build/clover_jiugong.prism.bin
```

## 验收

1. `echo $G_RESOURCE_OVERLAYS` 在桌面终端里应显示
   `/org/gnome/shell/osk-layouts=/home/alarm/.local/share/osk-layouts-9key`
2. 弹键盘 → 候选栏应出现「九」按钮；点亮后键盘变成 3×4 数字格
3. 按 `2 4 3` → 候选栏出拼音 + 候选词，可翻页
4. 按空格 = 选首候选；长按数字键出字母/标点子键
5. 点「符」→ 中文标点层；点「ABC」回数字格
6. 切到英文（xkb us）→ 键盘自动变回 QWERTY（这是扩展里 rime-only 判断）

## 回滚

```bash
rm -rf ~/.local/share/osk-layouts-9key \
       ~/.config/environment.d/osk-9key.conf \
       ~/.local/share/gnome-shell/extensions/tb-osk-ninekey@tb710fu \
       ~/.config/ibus/rime/clover_jiugong.schema.yaml \
       ~/.config/ibus/rime/clover*.yaml ~/.config/ibus/rime/huayu.dict.yaml
rm -f ~/.config/tb-osk-ninekey
# 再 ibus-daemon -drx 并注销重登
```

v9.1 原扩展（`ibus-osk-optimization@gnome.mmoe.work`）不受影响，可继续单独用。
注意：两个扩展都会改候选栏，**不要同时启用**（fork 已包含 v9.1 全部功能）。

## 已知未做（等验证后再谈）

- 长按循环选字母（2→a→b→c 多点触控）——上游 Key 只有长按弹子键，没有连击计数
- 数字键帽 "2abc" 的副标签渲染：目前 label 直接显示 "2abc"，若觉得挤可改双行样式
- 简繁切换按钮（schema 里 `zh_simp_s2t` 开关已就位，加个按钮即可）
- 九宫格专属皮肤（键高、间距按手指尺寸调）
