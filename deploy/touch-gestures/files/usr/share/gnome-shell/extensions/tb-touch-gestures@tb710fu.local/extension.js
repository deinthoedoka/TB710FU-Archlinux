/* TB710FU touch gestures — Android-style full-screen navigation
 *
 * 2026-11-19 user request: 「平板增加手势功能，类似于安卓那种全面屏手势，
 * 不然点击比较费劲」.
 *
 *   - 左/右边缘内滑      → 返回（Alt+←，和 OSK 工具条的「返回」一致）
 *   - 底边上滑           → 多任务总览（Overview，≈ 安卓的最近任务）
 *   - 底边上滑（高一点）   → 应用网格：GNOME 总览里点「显示应用程序」
 *   - 顶栏下滑           → 快捷设置/通知
 *
 * 为什么用 stage 的 captured-event 自己判手势，而不是 Clutter 手势动作：
 *
 *   mutter 51 的触摸分发在 src/wayland/meta-wayland-touch.c 里，
 *   meta_wayland_touch_handle_event() 把事件发给客户端之后**永远返回 FALSE**
 *   （指针事件处理成功返回 TRUE），所以触摸事件会继续走 Clutter stage 分发——
 *   也就是说 shell 扩展能看见每一下触摸，即使落在应用窗口上
 *   （shell 自己的 dnd.js 就是靠这一点在触屏上拖放）。
 *
 *   代价是反过来的不成立：事件在 mutter 的 clutter_event_add_filter 阶段就已经
 *   交给客户端了，shell 的 captured-event 再返回 EVENT_STOP 也收不回。
 *   因此本扩展**从不拦截事件**，只做观察：位移过阈值就执行动作，应用照常收到
 *   这段触摸。也正因为不拦截，"边缘 24px 内点一下"依然是正常点击，不会出现
 *   安卓那种窄条死区。
 *
 * 多指：每根手指必须分开记账。平板是拿在手上的，手指经常搭在屏幕边缘，
 * 那些静止的触摸如果和真正滑动的那根混在一个状态里，就会把坐标、结束时机
 * 全搅乱。这里用 mutter 的 per-sequence 对象 ClutterSprite 当 key
 * （dnd.js 也是这么区分手指的：backend.get_sprite(stage, event) 的身份比较）。
 *
 * 其它约定（都在 shell 51.1 的 JS 里核过）：
 *   - 只对"内容"起手的手势生效：panel / dock / 虚拟键盘单独分类，其余放行。
 *   - Main.overview.show() 在已显示时是 no-op，showApps() 同理，所以
 *     "上滑停住切应用网格"走 overview.dash.showAppsButton.checked。
 *   - 快捷设置走 Main.panel.toggleQuickSettings()。
 *   - session-modes 只有 user：锁屏时扩展不加载。
 */

import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import St from 'gi://St';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const TOUCH_BEGIN = Clutter.EventType.TOUCH_BEGIN;
const TOUCH_UPDATE = Clutter.EventType.TOUCH_UPDATE;
const TOUCH_END = Clutter.EventType.TOUCH_END;
const TOUCH_CANCEL = Clutter.EventType.TOUCH_CANCEL;

// 方向判定前先等这么多位移，避免手抖就定死方向
const RESOLVE_DISTANCE = 12;
// 垂直/水平"串味"的惩罚系数：score = 主方向位移 - PENALTY * 次方向位移
const PENALTY = 1.4;
// 一根手指的状态多久没更新就当作丢了（触摸被 grab 吃掉时不会有 END）
const STALE_US = 5 * 1000 * 1000;
const MARGIN = 8;

const INDICATOR_WIDTH = 44;
const INDICATOR_HEIGHT = 64;
const INDICATOR_MARGIN = 6;

export default class TouchGesturesExtension extends Extension {
    enable() {
        this._settings = null;
        this._states = new Map();
        this._device = null;
        this._stageId = 0;
        this._theme = null;
        this._css = null;

        try {
            this._settings = this.getSettings();
        } catch (e) {
            console.error(`tb-touch-gestures: settings unavailable: ${e}`);
            return;
        }

        this._theme = St.ThemeContext.get_for_stage(global.stage).get_theme();
        this._css = this.dir.get_child('stylesheet.css');
        try {
            this._theme.load_stylesheet(this._css);
        } catch (e) {
            console.error(`tb-touch-gestures: cannot load stylesheet: ${e}`);
        }

        this._stageId = global.stage.connect('captured-event',
            (_actor, event) => this._onCapturedEvent(event));

        console.debug('tb-touch-gestures: enabled');
    }

    disable() {
        if (this._stageId) {
            global.stage.disconnect(this._stageId);
            this._stageId = 0;
        }

        for (const key of [...this._states.keys()])
            this._endGesture(key);
        this._states.clear();

        if (this._device) {
            try {
                this._device.run_dispose();
            } catch (e) {
                console.debug(`tb-touch-gestures: virtual device dispose: ${e}`);
            }
            this._device = null;
        }

        if (this._theme && this._css) {
            try {
                this._theme.unload_stylesheet(this._css);
            } catch (e) {
                console.debug(`tb-touch-gestures: unload stylesheet: ${e}`);
            }
        }
        this._theme = null;
        this._css = null;
        this._settings = null;

        console.debug('tb-touch-gestures: disabled');
    }

    /* ----- 事件入口 ---------------------------------------------------- */

    _dbg(message) {
        let on = false;
        try {
            on = this._settings?.get_boolean('debug-log') ?? false;
        } catch (e) {
            on = false;
        }
        if (on)
            console.log(`tb-touch-gestures: ${message}`);
    }

    // mutter 给每一根手指（每个触摸序列）分配一个 ClutterSprite，身份稳定，
    // 正好当 map key 用；拿不到就退回单一 "stage" 槽位。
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

    _onCapturedEvent(event) {
        const type = event.type();
        if (type !== TOUCH_BEGIN && type !== TOUCH_UPDATE &&
            type !== TOUCH_END && type !== TOUCH_CANCEL)
            return Clutter.EVENT_PROPAGATE;

        const key = this._sequenceKey(event);

        if (type === TOUCH_BEGIN)
            this._onBegin(event, key);
        else if (type === TOUCH_UPDATE)
            this._onUpdate(event, key);
        else if (type === TOUCH_END) {
            this._dbg('evt END');
            this._endGesture(key);
        } else {
            this._dbg('evt CANCEL');
            this._endGesture(key, true);
        }

        // 永远放行：触摸已经先交给客户端了，拦截只会让应用丢帧/丢序列
        return Clutter.EVENT_PROPAGATE;
    }

    _onBegin(event, key) {
        const now = GLib.get_monotonic_time();
        this._sweep(now);

        if (this._states.has(key)) {
            this._dbg('skip: sequence already tracked');
            return;
        }
        if (Main.overview?.visible) {
            this._dbg('skip: overview visible');
            return;
        }

        let coords;
        try {
            coords = event.get_coords();
        } catch (e) {
            this._dbg(`skip: no coords (${e})`);
            return;
        }
        const [x, y] = coords;
        if (!Number.isFinite(x) || !Number.isFinite(y)) {
            this._dbg(`skip: bad coords ${x},${y}`);
            return;
        }

        const monitor = this._monitorAt(x, y);
        if (!monitor) {
            this._dbg('skip: no monitor');
            return;
        }

        const target = this._classifyTarget(x, y);
        const candidates = [];
        this._dbg(`begin ${x.toFixed(0)},${y.toFixed(0)} target=${target} ` +
            `monitor=${monitor.x},${monitor.y} ${monitor.width}x${monitor.height}`);

        // 左右边缘 → 返回（桌面、窗口、桌面图标上都可以）
        if (this._settings.get_boolean('back-enabled') && target === 'content') {
            const edge = this._settings.get_int('edge-width');
            if (x - monitor.x <= edge)
                candidates.push('back-left');
            else if (monitor.x + monitor.width - x <= edge)
                candidates.push('back-right');
        }

        // 底边 → 多任务/主屏。虚拟键盘弹着时键区正好压在底边，跳过
        if (this._settings.get_boolean('home-enabled') && target === 'content' &&
            !Main.keyboard?.visible) {
            const band = this._settings.get_int('bottom-band');
            if (monitor.y + monitor.height - y <= band)
                candidates.push('home');
        }

        // 顶边 → 快捷设置。
        // 顶栏自己接不了：面板上有 Clutter.ClickGesture，触摸序列一被它 claim，
        // stage 的 captured-event 就收不到 UPDATE 了（只能看到 BEGIN）。
        // 所以手势区是"顶栏下沿往下 top-band 像素"；全屏应用没有顶栏时
        // 就是屏幕最上面那一条。
        if (this._settings.get_boolean('top-enabled') && target === 'content') {
            const panelHeight = Main.panel?.visible ? Main.layoutManager.panelBox.height : 0;
            const band = this._settings.get_int('top-band');
            if (y - monitor.y <= panelHeight + band)
                candidates.push('top');
        }

        this._dbg(`candidates=${candidates.join(',') || '-'}`);
        if (candidates.length === 0)
            return;

        this._states.set(key, {
            key,
            candidates,
            kind: candidates.length === 1 ? candidates[0] : null,
            side: candidates[0] === 'back-right' ? 'right' : 'left',
            target,
            x0: x,
            y0: y,
            x,
            y,
            monitor,
            fired: false,
            indicator: null,
            loggedUpdate: false,
            lastUpdate: now,
        });
    }

    _onUpdate(event, key) {
        const g = this._states.get(key);
        if (!g)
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

        g.x = x;
        g.y = y;
        g.lastUpdate = GLib.get_monotonic_time();

        const dx = x - g.x0;
        const dy = y - g.y0;

        if (!g.loggedUpdate) {
            g.loggedUpdate = true;
            this._dbg(`first update ${x.toFixed(0)},${y.toFixed(0)} kind=${g.kind ?? '?'}`);
        }

        if (!g.kind) {
            if (Math.hypot(dx, dy) < RESOLVE_DISTANCE)
                return;
            g.kind = this._resolve(g.candidates, dx, dy);
            if (!g.kind)
                return;
            this._dbg(`resolved ${g.kind} at ${dx.toFixed(0)},${dy.toFixed(0)}`);
        }

        this._check(g, dx, dy);
    }

    _endGesture(key) {
        const g = this._states.get(key);
        if (!g)
            return;
        this._states.delete(key);

        this._dbg(`end kind=${g.kind ?? '?'} fired=${g.fired}`);


        if (g.indicator) {
            g.indicator.destroy();
            g.indicator = null;
        }
    }

    // 触摸被别的东西抢走时可能收不到 END，定期清理
    _sweep(now) {
        for (const [key, g] of this._states) {
            if (now - g.lastUpdate > STALE_US)
                this._endGesture(key);
        }
    }

    /* ----- 方向判定与动作 ---------------------------------------------- */

    _resolve(candidates, dx, dy) {
        let best = null;
        let bestScore = 0;

        for (const candidate of candidates) {
            let score;
            switch (candidate) {
            case 'back-left':
                score = dx - PENALTY * Math.abs(dy);
                break;
            case 'back-right':
                score = -dx - PENALTY * Math.abs(dy);
                break;
            case 'home':
                score = -dy - PENALTY * Math.abs(dx);
                break;
            case 'top':
                score = dy - PENALTY * Math.abs(dx);
                break;
            default:
                score = 0;
                break;
            }
            if (score > bestScore) {
                bestScore = score;
                best = candidate;
            }
        }

        return best;
    }

    _check(g, dx, dy) {
        const threshold = Math.max(16, this._settings.get_int('swipe-threshold'));

        switch (g.kind) {
        case 'back-left':
        case 'back-right': {
            const inward = g.kind === 'back-left' ? dx : -dx;
            this._updateIndicator(g, inward, threshold);

            if (g.fired || inward < threshold)
                return;

            g.fired = true;
            console.log(`tb-touch-gestures: edge swipe (${g.side}, ${g.target}) -> back`);
            this._sendKey([Clutter.KEY_Alt_L], Clutter.KEY_Left);
            break;
        }

        case 'home': {
            if (g.fired || -dy < threshold)
                return;
            g.fired = true;
            // 过阈值立刻开总览：总览一弹出就拿模态 grab，本 handler 之后再也
            // 收不到这一笔触摸的 UPDATE，所以"继续往上滑进应用网格"做不到；
            // 应用网格走 GNOME 原生路径（总览里点「显示应用程序」）。
            console.log(`tb-touch-gestures: bottom swipe (${g.target}) -> overview`);
            this._showOverview();
            break;
        }

        case 'top': {
            if (g.fired || dy < threshold)
                return;
            g.fired = true;
            console.log(`tb-touch-gestures: top swipe (${g.target}) -> quick settings`);
            try {
                Main.panel.toggleQuickSettings();
            } catch (e) {
                console.error(`tb-touch-gestures: quick settings: ${e}`);
            }
            break;
        }

        default:
            break;
        }
    }

    _showOverview() {
        try {
            if (!Main.overview.visible)
                Main.overview.show();
        } catch (e) {
            console.error(`tb-touch-gestures: overview: ${e}`);
        }
    }

    /* ----- 返回手势的提示胶囊 ------------------------------------------ */

    _updateIndicator(g, inward, threshold) {
        if (!this._settings.get_boolean('show-indicator'))
            return;

        const progress = Math.min(1, Math.max(0, inward / threshold));

        if (!g.indicator) {
            if (progress <= 0.02)
                return;
            this._createIndicator(g);
        }

        const monitor = g.monitor;
        const slide = (1 - progress) * (INDICATOR_WIDTH + INDICATOR_MARGIN);
        const x = g.side === 'left'
            ? monitor.x + INDICATOR_MARGIN - slide
            : monitor.x + monitor.width - INDICATOR_WIDTH - INDICATOR_MARGIN + slide;
        const y = Math.min(
            Math.max(g.y0 - INDICATOR_HEIGHT / 2, monitor.y + MARGIN),
            monitor.y + monitor.height - INDICATOR_HEIGHT - MARGIN);

        g.indicator.set_position(Math.round(x), Math.round(y));
        g.indicator.opacity = Math.round(90 + 165 * progress);
    }

    _createIndicator(g) {
        const box = new St.BoxLayout({
            style_class: 'tb-touch-back-indicator',
            reactive: false,
            can_focus: false,
            width: INDICATOR_WIDTH,
            height: INDICATOR_HEIGHT,
        });

        box.add_child(new St.Icon({
            style_class: 'tb-touch-back-icon',
            icon_name: g.side === 'left' ? 'go-previous-symbolic' : 'go-next-symbolic',
            icon_size: 26,
            x_expand: true,
            y_expand: true,
            x_align: Clutter.ActorAlign.CENTER,
            y_align: Clutter.ActorAlign.CENTER,
        }));

        Main.layoutManager.uiGroup.add_child(box);
        g.indicator = box;
    }

    /* ----- 起手位置判定 ------------------------------------------------ */

    _monitorAt(x, y) {
        const monitors = Main.layoutManager.monitors ?? [];
        for (const monitor of monitors) {
            if (x >= monitor.x && x < monitor.x + monitor.width &&
                y >= monitor.y && y < monitor.y + monitor.height)
                return monitor;
        }
        return Main.layoutManager.primaryMonitor ?? monitors[0] ?? null;
    }

    /*
     * 起手位置分类（黑名单式，其余一律放行）：
     *
     *   panel - 顶栏本身（顶部下滑必须能从顶栏起手）
     *   dock  - Dash to Dock（左边缘那一列；手势会让图标被拖起来）
     *   shell - 虚拟键盘（包括它上面的工具条）
     *   content - 其它一切：应用窗口、桌面背景、桌面图标（DING 的全屏 actor）、
     *             菜单、通知……
     *
     * 为什么不用"只认 global.window_group 下的窗口/背景"的白名单：
     * DING 会把一个全屏 actor 盖在桌面上，桌面因此不属于 window_group，
     * 白名单会把"在桌面上上滑"直接判死。黑名单能把这种第三方扩展的情况
     * 一起放过去。
     */
    _classifyTarget(x, y) {
        let actor;
        try {
            actor = global.stage.get_actor_at_pos(Clutter.PickMode.ALL, x, y);
        } catch (e) {
            actor = null;
        }
        if (!actor)
            return 'content';

        if (Main.panel && this._isDescendant(actor, Main.panel))
            return 'panel';

        // Dash to Dock：容器 actor 自带 name，稳定可查。只有按在图标上才排除
        // （图标被横向拖走会变成一个拖放操作）；dock 两侧的空白背景照常放行，
        // 这样全高左 dock 不会把左边的返回手势整条吃掉。
        if (this._hasAncestorNamed(actor, 'dashtodockContainer'))
            return this._overAppIcon(actor) ? 'dock' : 'content';

        const keyboard = Main.keyboard?.visible ? Main.keyboard.keyboardActor : null;
        if (keyboard && this._isDescendant(actor, keyboard))
            return 'shell';

        return 'content';
    }

    // dock 里的应用图标：AppIcon 带 app 属性（Dash to Dock 沿用 shell 的
    // AppDisplay.AppIcon），样式类里也有 app-well-app
    _overAppIcon(actor) {
        let node = actor;
        let guard = 0;
        while (node && guard++ < 64) {
            if (node.app)
                return true;
            const style = node.style_class;
            if (typeof style === 'string' && style.includes('app-well-app'))
                return true;
            if (node.name === 'dashtodockContainer')
                break;
            node = node.get_parent();
        }
        return false;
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

    /* ----- 按键注入 ---------------------------------------------------- */

    _virtualDevice() {
        if (this._device)
            return this._device;

        try {
            const seat = global.stage.context.get_backend().get_default_seat();
            this._device = seat.create_virtual_device(
                Clutter.InputDeviceType.KEYBOARD_DEVICE);
        } catch (e) {
            console.error(`tb-touch-gestures: cannot create virtual keyboard: ${e}`);
        }
        return this._device;
    }

    _sendKey(modifiers, keyval) {
        const device = this._virtualDevice();
        if (!device)
            return;

        let time = Clutter.get_current_event_time() * 1000;
        if (!time)
            time = GLib.get_monotonic_time();

        try {
            for (const mod of modifiers)
                device.notify_keyval(time, mod, Clutter.KeyState.PRESSED);
            device.notify_keyval(time, keyval, Clutter.KeyState.PRESSED);
            device.notify_keyval(time, keyval, Clutter.KeyState.RELEASED);
            for (const mod of [...modifiers].reverse())
                device.notify_keyval(time, mod, Clutter.KeyState.RELEASED);
        } catch (e) {
            console.error(`tb-touch-gestures: key injection failed: ${e}`);
        }
    }
}
