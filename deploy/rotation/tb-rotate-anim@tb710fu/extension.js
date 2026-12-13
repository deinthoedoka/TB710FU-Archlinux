// Smooth rotation animation for the TB710FU builtin panel (desktop + lock screen).
//
// How it works:
//   * The shell's own D-Bus connection already holds the accelerometer claim
//     (mutter claims it), so this proxy receives AccelerometerOrientation
//     changes as well.
//   * Mutter defers its orientation handling to an idle callback, so this
//     handler runs *before* the output transform is applied, allowing us to
//     snapshot the stage in the old orientation.
//   * When mutter applies the new orientation (monitors-changed), we place
//     the old snapshot on top of Main.uiGroup (which also sits above
//     screenShieldGroup on the lock screen) at t=0 matching the old pixels
//     1:1, then wait for the first post-relayout paint (after-paint) before
//     starting the Clutter transitions so heavy monitors-changed relayout
//     never eats the opening frames.
//   * All opacity transitions run on leaf actors (never on the multi-child
//     container), avoiding mid-animation 3200x2000 offscreen FBO allocation,
//     and rotation + cross-fade overlap in a single EASE_OUT_QUINT motion.
//
// Tunables can be overridden in ~/.config/tb-rotate-anim.json, for example:
//   { "duration_ms": 320, "fade_delay_ms": 90, "fade_ms": 230,
//     "scale": 0.95, "cooldown_ms": 250 }

import Clutter from 'gi://Clutter';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import Graphene from 'gi://Graphene';
import Mtk from 'gi://Mtk';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const SENSOR_BUS_NAME = 'net.hadess.SensorProxy';
const SENSOR_OBJECT_PATH = '/net/hadess/SensorProxy';
const SENSOR_INTERFACE = 'net.hadess.SensorProxy';
const TOUCHSCREEN_SCHEMA = 'org.gnome.settings-daemon.peripherals.touchscreen';

// Same mapping as mutter's meta_orientation_to_transform().
const ORIENTATION_TRANSFORMS = {
    'normal': 0,
    'left-up': 1,
    'bottom-up': 2,
    'right-up': 3,
    'undefined': 0,
};

const DEFAULT_CONFIG = {
    duration_ms: 320,   // total rotation duration
    fade_delay_ms: 90,  // overlap start of snapshot fade-out
    fade_ms: 230,       // snapshot fade-out duration
    scale: 0.95,        // subtle shrink of outgoing snapshot during rotation
    cooldown_ms: 250,   // filter sensor jitter at tilt threshold
};

const PENDING_TIMEOUT_MS = 1500;
const AFTER_PAINT_FALLBACK_MS = 60;
// A hair larger than 1 at the start so a rounding seam at the stage edge does
// not show the black base for one frame.
const START_SCALE = 1.002;
const CONFIG_PATH = GLib.build_filenamev([
    GLib.get_user_config_dir(), 'tb-rotate-anim.json',
]);

function loadConfig() {
    const config = {...DEFAULT_CONFIG};
    try {
        const [ok, bytes] = GLib.file_get_contents(CONFIG_PATH);
        if (ok) {
            const data = JSON.parse(new TextDecoder().decode(bytes));
            for (const key of Object.keys(DEFAULT_CONFIG)) {
                if (key in data && typeof data[key] === typeof DEFAULT_CONFIG[key])
                    config[key] = data[key];
            }
        }
    } catch (e) {
        // Missing or malformed file: use the defaults.
    }
    config.duration_ms = Math.min(2000, Math.max(100, Number(config.duration_ms) || DEFAULT_CONFIG.duration_ms));
    config.fade_delay_ms = Math.min(config.duration_ms, Math.max(0, Number(config.fade_delay_ms) || 0));
    config.fade_ms = Math.min(2000, Math.max(60, Number(config.fade_ms) || DEFAULT_CONFIG.fade_ms));
    config.scale = Math.min(1, Math.max(0.5, Number(config.scale) || DEFAULT_CONFIG.scale));
    config.cooldown_ms = Math.min(2000, Math.max(0, Number(config.cooldown_ms) || 0));
    return config;
}

export default class RotationAnimationExtension extends Extension {
    enable() {
        this._container = null;
        this._pending = null;
        this._pendingTimeout = 0;
        this._afterPaintId = 0;
        this._startFallbackId = 0;
        this._safetyCleanupId = 0;
        this._lastTransform = 0;
        this._lastAnimStart = 0;
        this._config = loadConfig();
        this._touchscreenSettings = null;

        try {
            const schemaSource = Gio.SettingsSchemaSource.get_default();
            if (schemaSource?.lookup(TOUCHSCREEN_SCHEMA, true))
                this._touchscreenSettings = new Gio.Settings({schema_id: TOUCHSCREEN_SCHEMA});
        } catch (e) {
            // Optional schema; proceed without orientation-lock check.
        }

        // iio-sensor-proxy lives on the *system* bus. Mutter claims the
        // accelerometer over the same shared system-bus connection, and iio
        // sends PropertiesChanged as a unicast signal to the claimant's
        // unique name, so this proxy must be on the system bus as well.
        this._proxy = Gio.DBusProxy.new_for_bus_sync(
            Gio.BusType.SYSTEM,
            Gio.DBusProxyFlags.NONE,
            null,
            SENSOR_BUS_NAME,
            SENSOR_OBJECT_PATH,
            SENSOR_INTERFACE,
            null);

        const orientation = this._getOrientation();
        this._lastTransform = ORIENTATION_TRANSFORMS[orientation] ?? 0;

        this._propertiesChangedId = this._proxy.connect(
            'g-properties-changed', this._onPropertiesChanged.bind(this));
        this._monitorsChangedId = Main.layoutManager.connect(
            'monitors-changed', this._onMonitorsChanged.bind(this));
    }

    disable() {
        this._clearPending();
        this._destroyOverlay();

        if (this._monitorsChangedId) {
            Main.layoutManager.disconnect(this._monitorsChangedId);
            this._monitorsChangedId = 0;
        }
        if (this._propertiesChangedId) {
            this._proxy.disconnect(this._propertiesChangedId);
            this._propertiesChangedId = 0;
        }
        this._proxy = null;
        this._touchscreenSettings = null;
    }

    _getOrientation() {
        const variant = this._proxy.get_cached_property('AccelerometerOrientation');
        return variant ? variant.unpack() : 'undefined';
    }

    _isOrientationLocked() {
        if (!this._touchscreenSettings)
            return false;
        try {
            return this._touchscreenSettings.get_boolean('orientation-lock');
        } catch (e) {
            return false;
        }
    }

    _clearPending() {
        if (this._pendingTimeout) {
            GLib.source_remove(this._pendingTimeout);
            this._pendingTimeout = 0;
        }
        this._pending = null;
    }

    _onPropertiesChanged(proxy, changed) {
        const variant = changed.lookup_value('AccelerometerOrientation', null);
        if (!variant)
            return;

        if (this._isOrientationLocked())
            return;

        const orientation = variant.unpack();
        const transform = ORIENTATION_TRANSFORMS[orientation] ?? 0;
        if (transform === this._lastTransform)
            return;

        const delta = (transform - this._lastTransform + 4) % 4;
        this._lastTransform = transform;

        if (delta === 0)
            return;

        const now = GLib.get_monotonic_time();
        if (now - this._lastAnimStart < this._config.cooldown_ms * 1000) {
            log(`[tb-rotate-anim] cooldown, dropping ${orientation}`);
            return;
        }

        // If a previous animation is still finishing, remove its overlay first
        // so the new snapshot captures the real stage instead of the old overlay.
        if (this._container)
            this._destroyOverlay();
        this._clearPending();

        const snapshot = this._captureStage();
        if (!snapshot)
            return;

        this._pending = {
            content: snapshot.content,
            oldWidth: snapshot.width,
            oldHeight: snapshot.height,
            delta,
        };
        this._pendingTimeout = GLib.timeout_add(
            GLib.PRIORITY_DEFAULT, PENDING_TIMEOUT_MS, () => {
                this._pendingTimeout = 0;
                this._pending = null;
                return GLib.SOURCE_REMOVE;
            });
    }

    _captureStage() {
        const width = global.screen_width;
        const height = global.screen_height;
        const rect = new Mtk.Rectangle({x: 0, y: 0, width, height});

        try {
            const [, , , scale] = global.stage.get_capture_final_size(rect);
            const content = global.stage.paint_to_content(
                rect, scale, null, Clutter.PaintFlag.NO_CURSORS);
            if (!content)
                return null;
            return {content, width, height};
        } catch (e) {
            logError(e, '[tb-rotate-anim] failed to capture the stage');
            return null;
        }
    }

    _onMonitorsChanged() {
        if (!this._pending)
            return;

        const pending = this._pending;
        this._clearPending();

        const newWidth = global.screen_width;
        const newHeight = global.screen_height;

        const config = this._config;
        const steps = pending.delta > 2 ? pending.delta - 4 : pending.delta;
        const angle = steps * 90;
        log(`[tb-rotate-anim] rotating ${angle}deg (${Main.sessionMode.currentMode}), ` +
            `${pending.oldWidth}x${pending.oldHeight} -> ${newWidth}x${newHeight}, ` +
            `${config.duration_ms}ms`);

        // Container opacity stays 255 permanently so Clutter never allocates a
        // full-screen offscreen FBO during fade-out.
        const container = new Clutter.Actor({
            x: 0,
            y: 0,
            width: newWidth,
            height: newHeight,
            opacity: 255,
        });

        // Solid black base masks the corners during the initial quarter of the
        // spin, then fades out smoothly on its own.
        const black = new St.Widget({
            x: 0,
            y: 0,
            width: newWidth,
            height: newHeight,
            opacity: 255,
            style: 'background-color: black;',
        });
        container.add_child(black);

        // Plain Clutter.Actor (no St CSS overhead) displaying the pre-rotation
        // snapshot rotated to match the old screen 1:1 at t=0.
        const overlay = new Clutter.Actor({
            width: pending.oldWidth,
            height: pending.oldHeight,
            x: (newWidth - pending.oldWidth) / 2,
            y: (newHeight - pending.oldHeight) / 2,
            pivot_point: new Graphene.Point({x: 0.5, y: 0.5}),
            rotation_angle_z: angle,
            scale_x: START_SCALE,
            scale_y: START_SCALE,
            opacity: 255,
            reactive: true,
        });
        overlay.set_content(pending.content);
        container.add_child(overlay);

        Main.uiGroup.add_child(container);
        Main.uiGroup.set_child_above_sibling(container, null);
        this._container = container;
        this._lastAnimStart = GLib.get_monotonic_time();

        // Defer starting transitions until the t=0 frame has actually painted
        // after monitors-changed relayout completes, so opening frames are
        // never skipped. Fallback timer guarantees cleanup if display is off.
        this._afterPaintId = global.stage.connect('after-paint', () => {
            this._startAnimation(container, black, overlay);
        });
        this._startFallbackId = GLib.timeout_add(
            GLib.PRIORITY_DEFAULT, AFTER_PAINT_FALLBACK_MS, () => {
                this._startFallbackId = 0;
                this._startAnimation(container, black, overlay);
                return GLib.SOURCE_REMOVE;
            });
    }

    _startAnimation(container, black, overlay) {
        if (this._afterPaintId) {
            global.stage.disconnect(this._afterPaintId);
            this._afterPaintId = 0;
        }
        if (this._startFallbackId) {
            GLib.source_remove(this._startFallbackId);
            this._startFallbackId = 0;
        }
        if (this._container !== container)
            return;

        // Re-raise in case screenShield or chrome raised itself during
        // monitors-changed.
        Main.uiGroup.set_child_above_sibling(container, null);

        const config = this._config;
        const fadeDelay = config.fade_delay_ms;
        const fadeMs = config.fade_ms;
        const blackDelay = Math.min(40, fadeDelay);
        const blackFadeMs = Math.max(80, Math.round(config.duration_ms * 0.55));
        const totalMs = Math.max(config.duration_ms, fadeDelay + fadeMs);

        overlay.ease({
            rotation_angle_z: 0,
            scale_x: config.scale,
            scale_y: config.scale,
            duration: config.duration_ms,
            mode: Clutter.AnimationMode.EASE_OUT_QUINT,
        });

        black.ease({
            opacity: 0,
            delay: blackDelay,
            duration: blackFadeMs,
            mode: Clutter.AnimationMode.EASE_OUT_QUAD,
        });

        overlay.ease_property('opacity', 0, {
            delay: fadeDelay,
            duration: fadeMs,
            mode: Clutter.AnimationMode.EASE_IN_OUT_QUAD,
            onStopped: () => this._destroyOverlay(container),
        });

        // Safety net in case display blanks mid-animation and stops the clock.
        this._safetyCleanupId = GLib.timeout_add(
            GLib.PRIORITY_DEFAULT, totalMs + 300, () => {
                this._safetyCleanupId = 0;
                this._destroyOverlay(container);
                return GLib.SOURCE_REMOVE;
            });
    }

    _destroyOverlay(container = null) {
        if (this._afterPaintId) {
            global.stage.disconnect(this._afterPaintId);
            this._afterPaintId = 0;
        }
        if (this._startFallbackId) {
            GLib.source_remove(this._startFallbackId);
            this._startFallbackId = 0;
        }
        if (this._safetyCleanupId) {
            GLib.source_remove(this._safetyCleanupId);
            this._safetyCleanupId = 0;
        }
        if (!this._container)
            return;
        if (container && this._container !== container)
            return;
        const current = this._container;
        this._container = null;
        current.remove_all_transitions();
        for (const child of current.get_children())
            child.remove_all_transitions();
        current.destroy();
    }
}
