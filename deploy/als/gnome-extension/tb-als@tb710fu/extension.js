// TB710FU 自动亮度（GNOME Shell 扩展）
//
// 为什么不用 gnome-settings-daemon 自带的 ambient 逻辑：
//   gsd 把读数按「启动时的光照 ×1.5」做线性归一化，再以 10Hz 把目标丢给
//   shell；光照稍一变化就会在两条写回路径之间来回推，亮度表现为 1~2 秒一次
//   的抽动。这里改成：对数曲线定目标、对数域低通抑噪、目标值再做指数逼近，
//   每一步都是小步，观感匀速。
//
// 执行器走 shell 自己的 brightnessManager：先把 scale.value 同步成目标值（不
// 触发归一化），再 setBacklight()，这样 shell 的「用户亮度」和硬件始终一致，
// 不会出现 gsd 那种 udev 回写导致的漂移。
//
// 模式支持（session-modes: user / unlock-dialog / gdm）：
//   - user：正常运行，手动调亮度 0.7s 后写入学习档案。
//   - unlock-dialog / gdm：正常运行；手动调亮度仅临时暂停自动调节、不抢回，
//     不写入学习档案（解锁或下次亮屏恢复自动调节）。
//   - gdm：只读加载 /var/lib/tb-als/profile.json（由 tb-sync-als 同步）。
//   - 熄屏（PowerSaveMode / PrepareForSleep / bl_power!=0）暂停；亮屏后清空
//     旧光感缓存并进入短时快速追赶，约 0.5~1s 平滑到位后恢复细腻防抖。

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const POWER_SCHEMA = 'org.gnome.settings-daemon.plugins.power';
const SENSOR_NAME = 'net.hadess.SensorProxy';
const SENSOR_PATH = '/net/hadess/SensorProxy';
const SENSOR_IFACE = 'net.hadess.SensorProxy';
const BL_POWER_PATH = '/sys/class/backlight/sy7758-backlight/bl_power';

const TICK_MS = 100;             // 控制周期（10Hz，和旧 daemon 一致）
const SENSOR_POLL_MS = 500;      // 正常传感器读取周期
const SENSOR_POLL_FAST_MS = 200; // 亮屏/启动快速追赶期传感器读取周期
const LUX_TAU_S = 1.2;           // 正常对数域 EMA 时间常数
const LUX_TAU_FAST_S = 0.25;     // 快速追赶期 EMA 时间常数
const RAMP_TAU_S = 0.70;         // 正常目标值指数逼近时间常数
const RAMP_TAU_FAST_S = 0.25;    // 快速追赶期目标值指数逼近时间常数
const MAX_STEP = 0.012;          // 正常单步最多 1.2%（约 49/4080），肉眼基本看不出台阶
const MAX_STEP_FAST = 0.05;      // 快速追赶期单步最多 5%（约 0.5~1s 丝滑到位）
const FAST_WINDOW_US = 2000000;  // 快速追赶最长 2.0s（收敛后提前结束）
const WAKE_SETTLE_US = 150000;   // 亮屏后 150ms 等待皮套/背光上电，跳过合盖残留 0 lx
const TARGET_DEADBAND = 0.010;   // 目标差 <1% 不动
const DIM_DEADBAND = 0.004;      // 已知目标与实测差 <0.4% 不动

// 曲线锚点：(log10(lux), 亮度 0..1)
//
// v2 曲线（2026-11-24）：在 sRGB 感知空间近似线性 + 暗端软膝。
// 旧 v1 曲线的病：每 10 倍光照的感知增量 0.1→1 只有 3.5、100→1000 却达 20.9，
// 两头几乎不动中间猛跳 3 倍 —— 黄昏乱跳、夜间和正午反而没反应。
// 新曲线把感知增量拉到 ~12 一条线，并把高光端从 92% 降到 82%（户外不再一上来顶满）。
// 生成方式见 reports/tb710fu-als-curve-upstream-survey-20261124.md §3.2。
const CURVE = [
    [-1.30, 0.0600],   // ~0.05 lux -> 6.0%
    [0.00, 0.1412],    // ~1 lux    -> 14.1%
    [0.50, 0.2023],    // ~3 lux    -> 20.2%
    [1.00, 0.2739],    // ~10 lux   -> 27.4%
    [1.50, 0.3435],    // ~32 lux   -> 34.4%
    [2.00, 0.4217],    // ~100 lux  -> 42.2%
    [2.50, 0.5088],    // ~316 lux  -> 50.9%
    [3.00, 0.6048],    // ~1000 lux -> 60.5%
    [3.50, 0.7099],    // ~3162 lux -> 71.0%
    [4.00, 0.8243],    // ~10000 lux-> 82.4%
    [4.60, 0.9740],    // ~39811 lux-> 97.4%
    [5.00, 1.0000],    // ~100000 lux -> 100%（直射阳光封顶）
];

// 学习曲线：14 个锚点覆盖 -1.5..5.0 log10(lux)
const PROFILE_X0 = -1.5;
const PROFILE_STEP = 0.5;
const PROFILE_N = 14;
// 档案格式版本：2 = 旧曲线，3 = v2 感知均匀曲线。旧档案加载时自动重标定。
const PROFILE_VERSION = 3;

// 自动亮度的硬下限：暗室里也不至于全黑看不清。
const FLOOR = 0.03;

const USER_PROFILE_PATH = GLib.build_filenamev([
    GLib.get_user_config_dir(), 'tb-als-profile.json',
]);
const SHARED_PROFILE_PATH = '/var/lib/tb-als/profile.json';

const decoder = new TextDecoder();

function log10(x) {
    return Math.log10(Math.max(x, 1e-3));
}

function readBlPower() {
    try {
        const [ok, bytes] = GLib.file_get_contents(BL_POWER_PATH);
        if (!ok)
            return 0;
        const val = parseInt(decoder.decode(bytes).trim(), 10);
        return Number.isFinite(val) ? val : 0;
    } catch (e) {
        return 0;
    }
}

function curveValue(lux) {
    const v = log10(Math.max(lux, 0.05));
    if (v <= CURVE[0][0])
        return CURVE[0][1];
    for (let i = 0; i < CURVE.length - 1; i++) {
        const [x0, y0] = CURVE[i];
        const [x1, y1] = CURVE[i + 1];
        if (v <= x1)
            return y0 + (y1 - y0) * (v - x0) / (x1 - x0);
    }
    return CURVE[CURVE.length - 1][1];
}

// 用户偏移的允许幅度随基础亮度自适应：
//   - 暗端（<15%）和亮端（>80%）只给 ±12%，避免把一段压死或顶死；
//   - 中间段线性放宽到 ±35%，够表达真实偏好又不至于失控。
function maxOffsetFor(baseValue) {
    if (baseValue < 0.15 || baseValue > 0.80)
        return 0.12;
    const t = Math.min(1, Math.max(0, (baseValue - 0.15) / 0.45));
    return 0.12 + 0.23 * t;
}

function profilePos(lux) {
    const v = Math.min(Math.max(log10(Math.max(lux, 0.05)), PROFILE_X0),
        PROFILE_X0 + PROFILE_STEP * (PROFILE_N - 1));
    return (v - PROFILE_X0) / PROFILE_STEP;
}

function interpOffsets(offsets, pos) {
    const index = Math.min(Math.floor(pos), PROFILE_N - 2);
    const frac = pos - index;
    return offsets[index] * (1 - frac) + offsets[index + 1] * frac;
}

// 把某个 log10(lux) 位置允许的偏移量夹住（按该处基础亮度自适应）。
function clampOffsetAt(offset, logLux) {
    const lim = maxOffsetFor(curveValue(10 ** logLux));
    return Math.min(lim, Math.max(-lim, offset));
}

// v2 旧档案 → v3 迁移：
//
// 旧档案的偏移是相对旧曲线的绝对值（上限固定 ±70%，暗端毫无保护）。两条曲线在
// 同一 lux 下的基础亮度差得很多（旧 10 lux=14%，新 10 lux=27.4%），所以不能把
// 旧偏移直接搬过来，也不能简单按「旧实际亮度」反推 —— 那会把旧曲线的相对意图
// 在新曲线上放大成一次突变。
//
// 折中：把旧偏移按「它相对旧曲线上限的比例」缩放后搬到新曲线上，再套新限幅。
// 这样用户的相对偏好（在那档想亮一点/暗一点）保留了，绝对幅度被压到新曲线的
// 安全范围内，迁移后不会出现某一档突然跳变。
function migrateV2Offsets(oldOffsets) {
    const migrated = new Array(PROFILE_N).fill(0);
    for (let i = 0; i < PROFILE_N; i++) {
        const logLux = PROFILE_X0 + PROFILE_STEP * i;
        const raw = Number(oldOffsets[i]) || 0;
        // 旧上限是固定 0.70，按比例缩放保留相对意图
        const ratio = Math.max(-1, Math.min(1, raw / 0.70));
        const newLim = maxOffsetFor(curveValue(10 ** logLux));
        migrated[i] = clampOffsetAt(ratio * newLim, logLux);
    }
    return migrated;
}

function loadProfile(isGreeter) {
    const profile = {offsets: new Array(PROFILE_N).fill(0), migrated: false};
    const paths = isGreeter
        ? [SHARED_PROFILE_PATH, USER_PROFILE_PATH]
        : [USER_PROFILE_PATH];

    for (const path of paths) {
        try {
            const [ok, bytes] = GLib.file_get_contents(path);
            if (!ok)
                continue;
            const data = JSON.parse(decoder.decode(bytes));
            // 旧版 tb-als（KDE，0..10000 标度）的档案不兼容，直接忽略。
            if (data.version !== 2 && data.version !== PROFILE_VERSION)
                continue;
            if (!Array.isArray(data.offsets) || data.offsets.length !== PROFILE_N)
                continue;

            if (data.version === 2) {
                profile.offsets = migrateV2Offsets(data.offsets);
                profile.migrated = true;
            } else {
                profile.offsets = data.offsets.map((v, i) =>
                    clampOffsetAt(Number(v) || 0, PROFILE_X0 + PROFILE_STEP * i));
            }
            return profile;
        } catch (e) {
            // 文件不存在或格式不对，尝试下一候选路径或回退默认曲线
        }
    }
    return profile;
}

function saveProfile(profile) {
    try {
        GLib.file_set_contents(USER_PROFILE_PATH,
            JSON.stringify({version: PROFILE_VERSION, offsets: profile.offsets}));
    } catch (e) {
        console.warn(`tb-als: 保存学习数据失败: ${e.message}`);
    }
}

function learnProfile(profile, lux, value) {
    const pos = profilePos(lux);
    // 偏移量本身也按当前光照的允许幅度夹住，防止一次极端手动调整把曲线拽飞
    const lim = maxOffsetFor(curveValue(lux));
    const delta = Math.min(lim, Math.max(-lim, value - curveValue(lux)));
    const index = Math.min(Math.floor(pos), PROFILE_N - 2);
    const frac = pos - index;
    const offsets = profile.offsets.slice();

    for (let j = Math.max(0, index - 2); j < Math.min(PROFILE_N, index + 4); j++) {
        const distance = Math.abs(j - pos);
        let rate = 0;
        if (distance < 0.75)
            rate = 0.55;
        else if (distance < 1.75)
            rate = 0.30;
        else if (distance < 2.5)
            rate = 0.12;
        else
            continue;
        offsets[j] += (delta - offsets[j]) * rate;
    }

    const residual = delta - interpOffsets(offsets, pos);
    const denom = (1 - frac) ** 2 + frac ** 2;
    if (denom > 0.01) {
        offsets[index] += residual * (1 - frac) / denom;
        offsets[index + 1] += residual * frac / denom;
    }

    // 每个锚点按自己位置的基础亮度重新限幅，杜绝累积漂移把某段压死/顶死
    profile.offsets = offsets.map((v, i) =>
        clampOffsetAt(v, PROFILE_X0 + PROFILE_STEP * i));
}

export default class TbAlsExtension extends Extension {
    enable() {
        this._settings = new Gio.Settings({schema_id: POWER_SCHEMA});
        this._profile = loadProfile(this._isGreeter());
        if (this._profile.migrated && !this._isGreeter()) {
            // 旧 v2 档案已按新曲线重标定，落盘成 v3，避免每次启动重复迁移
            saveProfile(this._profile);
            console.log('tb-als: 学习档案已从 v2 迁移到 v3（按新曲线重标定）');
        }
        this._luxEma = null;
        this._ramped = null;
        this._lastSensor = 0;
        this._lastTick = GLib.get_monotonic_time();
        this._userValue = null;
        this._userSince = 0;
        this._tempOverride = false;
        this._lastLogged = -1;
        this._sawLux = false;
        this._lastApplyValue = null;
        this._lastMode = this._modeName();
        this._suspending = false;
        this._powerSaveOff = this._readPowerSaveMode() !== 0;
        this._screenOn = this._isScreenOn();
        this._fastPending = false;
        this._fastUntil = 0;
        this._wakeSettleUntil = 0;

        // Claim 由 root 的 tb-als-claim.service 常驻持有（需要 polkit 授权），
        // 这里只负责读 LightLevel。

        this._settingsId = this._settings.connect('changed::ambient-enabled',
            () => this._onEnabledChanged());

        const bm = Main.brightnessManager;
        this._bmSignal = bm?.connect('user-update', () => this._onUserUpdate()) ?? 0;

        this._sessionModeId = Main.sessionMode?.connect('updated',
            () => this._onSessionModeUpdated()) ?? 0;

        this._displayConfigSubId = 0;
        try {
            this._displayConfigSubId = Gio.DBus.session.signal_subscribe(
                'org.gnome.Mutter.DisplayConfig',
                'org.freedesktop.DBus.Properties',
                'PropertiesChanged',
                '/org/gnome/Mutter/DisplayConfig',
                'org.gnome.Mutter.DisplayConfig',
                Gio.DBusSignalFlags.NONE,
                (_conn, _sender, _path, _iface, _signal, params) => {
                    try {
                        const [, changed] = params.deepUnpack();
                        if (changed && Object.prototype.hasOwnProperty.call(changed, 'PowerSaveMode')) {
                            const raw = changed.PowerSaveMode;
                            const mode = typeof raw === 'number' ? raw : raw.deepUnpack();
                            this._powerSaveOff = mode !== 0;
                            this._syncScreenState(GLib.get_monotonic_time());
                        }
                    } catch (e) {
                        console.warn(`tb-als: PowerSaveMode handler error: ${e.message}`);
                    }
                });
        } catch (e) {
            console.warn(`tb-als: DisplayConfig subscribe failed: ${e.message}`);
        }

        this._sleepSubId = 0;
        try {
            this._sleepSubId = Gio.DBus.system.signal_subscribe(
                'org.freedesktop.login1',
                'org.freedesktop.login1.Manager',
                'PrepareForSleep',
                '/org/freedesktop/login1',
                null,
                Gio.DBusSignalFlags.NONE,
                (_conn, _sender, _path, _iface, _signal, params) => {
                    try {
                        const [sleeping] = params.deepUnpack();
                        this._suspending = Boolean(sleeping);
                        this._syncScreenState(GLib.get_monotonic_time());
                    } catch (e) {
                        console.warn(`tb-als: PrepareForSleep handler error: ${e.message}`);
                    }
                });
        } catch (e) {
            console.warn(`tb-als: PrepareForSleep subscribe failed: ${e.message}`);
        }

        this._enabled = this._settings.get_boolean('ambient-enabled');
        if (this._screenOn)
            this._enterFastCatchup(this._lastTick, false);

        this._timerId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, TICK_MS,
            () => this._tick());
        console.log(`tb-als: extension enabled (mode=${this._lastMode} ambient=${this._enabled} screenOn=${this._screenOn})`);
    }

    disable() {
        if (this._timerId) {
            GLib.source_remove(this._timerId);
            this._timerId = 0;
        }
        if (this._settingsId) {
            this._settings.disconnect(this._settingsId);
            this._settingsId = 0;
        }
        const bm = Main.brightnessManager;
        if (this._bmSignal && bm)
            bm.disconnect(this._bmSignal);
        this._bmSignal = 0;
        if (this._sessionModeId && Main.sessionMode)
            Main.sessionMode.disconnect(this._sessionModeId);
        this._sessionModeId = 0;
        if (this._displayConfigSubId) {
            Gio.DBus.session.signal_unsubscribe(this._displayConfigSubId);
            this._displayConfigSubId = 0;
        }
        if (this._sleepSubId) {
            Gio.DBus.system.signal_unsubscribe(this._sleepSubId);
            this._sleepSubId = 0;
        }
        this._sensor = null;
        this._settings = null;
        console.log('tb-als: extension disabled');
    }

    _modeName() {
        return Main.sessionMode?.currentMode ?? 'user';
    }

    _isGreeter() {
        return Boolean(Main.sessionMode?.isGreeter || this._modeName() === 'gdm');
    }

    _canLearn() {
        return this._modeName() === 'user';
    }

    _readPowerSaveMode() {
        try {
            const reply = Gio.DBus.session.call_sync(
                'org.gnome.Mutter.DisplayConfig',
                '/org/gnome/Mutter/DisplayConfig',
                'org.freedesktop.DBus.Properties', 'Get',
                new GLib.Variant('(ss)', ['org.gnome.Mutter.DisplayConfig', 'PowerSaveMode']),
                null, Gio.DBusCallFlags.NONE, 500, null);
            const [variant] = reply.deepUnpack();
            const mode = variant.deepUnpack();
            return typeof mode === 'number' ? mode : 0;
        } catch (e) {
            return 0;
        }
    }

    _isScreenOn() {
        return !this._suspending && !this._powerSaveOff && readBlPower() === 0;
    }

    _enterFastCatchup(now, withSettle) {
        this._luxEma = null;
        this._lastSensor = 0;
        this._ramped = this._current();
        this._tempOverride = false;
        this._userValue = null;
        this._lastApplyValue = null;
        this._wakeSettleUntil = withSettle ? (now + WAKE_SETTLE_US) : 0;
        this._fastPending = true;
        this._fastUntil = 0;
    }

    _syncScreenState(now) {
        const on = this._isScreenOn();
        if (on === this._screenOn)
            return on;
        this._screenOn = on;
        if (!on) {
            this._userValue = null;
            this._tempOverride = false;
            this._luxEma = null;
            this._fastPending = false;
            this._fastUntil = 0;
            this._wakeSettleUntil = 0;
            console.log('tb-als: screen off -> paused');
        } else {
            this._enterFastCatchup(now, true);
            console.log(`tb-als: screen on (mode=${this._modeName()}) -> fast catch-up`);
        }
        return on;
    }

    _onSessionModeUpdated() {
        const mode = this._modeName();
        const prev = this._lastMode;
        if (mode === prev)
            return;
        this._lastMode = mode;

        if (!this._canLearn()) {
            // 进入锁屏或受限模式：取消尚未落盘的桌面学习，重置临时手动覆盖
            this._userValue = null;
            this._tempOverride = false;
        } else {
            // 解锁回桌面：解除锁屏期的临时手动覆盖，从当前亮度平滑衔接回自动亮度
            if (this._tempOverride) {
                this._tempOverride = false;
                this._ramped = this._current();
            }
        }
        console.log(`tb-als: sessionMode ${prev} -> ${mode} (canLearn=${this._canLearn()})`);
    }

    _debug(now, message) {
        if (now - (this._lastDebug ?? 0) < 5000000)
            return;
        this._lastDebug = now;
        console.log(`tb-als: ${message}`);
    }

    _onEnabledChanged() {
        this._enabled = this._settings.get_boolean('ambient-enabled');
        this._tempOverride = false;
        this._userValue = null;
        this._ramped = this._current();
        if (this._enabled && this._screenOn)
            this._enterFastCatchup(GLib.get_monotonic_time(), false);
        console.log(`tb-als: ambient-enabled=${this._enabled}`);
    }

    _onUserUpdate() {
        if (!this._screenOn)
            return;
        const actual = this._current();
        if (actual === null)
            return;
        // 忽略自己写入的回声（正常情况下写 scale.value 时是 inhibited 的，
        // 这里只是兜底，避免把自动亮度误当成用户偏好学进去）。
        if (this._lastApplyValue !== null &&
            Math.abs(actual - this._lastApplyValue) < 0.005)
            return;

        this._lastApplyValue = null;
        this._fastPending = false;
        this._fastUntil = 0;

        if (!this._canLearn()) {
            // 锁屏 / GDM：允许临时手动调节且不抢回，但不写入学习档案
            this._tempOverride = true;
            this._ramped = actual;
            this._userValue = null;
            console.log(`tb-als: 临时手动亮度 (${this._modeName()}) ` +
                `${(actual * 100).toFixed(1)}%（暂停自动调节，不写入学习档案）`);
            return;
        }

        // 桌面用户模式：等 0.7s 稳定后学习，拖动过程不抢。
        this._userValue = actual;
        this._userSince = GLib.get_monotonic_time();
    }

    _scale() {
        const bm = Main.brightnessManager;
        if (!bm)
            return null;
        const scales = bm.scales;
        return scales.length > 0 ? scales[0] : null;
    }

    _current() {
        const scale = this._scale();
        if (!scale)
            return null;
        return Math.min(1, Math.max(0, scale.value));
    }

    _readLux() {
        // 直接 Properties.Get：GDBusProxy 的属性缓存不会跟着
        // iio-sensor-proxy 的 PropertiesChanged 更新，只有显式读取才是活的。
        try {
            const reply = Gio.DBus.system.call_sync(
                SENSOR_NAME, SENSOR_PATH,
                'org.freedesktop.DBus.Properties', 'Get',
                new GLib.Variant('(ss)', [SENSOR_IFACE, 'LightLevel']),
                null, Gio.DBusCallFlags.NONE, 500, null);
            const [variant] = reply.deepUnpack();
            const lux = variant.deepUnpack();
            if (typeof lux !== 'number' || !isFinite(lux) || lux < 0)
                return null;
            if (lux > 0)
                this._sawLux = true;
            // 0 可能是「还没数据」，也可能是真黑屋；见过真值之后才信 0。
            if (lux === 0 && !this._sawLux)
                return null;
            return lux;
        } catch (e) {
            return null;
        }
    }

    _apply(scale, value) {
        const bm = Main.brightnessManager;
        if (!bm || bm.dimming)
            return;

        // 同步 shell 的「用户亮度」和 UI 滑块，但不触发归一化/OSD 路径。
        bm._inhibitUpdates = true;
        try {
            scale.value = value;
            scale._scaleChanged = false;
            if (bm._globalScale) {
                bm._globalScale.value = value;
                bm._globalScaleChanged = false;
            }
        } finally {
            bm._inhibitUpdates = false;
        }
        this._lastApplyValue = value;
        scale.setBacklight(value);
    }

    _tick() {
        const now = GLib.get_monotonic_time();
        const dt = Math.min(1, Math.max(0.001, (now - this._lastTick) / 1e6));
        this._lastTick = now;

        // 扩展可能比 brightnessManager 先就绪，第一次拿到时补连信号。
        const bm = Main.brightnessManager;
        if (!this._bmSignal && bm)
            this._bmSignal = bm.connect('user-update', () => this._onUserUpdate());

        if (!this._syncScreenState(now))
            return GLib.SOURCE_CONTINUE;

        if (!this._enabled || this._tempOverride)
            return GLib.SOURCE_CONTINUE;

        const scale = this._scale();
        if (!scale) {
            this._debug(now, 'no brightness scale yet');
            return GLib.SOURCE_CONTINUE;
        }

        if (this._wakeSettleUntil > 0 && now < this._wakeSettleUntil)
            return GLib.SOURCE_CONTINUE;
        this._wakeSettleUntil = 0;

        const fast = this._fastPending || (this._fastUntil > 0 && now < this._fastUntil);
        const pollMs = fast ? SENSOR_POLL_FAST_MS : SENSOR_POLL_MS;
        const luxTau = fast ? LUX_TAU_FAST_S : LUX_TAU_S;

        if (now - this._lastSensor >= pollMs * 1000) {
            this._lastSensor = now;
            const lux = this._readLux();
            if (lux !== null) {
                const v = log10(lux);
                if (this._luxEma === null) {
                    this._luxEma = v;
                } else {
                    const alpha = 1 - Math.exp(-pollMs / 1000 / luxTau);
                    this._luxEma += alpha * (v - this._luxEma);
                }
            }
        }

        if (this._luxEma === null) {
            this._debug(now, 'no lux yet');
            return GLib.SOURCE_CONTINUE;
        }

        const lux = 10 ** this._luxEma;
        const actual = Math.min(1, Math.max(0, scale.value));

        this._debug(now, `mode=${this._modeName()} fast=${fast} ` +
            `lux=${lux.toFixed(1)} ` +
            `target=${((this._ramped ?? actual) * 100).toFixed(1)}% ` +
            `actual=${(actual * 100).toFixed(1)}% dim=${Main.brightnessManager?.dimming}`);

        if (this._userValue !== null) {
            if (!this._canLearn()) {
                this._userValue = null;
                return GLib.SOURCE_CONTINUE;
            }
            if ((now - this._userSince) / 1e6 < 0.7)
                return GLib.SOURCE_CONTINUE;
            learnProfile(this._profile, lux, this._userValue);
            saveProfile(this._profile);
            console.log(`tb-als: 学习 ${lux.toFixed(1)} lx -> ` +
                `${(this._userValue * 100).toFixed(1)}%`);
            this._ramped = this._userValue;
            this._userValue = null;
            return GLib.SOURCE_CONTINUE;
        }

        if (Main.brightnessManager?.dimming) {
            // 空闲变暗期间锚定当前亮度，避免恢复亮屏瞬间从暗处单帧硬跳到目标值
            this._ramped = actual;
            return GLib.SOURCE_CONTINUE;
        }

        if (this._fastPending) {
            this._fastPending = false;
            this._fastUntil = now + FAST_WINDOW_US;
        }

        if (this._ramped === null)
            this._ramped = actual;

        const offset = interpOffsets(this._profile.offsets, profilePos(lux));
        // FLOOR 兜底：无论偏移怎么叠，暗室里也不会真的全黑
        const desired = Math.min(1, Math.max(FLOOR, curveValue(lux) + offset));

        const rampTau = fast ? RAMP_TAU_FAST_S : RAMP_TAU_S;
        const maxStep = fast ? MAX_STEP_FAST : MAX_STEP;

        let step = 0;
        if (Math.abs(desired - this._ramped) > TARGET_DEADBAND) {
            step = (desired - this._ramped) * (1 - Math.exp(-dt / rampTau));
        } else if (this._fastUntil > 0 && !this._fastPending) {
            this._fastUntil = 0;
        }
        step = Math.min(maxStep, Math.max(-maxStep, step));
        this._ramped += step;

        if (Math.abs(this._ramped - actual) < DIM_DEADBAND)
            return GLib.SOURCE_CONTINUE;

        if (Math.abs(this._ramped - this._lastLogged) >= 0.03) {
            this._lastLogged = this._ramped;
            console.log(`tb-als: [${this._modeName()}${fast ? '/fast' : ''}] ` +
                `lux=${lux.toFixed(1)} -> ${(this._ramped * 100).toFixed(1)}%`);
        }
        this._apply(scale, this._ramped);
        return GLib.SOURCE_CONTINUE;
    }
}
