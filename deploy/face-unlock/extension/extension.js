// TB710FU Face Recognition Direct Unlock extension for GNOME Shell 51.
// Runs in both 'user' and 'unlock-dialog' session modes.
// Talks asynchronously to tb-face-daemon over $XDG_RUNTIME_DIR/tb-face-unlock.sock.

import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as MessageTray from 'resource:///org/gnome/shell/ui/messageTray.js';

const BL_POWER_PATH = '/sys/class/backlight/sy7758-backlight/bl_power';
const BL_BRIGHTNESS_PATH = '/sys/class/backlight/sy7758-backlight/actual_brightness';

const encoder = new TextEncoder();
const decoder = new TextDecoder();

function getSocketPath() {
    const rt = GLib.get_user_runtime_dir();
    return `${rt}/tb-face-unlock.sock`;
}

function readSysInt(path, fallback) {
    try {
        const [ok, bytes] = GLib.file_get_contents(path);
        if (!ok)
            return fallback;
        const txt = decoder.decode(bytes).trim();
        const val = parseInt(txt, 10);
        return Number.isNaN(val) ? fallback : val;
    } catch (_e) {
        return fallback;
    }
}

function isScreenOn() {
    // bl_power: 0 = FB_BLANK_UNBLANK (panel on), non-zero (e.g. 4) = panel off
    const blPower = readSysInt(BL_POWER_PATH, 0);
    if (blPower !== 0)
        return false;
    const brightness = readSysInt(BL_BRIGHTNESS_PATH, 1);
    return brightness > 0;
}

export default class TbFaceUnlockExtension extends Extension {
    enable() {
        this._signals = [];
        this._dbusSubs = [];
        this._pill = null;
        this._icon = null;
        this._label = null;
        this._scanConn = null;
        this._scanCancellable = null;
        this._scanning = false;
        this._suspending = false;
        this._unlocking = false;
        this._unlockedPendingTap = false;
        this._passwordRequired = false;
        this._sawScreenOff = false;
        this._lockedAtUs = 0;
        this._startTimerId = 0;
        this._unlockTimerId = 0;
        this._backlightTimerId = 0;
        this._lastScreenOn = isScreenOn();
        this._powerSaveMode = 0;
        this._directUnlock = true;
        this._retryLeft = 0;
        this._gen = 0;
        this._origHideLockScreen = null;
        this._origCompleteDeactivate = null;
        this._origResetLockScreen = null;

        console.log('[tb-face-unlock] enabled');

        this._patchScreenShield();

        const shield = Main.screenShield;
        if (shield) {
            this._connect(shield, 'active-changed', () => this._onShieldStateChanged('active-changed'));
            this._connect(shield, 'locked-changed', () => this._onShieldStateChanged('locked-changed'));
            this._connect(shield, 'lock-screen-shown', () => this._onShieldStateChanged('lock-screen-shown'));
            this._connect(shield, 'wake-up-screen', () => this._onShieldWakeUp());
        }

        if (Main.layoutManager) {
            this._connect(Main.layoutManager, 'monitors-changed', () => this._positionPill());
        }

        // Subscribe to Mutter DisplayConfig PowerSaveMode changes (instant wake/blank detection)
        try {
            const subId = Gio.DBus.session.signal_subscribe(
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
                            const prev = this._powerSaveMode;
                            this._powerSaveMode = mode;
                            console.log(`[tb-face-unlock] DisplayConfig PowerSaveMode: ${prev} -> ${mode}`);
                            if (mode === 0 && prev !== 0) {
                                this._lastScreenOn = true;
                                if (!this._suspending && !this._unlocking)
                                    this._onWakeUp(280, 'power-save-off');
                            } else if (mode !== 0) {
                                this._lastScreenOn = false;
                                this._sawScreenOff = true;
                                this._gen++;
                                this._cancelScan(true);
                                this._hidePill();
                            }
                        }
                    } catch (e) {
                        console.error('[tb-face-unlock] PowerSaveMode handler error:', e);
                    }
                }
            );
            this._dbusSubs.push([Gio.DBus.session, subId]);
        } catch (e) {
            console.error('[tb-face-unlock] failed to subscribe DisplayConfig:', e);
        }

        // Subscribe to systemd-logind PrepareForSleep (suspend / resume)
        try {
            const sleepSubId = Gio.DBus.system.signal_subscribe(
                'org.freedesktop.login1',
                'org.freedesktop.login1.Manager',
                'PrepareForSleep',
                '/org/freedesktop/login1',
                null,
                Gio.DBusSignalFlags.NONE,
                (_conn, _sender, _path, _iface, _signal, params) => {
                    try {
                        const [aboutToSuspend] = params.deepUnpack();
                        console.log(`[tb-face-unlock] PrepareForSleep: ${aboutToSuspend}`);
                        if (aboutToSuspend) {
                            this._suspending = true;
                            this._sawScreenOff = true;
                            this._gen++;
                            this._lastScreenOn = false;
                            this._cancelScan(true);
                            this._hidePill();
                        } else {
                            this._suspending = false;
                            this._unlocking = false;
                            // Give camera/PipeWire a brief moment after s2idle resume
                            this._retryLeft = 2;
                            this._onWakeUp(650, 'resume-from-sleep');
                        }
                    } catch (e) {
                        console.error('[tb-face-unlock] PrepareForSleep handler error:', e);
                    }
                }
            );
            this._dbusSubs.push([Gio.DBus.system, sleepSubId]);
        } catch (e) {
            console.error('[tb-face-unlock] failed to subscribe PrepareForSleep:', e);
        }

        if (this._isLocked()) {
            this._lockedAtUs = GLib.get_monotonic_time();
            this._sawScreenOff = !isScreenOn();
            this._startBacklightWatch();
        }
    }

    disable() {
        console.log('[tb-face-unlock] disabled');
        this._unpatchScreenShield();
        this._suspending = false;
        this._unlocking = false;
        this._passwordRequired = false;
        this._gen++;
        this._cancelScan(true);
        this._stopTimers();
        this._destroyPill();

        for (const [obj, id] of this._signals) {
            try {
                obj.disconnect(id);
            } catch (_e) {
                // ignore
            }
        }
        this._signals = [];

        for (const [bus, id] of this._dbusSubs) {
            try {
                bus.signal_unsubscribe(id);
            } catch (_e) {
                // ignore
            }
        }
        this._dbusSubs = [];
    }

    _connect(obj, sig, cb) {
        const id = obj.connect(sig, cb);
        this._signals.push([obj, id]);
    }

    _isLocked() {
        const shield = Main.screenShield;
        return Boolean(shield && (shield.active || shield.locked));
    }

    _stopTimers() {
        if (this._startTimerId) {
            GLib.source_remove(this._startTimerId);
            this._startTimerId = 0;
        }
        if (this._unlockTimerId) {
            GLib.source_remove(this._unlockTimerId);
            this._unlockTimerId = 0;
        }
        if (this._backlightTimerId) {
            GLib.source_remove(this._backlightTimerId);
            this._backlightTimerId = 0;
        }
    }

    _startBacklightWatch() {
        if (this._backlightTimerId)
            return;
        this._lastScreenOn = isScreenOn();
        this._backlightTimerId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 250, () => {
            if (!this._isLocked()) {
                this._backlightTimerId = 0;
                return GLib.SOURCE_REMOVE;
            }
            const on = isScreenOn();
            if (on && !this._lastScreenOn) {
                this._lastScreenOn = true;
                if (!this._suspending && !this._unlocking)
                    this._onWakeUp(350, 'backlight-on');
            } else if (!on && this._lastScreenOn) {
                this._lastScreenOn = false;
                this._sawScreenOff = true;
                console.log('[tb-face-unlock] backlight off -> cancel scan');
                this._gen++;
                this._cancelScan(true);
                this._hidePill();
            }
            return GLib.SOURCE_CONTINUE;
        });
    }

    _onShieldStateChanged(reason) {
        const locked = this._isLocked();
        const screenOn = isScreenOn();
        console.log(`[tb-face-unlock] shield ${reason}: locked=${locked} screenOn=${screenOn} scanning=${this._scanning} suspending=${this._suspending} unlocking=${this._unlocking}`);
        if (locked) {
            if (!this._lockedAtUs)
                this._lockedAtUs = GLib.get_monotonic_time();
            if (!screenOn)
                this._sawScreenOff = true;
            this._startBacklightWatch();
            // Never auto-scan at the moment of locking (power button / lid close / suspend / manual lock).
            // Scanning starts only after screen turns back on (lid open / power wake / resume) or pill tap.
        } else {
            this._gen++;
            this._unlocking = false;
            this._unlockedPendingTap = false;
            this._passwordRequired = false;
            this._sawScreenOff = false;
            this._lockedAtUs = 0;
            this._cancelScan(true);
            this._stopTimers();
            this._destroyPill();
        }
    }

    _onShieldWakeUp() {
        if (!this._isLocked() || this._suspending || this._unlocking)
            return;
        if (!isScreenOn())
            return;
        if (this._passwordRequired) {
            this._showPill('failed', 'dialog-password-symbolic', '识别超时 · 请使用密码登录');
            return;
        }
        const elapsedMs = this._lockedAtUs
            ? (GLib.get_monotonic_time() - this._lockedAtUs) / 1000
            : 9999;
        if (!this._sawScreenOff && elapsedMs < 1500) {
            console.log(`[tb-face-unlock] ignore early shield-wake (${Math.round(elapsedMs)}ms after lock)`);
            return;
        }
        this._onWakeUp(300, 'shield-wake');
    }

    _onWakeUp(delayMs, reason) {
        if (!this._isLocked() || this._suspending || this._unlocking)
            return;
        this._startBacklightWatch();
        if (this._passwordRequired) {
            console.log(`[tb-face-unlock] password required, skip face scan (${reason})`);
            this._showPill('failed', 'dialog-password-symbolic', '识别超时 · 请使用密码登录');
            return;
        }
        this._unlockedPendingTap = false;
        if (!this._scanning) {
            this._retryLeft = Math.max(this._retryLeft, 1);
            this._scheduleScan(delayMs, reason);
        }
    }

    _scheduleScan(delayMs, reason, skipDelay = false) {
        if (this._suspending || this._unlocking || this._passwordRequired)
            return;
        if (this._startTimerId) {
            GLib.source_remove(this._startTimerId);
            this._startTimerId = 0;
        }
        const gen = ++this._gen;
        this._startTimerId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, delayMs, () => {
            this._startTimerId = 0;
            const locked = this._isLocked();
            const screenOn = isScreenOn();
            if (gen !== this._gen || !locked || !screenOn || this._suspending || this._unlocking || this._passwordRequired) {
                console.log(`[tb-face-unlock] skip scan (${reason}): locked=${locked} screenOn=${screenOn} suspending=${this._suspending} unlocking=${this._unlocking} passwordRequired=${this._passwordRequired}`);
                return GLib.SOURCE_REMOVE;
            }
            console.log(`[tb-face-unlock] begin verify (${reason}, skipDelay=${skipDelay})`);
            this._beginFaceVerify(gen, skipDelay);
            return GLib.SOURCE_REMOVE;
        });
    }

    _ensurePill() {
        if (this._pill)
            return;

        this._pill = new St.BoxLayout({
            style_class: 'tb-face-pill',
            reactive: true,
            can_focus: true,
            track_hover: true,
            x_align: Clutter.ActorAlign.CENTER,
            y_align: Clutter.ActorAlign.CENTER,
        });

        this._icon = new St.Icon({
            icon_name: 'camera-web-symbolic',
            style_class: 'tb-face-icon',
            y_align: Clutter.ActorAlign.CENTER,
        });

        this._label = new St.Label({
            text: '正在识别人脸…',
            style_class: 'tb-face-label',
            y_align: Clutter.ActorAlign.CENTER,
        });

        this._pill.add_child(this._icon);
        this._pill.add_child(this._label);

        this._pill.connect('button-press-event', () => {
            if (this._unlockedPendingTap) {
                this._performUnlock();
            } else if (this._passwordRequired) {
                this._showPasswordPrompt();
            } else if (!this._scanning && this._isLocked()) {
                this._retryLeft = 0;
                this._scheduleScan(50, 'pill-click', true);
            }
            return Clutter.EVENT_STOP;
        });

        this._pill.connect('touch-event', (_actor, event) => {
            if (event.type() === Clutter.EventType.TOUCH_END) {
                if (this._unlockedPendingTap) {
                    this._performUnlock();
                } else if (this._passwordRequired) {
                    this._showPasswordPrompt();
                } else if (!this._scanning && this._isLocked()) {
                    this._retryLeft = 0;
                    this._scheduleScan(50, 'pill-touch', true);
                }
                return Clutter.EVENT_STOP;
            }
            return Clutter.EVENT_PROPAGATE;
        });

        Main.uiGroup.add_child(this._pill);
        this._positionPill();
    }

    _positionPill() {
        if (!this._pill || !Main.layoutManager)
            return;
        const monitor = Main.layoutManager.primaryMonitor;
        if (!monitor)
            return;
        const [, natW] = this._pill.get_preferred_width(-1);
        const x = Math.round(monitor.x + (monitor.width - natW) / 2);
        const y = Math.round(monitor.y + 48);
        this._pill.set_position(x, y);
        Main.uiGroup.set_child_above_sibling(this._pill, null);
    }

    _showPill(mode, iconName, text) {
        if (!this._isLocked())
            return;
        this._ensurePill();
        this._pill.remove_style_class_name('tb-face-pill-scanning');
        this._pill.remove_style_class_name('tb-face-pill-success');
        this._pill.remove_style_class_name('tb-face-pill-failed');
        if (mode)
            this._pill.add_style_class_name(`tb-face-pill-${mode}`);
        this._icon.icon_name = iconName;
        this._label.text = text;
        this._pill.visible = true;
        this._positionPill();
    }

    _hidePill() {
        if (this._pill)
            this._pill.visible = false;
    }

    _destroyPill() {
        if (this._pill) {
            try {
                this._pill.destroy();
            } catch (_e) {
                // ignore
            }
            this._pill = null;
            this._icon = null;
            this._label = null;
        }
    }

    _sendOneShotCancel() {
        try {
            const client = new Gio.SocketClient();
            const addr = new Gio.UnixSocketAddress({path: getSocketPath()});
            client.connect_async(addr, null, (c, res) => {
                try {
                    const conn = c.connect_finish(res);
                    const out = conn.get_output_stream();
                    out.write_all(encoder.encode('{"cmd":"cancel"}\n'), null);
                    conn.close(null);
                } catch (_e) {
                    // ignore
                }
            });
        } catch (_e) {
            // ignore
        }
    }

    _cancelScan(notifyDaemon) {
        this._scanning = false;
        if (this._scanCancellable) {
            try {
                this._scanCancellable.cancel();
            } catch (_e) {
                // ignore
            }
            this._scanCancellable = null;
        }
        if (this._scanConn) {
            try {
                this._scanConn.close(null);
            } catch (_e) {
                // ignore
            }
            this._scanConn = null;
        }
        if (notifyDaemon)
            this._sendOneShotCancel();
    }

    _beginFaceVerify(gen, skipDelay = false) {
        this._cancelScan(false);

        const sockPath = getSocketPath();
        if (!GLib.file_test(sockPath, GLib.FileTest.EXISTS)) {
            console.log(`[tb-face-unlock] socket missing: ${sockPath}`);
            return;
        }

        const client = new Gio.SocketClient();
        const addr = new Gio.UnixSocketAddress({path: sockPath});
        const cancellable = new Gio.Cancellable();
        this._scanCancellable = cancellable;

        client.connect_async(addr, cancellable, (c, res) => {
            if (gen !== this._gen || !this._isLocked())
                return;
            let conn;
            try {
                conn = c.connect_finish(res);
            } catch (e) {
                console.error('[tb-face-unlock] get_state connect failed:', e.message);
                return;
            }
            try {
                const out = conn.get_output_stream();
                out.write_all(encoder.encode('{"cmd":"get_state"}\n'), cancellable);
                const din = new Gio.DataInputStream({base_stream: conn.get_input_stream()});
                din.read_line_async(GLib.PRIORITY_DEFAULT, cancellable, (stream, r2) => {
                    let lineBytes = null;
                    try {
                        [lineBytes] = stream.read_line_finish(r2);
                    } catch (e) {
                        console.error('[tb-face-unlock] get_state read failed:', e.message);
                    }
                    try {
                        conn.close(null);
                    } catch (_e) {
                        // ignore
                    }
                    if (gen !== this._gen || !this._isLocked() || !lineBytes)
                        return;
                    try {
                        const state = JSON.parse(decoder.decode(lineBytes));
                        const cfg = state.config || {};
                        const faces = state.faces || [];
                        if (!cfg.enabled || faces.length === 0) {
                            console.log(`[tb-face-unlock] disabled or no faces (enabled=${cfg.enabled}, faces=${faces.length})`);
                            this._hidePill();
                            return;
                        }
                        this._directUnlock = cfg.direct_unlock !== false;
                        this._startVerifyStream(gen, skipDelay);
                    } catch (e) {
                        console.error('[tb-face-unlock] get_state parse failed:', e.message);
                    }
                });
            } catch (e) {
                console.error('[tb-face-unlock] get_state write failed:', e.message);
                try {
                    conn.close(null);
                } catch (_e2) {
                    // ignore
                }
            }
        });
    }

    _startVerifyStream(gen, skipDelay = false) {
        if (gen !== this._gen || !this._isLocked() || !isScreenOn())
            return;

        const client = new Gio.SocketClient();
        const addr = new Gio.UnixSocketAddress({path: getSocketPath()});
        const cancellable = new Gio.Cancellable();
        this._scanCancellable = cancellable;
        this._scanning = true;

        client.connect_async(addr, cancellable, (c, res) => {
            if (gen !== this._gen || !this._isLocked()) {
                this._scanning = false;
                return;
            }
            let conn;
            try {
                conn = c.connect_finish(res);
            } catch (e) {
                console.error('[tb-face-unlock] verify connect failed:', e.message);
                this._scanning = false;
                return;
            }
            this._scanConn = conn;
            try {
                const out = conn.get_output_stream();
                const req = skipDelay ? '{"cmd":"verify","skip_delay":true}\n' : '{"cmd":"verify"}\n';
                out.write_all(encoder.encode(req), cancellable);
                const din = new Gio.DataInputStream({base_stream: conn.get_input_stream()});
                this._readNextEvent(din, conn, cancellable, gen);
            } catch (e) {
                console.error('[tb-face-unlock] verify write failed:', e.message);
                this._cancelScan(false);
            }
        });
    }

    _readNextEvent(din, conn, cancellable, gen) {
        din.read_line_async(GLib.PRIORITY_DEFAULT, cancellable, (stream, res) => {
            if (gen !== this._gen)
                return;
            let lineBytes = null;
            try {
                [lineBytes] = stream.read_line_finish(res);
            } catch (_e) {
                this._scanning = false;
                return;
            }
            if (!lineBytes) {
                this._scanning = false;
                return;
            }

            let msg = null;
            try {
                msg = JSON.parse(decoder.decode(lineBytes));
            } catch (_e) {
                // ignore malformed line
            }

            if (msg) {
                const ev = msg.event;
                if (ev === 'scanning') {
                    this._showPill('scanning', 'camera-web-symbolic', '正在识别人脸…');
                } else if (ev === 'face_found') {
                    this._showPill('scanning', 'face-smile-symbolic', '正在验证人脸…');
                } else if (ev === 'matched') {
                    this._scanning = false;
                    this._retryLeft = 0;
                    const name = msg.face_name || '已验证';
                    console.log(`[tb-face-unlock] MATCHED ${name} (score=${msg.score}) direct=${this._directUnlock}`);
                    if (this._directUnlock) {
                        this._showPill('success', 'emblem-ok-symbolic', `人脸识别通过 · ${name}`);
                        this._unlockTimerId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 160, () => {
                            this._unlockTimerId = 0;
                            this._performUnlock();
                            return GLib.SOURCE_REMOVE;
                        });
                    } else {
                        this._unlockedPendingTap = true;
                        this._showPill('success', 'emblem-ok-symbolic', `已识别 ${name} · 点击进入桌面`);
                    }
                    try {
                        conn.close(null);
                    } catch (_e) {
                        // ignore
                    }
                    this._scanConn = null;
                    return;
                } else if (ev === 'timeout') {
                    this._scanning = false;
                    this._retryLeft = 0;
                    this._passwordRequired = true;
                    console.log(`[tb-face-unlock] timeout (best=${msg.best_score}) -> require password`);
                    this._showPill('failed', 'dialog-password-symbolic', '识别超时 · 请使用密码登录');
                    try {
                        conn.close(null);
                    } catch (_e) {
                        // ignore
                    }
                    this._scanConn = null;
                    this._showPasswordPrompt();
                    return;
                } else if (ev === 'disabled' || ev === 'no_faces_enrolled' || ev === 'cancelled') {
                    this._scanning = false;
                    this._hidePill();
                    try {
                        conn.close(null);
                    } catch (_e) {
                        // ignore
                    }
                    this._scanConn = null;
                    return;
                } else if (ev === 'error') {
                    this._scanning = false;
                    console.error(`[tb-face-unlock] daemon error: ${msg.message}`);
                    try {
                        conn.close(null);
                    } catch (_e) {
                        // ignore
                    }
                    this._scanConn = null;
                    if (this._retryLeft > 0 && this._isLocked() && isScreenOn()) {
                        this._retryLeft--;
                        this._showPill('scanning', 'camera-web-symbolic', '正在等待摄像头恢复…');
                        this._scheduleScan(900, 'error-retry', true);
                    } else {
                        this._showPill('failed', 'dialog-warning-symbolic', '摄像头暂不可用 · 点击重试');
                    }
                    return;
                }
            }

            this._readNextEvent(din, conn, cancellable, gen);
        });
    }

    _clampShieldTranslation(shield) {
        const group = shield?._lockDialogGroup;
        const stageH = global.stage ? global.stage.height : 0;
        if (!group || stageH <= 0)
            return;
        const ty = group.translation_y;
        if (!Number.isFinite(ty) || ty < -stageH) {
            console.log(
                `[tb-face-unlock] clamping _lockDialogGroup.translation_y (${ty} -> ${-stageH}, stageH=${stageH})`
            );
            group.remove_all_transitions();
            group.translation_y = -stageH;
        } else if (ty > 0) {
            group.translation_y = 0;
        }
    }

    _patchScreenShield() {
        const shield = Main.screenShield;
        if (!shield)
            return;
        const self = this;

        // Guard 1: GNOME Shell 51 bug in screenShield._hideLockScreen():
        // if _lockDialogGroup.translation_y was set in a taller orientation
        // (e.g. -1600 in portrait) and the screen later rotates to a shorter
        // orientation (e.g. 1000 in landscape), delta = height + translation_y
        // becomes negative, causing Clutter ease() to throw
        // "Argument msecs: value is out of range for uint32" and abort
        // _continueDeactivate() before popping modal grabs.
        if (!this._origHideLockScreen && typeof shield._hideLockScreen === 'function') {
            const origHide = shield._hideLockScreen;
            this._origHideLockScreen = origHide;
            shield._hideLockScreen = function (animate) {
                self._clampShieldTranslation(this);
                return origHide.call(this, animate);
            };
        }

        // Guard 2: GNOME Shell 51 bug in screenShield._continueDeactivate(true):
        // when deactivate(true) is called directly from the lock curtain
        // (_lockScreenState === SHOWN), _continueDeactivate() calls
        // _hideLockScreen(true) (which sets _lockScreenState = HIDING and starts
        // a 300ms translation_y ease with onComplete: _hideLockScreenComplete)
        // and then IMMEDIATELY starts a second translation_y ease on the same
        // _lockDialogGroup (for _completeDeactivate).  environment.js:_easeActor
        // cancels overwritten transitions via remove_transition('translation-y'),
        // so _hideLockScreenComplete() never runs and _lockScreenState stays
        // stuck at HIDING forever — causing the very next lock's
        // _resetLockScreen() to return early without showing the lock curtain.
        if (!this._origCompleteDeactivate && typeof shield._completeDeactivate === 'function') {
            const origComplete = shield._completeDeactivate;
            this._origCompleteDeactivate = origComplete;
            shield._completeDeactivate = function () {
                if (this._lockScreenState !== MessageTray.State.HIDDEN) {
                    this._lockScreenState = MessageTray.State.HIDDEN;
                    if (this._lockScreenGroup)
                        this._lockScreenGroup.hide();
                }
                return origComplete.call(this);
            };
        }

        // Guard 3: if _resetLockScreen() is called while _lockScreenState is
        // orphaned in HIDING with no active hide transition, heal it to HIDDEN
        // so the lock curtain always slides down instead of staying off-screen.
        if (!this._origResetLockScreen && typeof shield._resetLockScreen === 'function') {
            const origReset = shield._resetLockScreen;
            this._origResetLockScreen = origReset;
            shield._resetLockScreen = function (params) {
                if (this._lockScreenState === MessageTray.State.HIDING) {
                    const group = this._lockDialogGroup;
                    const busy = Boolean(
                        group && (group.get_transition('translation-y') || group.get_transition('opacity'))
                    );
                    if (!busy) {
                        console.log('[tb-face-unlock] healing orphaned _lockScreenState=HIDING -> HIDDEN');
                        this._lockScreenState = MessageTray.State.HIDDEN;
                        if (this._lockScreenGroup)
                            this._lockScreenGroup.hide();
                    }
                }
                return origReset.call(this, params);
            };
        }
    }

    _unpatchScreenShield() {
        const shield = Main.screenShield;
        if (shield) {
            if (this._origHideLockScreen)
                delete shield._hideLockScreen;
            if (this._origCompleteDeactivate)
                delete shield._completeDeactivate;
            if (this._origResetLockScreen)
                delete shield._resetLockScreen;
        }
        this._origHideLockScreen = null;
        this._origCompleteDeactivate = null;
        this._origResetLockScreen = null;
    }

    _showPasswordPrompt() {
        const shield = Main.screenShield;
        if (!shield || !this._isLocked())
            return;
        try {
            if (typeof shield._activateDialog === 'function')
                shield._activateDialog();
        } catch (e) {
            console.error('[tb-face-unlock] failed to activate password dialog:', e);
        }
    }

    _performUnlock() {
        this._unlocking = true;
        this._unlockedPendingTap = false;
        this._gen++;
        this._cancelScan(false);
        this._destroyPill();
        const shield = Main.screenShield;
        if (shield && (shield.active || shield.locked)) {
            this._clampShieldTranslation(shield);
            try {
                console.log('[tb-face-unlock] calling screenShield.deactivate(true)');
                shield.deactivate(true);
            } catch (e) {
                console.error('[tb-face-unlock] deactivate(true) failed, falling back to deactivate(false):', e);
                try {
                    this._clampShieldTranslation(shield);
                    shield.deactivate(false);
                } catch (e2) {
                    this._unlocking = false;
                    console.error('[tb-face-unlock] failed to deactivate screenShield:', e2);
                }
            }
        } else {
            this._unlocking = false;
        }
    }
}
