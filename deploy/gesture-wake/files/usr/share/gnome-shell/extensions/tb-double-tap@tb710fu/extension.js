/* TB710FU double-tap sleep — 双击桌面熄屏
 *
 * 桌面（没有被应用窗口遮住的区域）双击 → 通知 tb-gesture-wake 守护进程
 * 执行「锁屏 + mutter PowerSaveMode=1 熄屏」（与 tb-power-key 短按同一条
 * 已验证路径）。点亮屏幕不归这里管：熄屏后面板断电，触屏进入内核手势模式，
 * 双击亮屏由内核 NT36532 驱动直接上报 KEY_WAKEUP，mutter 当作输入活动
 * 原生解除 DPMS。
 *
 * 事件通路（tb-touch-gestures 已经在实机踩平的坑，这里沿用同样做法）：
 *   - mutter 51 把触摸先交给客户端、永远返回 FALSE，所以 stage 的
 *     captured-event 能观察到落在应用/桌面上的每一下触摸；
 *   - 但抢不走（EVENT_STOP 无效），所以本扩展**只观察不拦截**，
 *     双击手势不会让 DING/应用丢事件；
 *   - 顶栏、Dock 图标、虚拟键盘上的 Clutter 手势动作会 claim 序列，
 *     captured-event 只能看到 BEGIN——这些位置一律黑名单拒掉，
 *     判定用第一下 BEGIN 时的分类结果；
 *   - 多指必须分指记账（平板拿在手上手指常搭在边缘），用
 *     backend.get_sprite(stage, event) 的 ClutterSprite 当 map key；
 *   - 总览/菜单的模态 grab 会让 captured-event 断流，那时收不到事件
 *     正好等于"桌面双击不生效"，符合预期。
 *
 * 已知取舍：桌面图标（DING）的窗口盖着整个桌面，shell 分不清"空白桌面"
 * 和"图标"，所以图标上双击会同时触发 DING 的双击打开和熄屏。设置里
 * 可以关掉，判定窗口也能调窄避开。
 */

import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import Gio from 'gi://Gio';
import Meta from 'gi://Meta';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const TOUCH_BEGIN = Clutter.EventType.TOUCH_BEGIN;
const TOUCH_UPDATE = Clutter.EventType.TOUCH_UPDATE;
const TOUCH_END = Clutter.EventType.TOUCH_END;
const TOUCH_CANCEL = Clutter.EventType.TOUCH_CANCEL;

const STALE_US = 5 * 1000 * 1000; // 序列状态 5s 没更新就当丢了
const SOCKET_PATH = '/run/tb-gesture-wake/control.sock';

export default class DoubleTapExtension extends Extension {
    enable() {
        this._settings = null;
        this._seqs = new Map();
        this._lastTap = null;
        this._sending = false;
        this._stageId = 0;

        try {
            this._settings = this.getSettings(
                'org.gnome.shell.extensions.tb-double-tap');
        } catch (e) {
            console.warn(`tb-double-tap: settings unavailable: ${e}`);
        }
        this._stageId = global.stage.connect('captured-event',
            this._onCapturedEvent.bind(this));
        console.debug('tb-double-tap: enabled');
    }

    disable() {
        if (this._stageId) {
            global.stage.disconnect(this._stageId);
            this._stageId = 0;
        }
        this._seqs.clear();
        this._lastTap = null;
        this._settings = null;
        console.debug('tb-double-tap: disabled');
    }

    _dbg(message) {
        let on = false;
        try {
            on = this._settings?.get_boolean('debug-log') ?? false;
        } catch (e) {
            on = false;
        }
        if (on)
            console.log(`tb-double-tap: ${message}`);
    }

    // mutter 给每个触摸序列一个身份稳定的 ClutterSprite，正好当 map key；
    // 拿不到就退回单一槽位（跟 tb-touch-gestures 一致）
    _sequenceKey(event) {
        try {
            const backend = global.stage.context.get_backend();
            const sprite = backend.get_sprite(global.stage, event);
            if (sprite)
                return sprite;
        } catch (e) {
            // 非触摸事件或后端不支持时忽略
        }
        return 'stage';
    }

    _onCapturedEvent(_actor, event) {
        const type = event.type();
        if (type !== TOUCH_BEGIN && type !== TOUCH_UPDATE &&
            type !== TOUCH_END && type !== TOUCH_CANCEL)
            return Clutter.EVENT_PROPAGATE;

        const key = this._sequenceKey(event);

        if (type === TOUCH_BEGIN)
            this._onBegin(event, key);
        else if (type === TOUCH_UPDATE)
            this._onUpdate(event, key);
        else if (type === TOUCH_END)
            this._onEnd(key);
        else
            this._seqs.delete(key);

        // 永远放行：事件已经先交给客户端了，拦截只会让应用丢序列
        return Clutter.EVENT_PROPAGATE;
    }

    _onBegin(event, key) {
        const now = GLib.get_monotonic_time();
        this._sweep(now);

        if (this._seqs.has(key))
            return;
        if (Main.overview?.visible)
            return;

        let coords;
        try {
            coords = event.get_coords();
        } catch (e) {
            return;
        }
        const [x, y] = coords;
        if (!Number.isFinite(x) || !Number.isFinite(y))
            return;

        this._seqs.set(key, {
            x0: x,
            y0: y,
            t0: now,
            moved: false,
            desktop: this._isDesktopPoint(x, y),
        });
    }

    _onUpdate(event, key) {
        const seq = this._seqs.get(key);
        if (!seq)
            return;
        let coords;
        try {
            coords = event.get_coords();
        } catch (e) {
            return;
        }
        const [x, y] = coords;
        if (!Number.isFinite(x) || !Number.isFinite(y))
            return;
        const tol = this._int('move-tolerance', 28);
        const dx = x - seq.x0;
        const dy = y - seq.y0;
        if (Math.hypot(dx, dy) > tol)
            seq.moved = true;
    }

    _onEnd(key) {
        const seq = this._seqs.get(key);
        this._seqs.delete(key);
        if (!seq || seq.moved)
            return;

        const now = GLib.get_monotonic_time();
        const tapMaxUs = this._int('tap-max-ms', 250) * 1000;
        if (now - seq.t0 > tapMaxUs) {
            this._dbg(`end: too long (${(now - seq.t0) / 1000}ms)`);
            return;
        }

        const last = this._lastTap;
        if (last) {
            const windowUs = this._int('window-ms', 300) * 1000;
            const dist = this._int('tap-distance', 60);
            const gap = now - last.t;
            const d = Math.hypot(seq.x0 - last.x, seq.y0 - last.y);
            if (gap <= windowUs && d <= dist) {
                this._lastTap = null;
                this._dbg(`double tap at ${seq.x0.toFixed(0)},${seq.y0.toFixed(0)} ` +
                    `(gap ${(gap / 1000).toFixed(0)}ms, dist ${d.toFixed(0)}px, ` +
                    `desktop=${seq.desktop})`);
                if (seq.desktop && last.desktop)
                    this._sendSleep();
                return;
            }
            this._dbg(`tap (gap ${(gap / 1000).toFixed(0)}ms, dist ${d.toFixed(0)}px)`);
        }
        this._lastTap = {x: seq.x0, y: seq.y0, t: now, desktop: seq.desktop};
    }

    _int(key, fallback) {
        try {
            return this._settings?.get_int(key) ?? fallback;
        } catch (e) {
            return fallback;
        }
    }

    _sweep(now) {
        for (const [key, seq] of this._seqs) {
            if (now - seq.t0 > STALE_US)
                this._seqs.delete(key);
        }
    }

    /*
     * 「桌面」判定（双击熄屏只在桌面上生效）：
     *   - shell chrome 黑名单：顶栏、Dash to Dock（整条，含空白背景）、
     *     虚拟键盘、通知横幅——这些不是桌面；
     *   - 窗口判定：落点被任何应用窗口（NORMAL/DIALOG/MODAL_DIALOG 等）
     *     覆盖就拒绝；窗口类型 DESKTOP（就是 DING 桌面）放行。
     */
    _isDesktopPoint(x, y) {
        if (Main.overview?.visible)
            return false;

        let actor = null;
        try {
            actor = global.stage.get_actor_at_pos(Clutter.PickMode.ALL, x, y);
        } catch (e) {
            actor = null;
        }

        if (actor) {
            if (Main.panel && this._isDescendant(actor, Main.panel))
                return false;
            if (this._hasAncestorNamed(actor, 'dashtodockContainer'))
                return false;
            const keyboard = Main.keyboard?.visible
                ? Main.keyboard.keyboardActor : null;
            if (keyboard && this._isDescendant(actor, keyboard))
                return false;
            if (this._hasStyleAncestor(actor, 'notification-banner'))
                return false;
        }

        try {
            const activeWs = global.workspace_manager.get_active_workspace();
            for (const wa of global.get_window_actors()) {
                if (!wa.is_visible?.())
                    continue; // 最小化/其他工作区的窗口不挡桌面
                const mw = wa.get_meta_window();
                if (!mw)
                    continue;
                if (mw.located_on_workspace &&
                    !mw.located_on_workspace(activeWs))
                    continue;
                if (mw.get_window_type() === Meta.WindowType.DESKTOP) {
                    const rect = mw.get_frame_rect();
                    if (x >= rect.x && x < rect.x + rect.width &&
                        y >= rect.y && y < rect.y + rect.height) {
                        // 由 DING 桌面窗口自行判定空白区双击（避免图标双击误熄屏）；
                        // 仅在 DING 关闭、无 DESKTOP 窗口时由本扩展兜底接管。
                        this._dbg('yield to DESKTOP window (DING)');
                        return false;
                    }
                    continue;
                }
                const rect = mw.get_frame_rect();
                if (x >= rect.x && x < rect.x + rect.width &&
                    y >= rect.y && y < rect.y + rect.height)
                    return false;
            }
        } catch (e) {
            // 拿不到窗口列表时保守放行（锁屏/会话特殊状态下 captured-event
            // 本来就收不到事件）
        }
        return true;
    }

    _hasAncestorNamed(actor, name) {
        let node = actor;
        let guard = 0;
        while (node && guard++ < 64) {
            if (node.name === name)
                return true;
            node = node.get_parent();
        }
        return false;
    }

    _hasStyleAncestor(actor, styleFragment) {
        let node = actor;
        let guard = 0;
        while (node && guard++ < 64) {
            const style = node.style_class;
            if (typeof style === 'string' && style.includes(styleFragment))
                return true;
            node = node.get_parent();
        }
        return false;
    }

    _isDescendant(actor, ancestor) {
        let node = actor;
        let guard = 0;
        while (node && guard++ < 64) {
            if (node === ancestor)
                return true;
            node = node.get_parent();
        }
        return false;
    }

    // 通知守护进程熄屏（锁屏 + PowerSaveMode=1）。fire-and-forget：
    // 失败只记日志，绝不影响触摸事件流。
    _sendSleep() {
        if (this._sending)
            return;
        let enabled = true;
        try {
            enabled = this._settings?.get_boolean('sleep-enabled') ?? true;
        } catch (e) {
            enabled = true;
        }
        if (!enabled) {
            this._dbg('sleep disabled by settings');
            return;
        }

        this._sending = true;
        const cancellable = new Gio.Cancellable();
        this._sleepCancel = cancellable;
        const client = new Gio.SocketClient();
        const addr = Gio.UnixSocketAddress.new(SOCKET_PATH);
        client.connect_async(addr, cancellable, (c, res) => {
            try {
                const conn = c.connect_finish(res);
                const out = conn.get_output_stream();
                out.write_all('SLEEP\n', null);
                conn.close(null);
                this._dbg('SLEEP sent');
            } catch (e) {
                if (!cancellable.is_cancelled())
                    console.warn(`tb-double-tap: sleep request failed: ${e}`);
            } finally {
                this._sending = false;
            }
        });
        // 没有守护进程时 1s 内放弃，避免挂着一堆 pending 连接
        GLib.timeout_add(GLib.PRIORITY_DEFAULT, 1000, () => {
            if (this._sleepCancel === cancellable) {
                cancellable.cancel();
                this._sleepCancel = null;
                this._sending = false;
            }
            return GLib.SOURCE_REMOVE;
        });
    }
}
