# TB710FU 麦克风打通：完成报告（2026-11-29 23:37）

## ✅ 结论：麦克风已打通，双通道实测有真实信号

```
L: min=-1303 max=1488 rms=69  zcr=0.2007
R: min=-2076 max=1513 rms=72  zcr=0.1961
每秒 RMS: 78/61/65/49/51/80/88/60   ← 自然起伏 = 真实环境声
```

默认录音源：`alsa_input.tb710fu.mic`（「TB710FU 内置麦克风」），**重启后自动恢复**。

---

## ★ 根因：SoundWire DAI 索引写错（0 应该是 1）

**决定性线索来自 `fakerUZI/tb710fu-repair-catalog`** 里已下架的
`contributions/microphone-snap1`（git 历史 `a95a559acfa8`）：

> 「早期麦克风链路又误用 **TX SoundWire DAI 0**：当前驱动把第一个 DAI 注册为播放，
> 采集从 **DAI 1** 开始。结果 WCD 从端上电，但主控采集端未配置，
> **录音只出现瞬态，随后全零**。」

这和我们观察到的症状**逐字吻合**：录音前 1 秒有一个 DC 斜坡瞬态（-3549→0），之后 29 秒全零。

**错误写法**（我第一版）：
```dts
sound-dai = <&wcd939x 1>, <&swr2 0>, <&lpass_txmacro 0>;
```

**正确写法**：
```dts
sound-dai = <&wcd939x 1>, <&swr2 1>, <&lpass_txmacro 0>;
```

改完这一个数字，录音立刻从「全零」变成「双通道真实信号」。

### 为什么之前所有排查都指向别处

TX 从机的 `Alert` 状态是**干扰项**——它是 codec 侧的状态位残留，
和 DAI 索引错误无关。改对 DAI 后 Alert 依然存在，但录音已经正常。
我为此浪费了大量时间在 SoundWire 端口配置、PCD 表、source_ports 位图上。

**教训：症状（前 1 秒瞬态 → 全零）比状态位（Alert）更有诊断价值。**

---

## 一、最终改动清单

### 1.1 DTB（`sm8650-lenovo-tb710fu-kshim.dts`）

```dts
		audio-routing = "IN1_HPHL", "HPHL_OUT",
				"IN2_HPHR", "HPHR_OUT",
				"AMIC1", "MIC BIAS1",
				"AMIC2", "MIC BIAS2",
				"AMIC3", "MIC BIAS3",
				"AMIC4", "MIC BIAS3",
				"AMIC5", "MIC BIAS4",
				"TX SWR_INPUT0", "ADC1_OUTPUT",
				"TX SWR_INPUT1", "ADC2_OUTPUT",
				"TX SWR_INPUT2", "ADC3_OUTPUT",
				"TX SWR_INPUT3", "ADC4_OUTPUT";

		wcd-playback-dai-link {
			link-name = "WCD Playback";
			cpu      { sound-dai = <&q6apmbedai RX_CODEC_DMA_RX_0>; };
			codec    { sound-dai = <&wcd939x 0>, <&swr1 0>, <&lpass_rxmacro 0>; };
			platform { sound-dai = <&q6apm>; };
		};

		wcd-capture-dai-link {
			link-name = "WCD Capture";
			cpu      { sound-dai = <&q6apmbedai TX_CODEC_DMA_TX_3>; };
			codec    { sound-dai = <&wcd939x 1>, <&swr2 1>, <&lpass_txmacro 0>; };
			platform { sound-dai = <&q6apm>; };
		};
```

- 产物 sha256 `363355741568472a…`，部署 `/boot/sm8650-lenovo-tb710fu.dtb`
- 原始备份 `/var/backups/sm8650-lenovo-tb710fu.dtb.bak-20261129`（sha `747c9f98…`）

### 1.2 开机路由（`/usr/local/bin/tb-mic-route`）

走原厂 + fakerUZI 验证过的双麦路径：

| 麦克风 | 模拟输入 | ADC | SWR 输入 | DEC |
|---|---|---|---|---|
| 内建麦 1 | AMIC1 | ADC1 | TX SWR_INPUT0 | DEC0 |
| 内建麦 2 | **AMIC3** | ADC2 | TX SWR_INPUT1 | DEC1 |

```sh
ADC1 MUX=CH1_AMIC1 / ADC1=12 on / ADC1_MIXER=on / TX0 MODE=ADC_LP
TX DEC0 MUX=SWR_MIC / TX SMIC MUX0=SWR_MIC0 / TX_DEC0=96
TX_AIF1_CAP Mixer DEC0=on

ADC2 MUX=CH2_AMIC3 / ADC2=12 on / ADC2_MIXER=on / TX1 MODE=ADC_LP
TX DEC1 MUX=SWR_MIC / TX SMIC MUX1=SWR_MIC1 / TX_DEC1=96
TX_AIF1_CAP Mixer DEC1=on

MultiMedia3 Mixer TX_CODEC_DMA_TX_3=on
```

服务 `~alarm/.config/systemd/user/tb-mic-route.service`（enabled/active，
`Before=pipewire.service`，脚本自带 `/proc/device-tree/sound/wcd-capture-dai-link`
存在性检查，回退到扬声器-only DTB 时自动跳过）。

### 1.3 用户态（`/etc/pipewire/pipewire.conf.d/52-tb710fu-mic.conf`）

直绑 `hw:0,2` 为 `alsa_input.tb710fu.mic`，`priority.session = 2500`。

绕开 ACP 的原因：本板刻意跑 `pro-audio`（`/etc/wireplumber/wireplumber.conf.d/50-tb710fu-audio.conf`，
走 UCM HiFi 会丢扬声器 sink + Steam 音频模块崩溃），ACP 探测 `pro-input-2` 时
DAPM 未就绪 → 节点被标 `disabled`。

---

## 二、验证记录

| 项 | 结果 |
|---|---|
| 重启后路由服务 | `active` ✅ |
| 麦克风源 | `alsa_input.tb710fu.mic` ✅ |
| 默认录音源 | `pactl get-default-source` = 上面那个 ✅ |
| ALSA `arecord hw:0,2` | 双通道真实信号 ✅ |
| PipeWire `parecord` | 双通道真实信号 ✅ |
| 每秒 RMS 起伏 | 49~88 自然波动（非固定伪数据）✅ |
| 扬声器 | 未受影响 ✅ |

### 关于 TX 从机 `Alert`（不影响功能）

`/sys/bus/soundwire/devices/sdw:3:0:0217:010e:00:3/status` 仍显示 `Alert`，
但**录音功能完全正常**。这是 codec 侧的状态位残留，与数据通路无关。
反证：改对 DAI 索引前 Alert + 全零，改后 Alert + 正常录音。

---

## 三、回滚

```bash
# DTB
ssh root@<tablet-ip> 'cp /var/backups/sm8650-lenovo-tb710fu.dtb.bak-20261129 \
    /boot/sm8650-lenovo-tb710fu.dtb && sync && reboot'

# 用户态
ssh root@<tablet-ip> 'rm -f /etc/pipewire/pipewire.conf.d/52-tb710fu-mic.conf'
ssh root@<tablet-ip> 'su - alarm -c "systemctl --user disable --now tb-mic-route.service"'
ssh root@<tablet-ip> 'rm -f /usr/local/bin/tb-mic-route'

# 开机路由脚本自带保护：回退到无 capture 链路的 DTB 时会直接 exit 0
```

---

## 四、致谢与参考

- **`fakerUZI/tb710fu-repair-catalog`** — `contributions/microphone-snap1`
  （git 历史 `a95a559acfa8`）：提供了 DAI 索引的根因说明、DTB 变更补丁和验证过的路由脚本。
  这是本问题的**决定性突破**。
- 原厂 `vendor_a.img` 的 `mixer_paths_pineapple_aim.xml` — 确认麦克风接 AMIC 而非 SWR DMIC。
- `SpendyYT/tb710fu-linux` 与 `sm8650-hdk.dts` — 提供 capture dai-link 的基础模板。

---

## 五、文件清单

| 文件 | 说明 |
|---|---|
| `sm8650-lenovo-tb710fu-kshim.dtb` | 已上板 DTB（sha `363355741568472a…`） |
| `sm8650-lenovo-tb710fu-kshim.dts.audio` | DTS 源 |
| `dts.patch` | 相对原文件的 diff |
| `tb-mic-route.sh` | 开机路由脚本 |
| `tb-microphone-init-fakerUZI` | 上游参考脚本（留档对照） |
| `tb-mic-route.service` | systemd 用户服务 |
| `52-tb710fu-mic.conf` | PipeWire 直绑 capture PCM |
