/* TB710FU OSK toolbar
 *
 * 2026-11-19 user request: a row of buttons directly above the on-screen
 * keyboard with 全选 / 剪切 / 复制 / 粘贴 / 剪贴板 / 撤销 / 重做 / 返回.
 *
 * Implementation notes (GNOME Shell 51.1, verified against the JS that ships in
 * libshell-51.so):
 *   - Main.keyboard is Keyboard.KeyboardManager; it emits 'visibility-changed'
 *     and exposes `visible` + `keyboardActor`.
 *   - The keyboard actor is a vertical St.BoxLayout (suggestions + keys) whose
 *     height is fixed by Keyboard._relayout() to monitor.height/3 or /4.  We
 *     insert the toolbar as its first child and grow the actor by the toolbar
 *     height, so the key area keeps its size and the toolbar sits above it
 *     inside the compositor's input-panel group (no overlap with app content,
 *     and Chrome keeps the work area in sync).
 *   - Keys are injected through a Clutter virtual keyboard device
 *     (`seat.create_virtual_device(KEYBOARD_DEVICE).notify_keyval()`), which is
 *     exactly what the shell's own OSK does for Shift/Ctrl.
 *   - The clipboard is St.Clipboard, which on Wayland goes through
 *     mutter's MetaSelection (get_text is async with a (clipboard, text)
 *     callback, so polling it never blocks the compositor).
 */

import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import Pango from 'gi://Pango';
import St from 'gi://St';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

const BUTTONS = [
    {id: 'select-all', label: '全选'},
    {id: 'cut', label: '剪切'},
    {id: 'copy', label: '复制'},
    {id: 'paste', label: '粘贴'},
    {id: 'clipboard', label: '剪贴板'},
    {id: 'undo', label: '撤销'},
    {id: 'redo', label: '重做'},
    {id: 'back', label: '返回'},
];

const HISTORY_MAX = 20;
const HISTORY_MAX_LEN = 4000;
const POLL_INTERVAL_MS = 2000;
const CAPTURE_DELAY_MS = 400;

const Toolbar = GObject.registerClass(
class Toolbar extends St.BoxLayout {
    _init(onActivate) {
        super._init({
            name: 'tb-osk-toolbar',
            style_class: 'tb-osk-toolbar',
            orientation: Clutter.Orientation.HORIZONTAL,
            x_expand: true,
            y_expand: false,
            reactive: true,
            can_focus: false,
        });

        this._onActivate = onActivate;
        this._buttons = new Map();

        for (const {id, label} of BUTTONS) {
            const button = new St.Button({
                style_class: 'tb-osk-toolbar-button',
                x_expand: true,
                y_expand: true,
                can_focus: false,
                track_hover: true,
            });
            button.set_label(label);
            button.connect('clicked', () => this._onActivate(id));
            this.add_child(button);
            this._buttons.set(id, button);
        }
    }

    setClipboardActive(active) {
        const button = this._buttons.get('clipboard');
        if (!button)
            return;
        if (active)
            button.add_style_pseudo_class('checked');
        else
            button.remove_style_pseudo_class('checked');
    }
});

export default class OskToolbarExtension extends Extension {
    enable() {
        this._history = [];
        this._device = null;
        this._pollId = 0;
        this._captureId = 0;
        this._panel = null;
        this._backdrop = null;
        this._captureToken = 0;
        this._patched = null;

        this._theme = St.ThemeContext.get_for_stage(global.stage).get_theme();
        this._css = this.dir.get_child('stylesheet.css');
        try {
            this._theme.load_stylesheet(this._css);
        } catch (e) {
            console.error(`tb-osk-toolbar: cannot load stylesheet: ${e}`);
        }

        this._settings = null;
        this._settingsId = 0;
        try {
            this._settings = this.getSettings();
            this._settingsId = this._settings.connect('changed::keyboard-scale',
                () => this._relayoutKeyboard());
        } catch (e) {
            console.debug(`tb-osk-toolbar: settings unavailable: ${e}`);
        }

        this._toolbar = new Toolbar(id => this._activate(id));

        this._visibilityId = Main.keyboard.connect('visibility-changed',
            () => this._sync());
        this._monitorsId = Main.layoutManager.connect('monitors-changed',
            () => this._sync());

        this._sync();
        console.debug('tb-osk-toolbar: enabled');
    }

    disable() {
        if (this._visibilityId) {
            Main.keyboard.disconnect(this._visibilityId);
            this._visibilityId = 0;
        }
        if (this._monitorsId) {
            Main.layoutManager.disconnect(this._monitorsId);
            this._monitorsId = 0;
        }

        if (this._settings && this._settingsId) {
            this._settings.disconnect(this._settingsId);
            this._settingsId = 0;
        }
        this._settings = null;

        this._stopPolling();
        this._closePanel();
        this._unpatchRelayout();

        if (this._toolbar) {
            this._toolbar.destroy();
            this._toolbar = null;
        }

        if (this._device) {
            // Release anything we may have left pressed before dropping it
            try {
                this._device.run_dispose();
            } catch (e) {
                console.debug(`tb-osk-toolbar: virtual device dispose: ${e}`);
            }
            this._device = null;
        }

        if (this._theme && this._css) {
            try {
                this._theme.unload_stylesheet(this._css);
            } catch (e) {
                console.debug(`tb-osk-toolbar: unload stylesheet: ${e}`);
            }
        }
        this._theme = null;
        this._css = null;
        console.debug('tb-osk-toolbar: disabled');
    }

    /* ----- attachment to the OSK -------------------------------------- */

    _sync() {
        const kb = Main.keyboard?.keyboardActor ?? null;

        if (!kb) {
            // The OSK was torn down (touch-mode off); drop our row with it.
            if (this._toolbar?.get_parent())
                this._toolbar.get_parent().remove_child(this._toolbar);
            this._stopPolling();
            this._closePanel();
            return;
        }

        if (this._toolbar && this._toolbar.get_parent() !== kb) {
            if (this._toolbar.get_parent())
                this._toolbar.get_parent().remove_child(this._toolbar);
            kb.insert_child_at_index(this._toolbar, 0);
        }

        if (kb)
            this._patchRelayout(kb);

        if (Main.keyboard.visible) {
            this._startPolling();
        } else {
            this._stopPolling();
            this._closePanel();
        }
    }

    /* ----- keep the key area at its normal size ----------------------- */

    /*
     * Keyboard._relayout() computes the keyboard height (monitor/3 or /4,
     * clamped to the natural height and monitor/2) and is called from
     * _open() *before* _animateShow() eases translation_y to -this.height.
     * Adding our row afterwards would therefore slide the last key row off
     * the screen, so we wrap _relayout and add the toolbar height there:
     * the animation target, the input panel extent and the work area all
     * end up consistent, and the keys keep their original size.
     */
    _patchRelayout(kb) {
        if (this._patched && this._patched.kb === kb)
            return;

        this._unpatchRelayout();

        const original = kb._relayout;
        if (typeof original !== 'function')
            return;

        const patched = () => {
            original.call(kb);
            this._adjustKeyboardHeight(kb);
        };

        kb._relayout = patched;
        this._patched = {kb, original};
    }

    _unpatchRelayout() {
        if (!this._patched)
            return;
        const {kb, original} = this._patched;
        this._patched = null;
        try {
            if (typeof kb.is_destroyed === 'function' ? !kb.is_destroyed() : true)
                kb._relayout = original;
        } catch (e) {
            console.debug(`tb-osk-toolbar: unpatch relayout: ${e}`);
        }
    }

    _scale() {
        if (!this._settings)
            return 1.0;
        const value = this._settings.get_double('keyboard-scale');
        return Number.isFinite(value) && value > 0 ? value : 1.0;
    }

    _adjustKeyboardHeight(kb) {
        const monitor = Main.layoutManager.keyboardMonitor;
        if (!monitor)
            return;

        // kb.height is what the shell just computed (screen/3 landscape,
        // screen/4 portrait, clamped to the natural height).  Scale it and
        // put our row on top of that, so the keys keep the size implied by
        // keyboard-scale instead of giving 40px away to the toolbar.
        const stock = kb.height;
        if (!(stock > 0))
            return;

        let toolbarHeight = 0;
        const toolbar = this._toolbar;
        if (toolbar && toolbar.get_parent())
            [, toolbarHeight] = toolbar.get_preferred_height(-1);

        const [, natural] = kb.get_preferred_height(-1);
        const maxHeight = monitor.height / 2;

        let height = stock * this._scale() + toolbarHeight;
        if (height > maxHeight)
            height = maxHeight;
        if (height < natural)
            height = natural;

        kb.height = height;
        if (Main.keyboard.visible)
            kb.translation_y = -height;
    }

    _relayoutKeyboard() {
        const kb = Main.keyboard?.keyboardActor ?? null;
        if (!kb || typeof kb._relayout !== 'function')
            return;
        try {
            // Goes through the patched _relayout, so it also re-applies the scale.
            kb._relayout();
        } catch (e) {
            console.error(`tb-osk-toolbar: relayout: ${e}`);
        }
    }

    /* ----- key injection ---------------------------------------------- */

    _virtualDevice() {
        if (this._device)
            return this._device;

        try {
            const seat = global.stage.context.get_backend().get_default_seat();
            this._device = seat.create_virtual_device(
                Clutter.InputDeviceType.KEYBOARD_DEVICE);
        } catch (e) {
            console.error(`tb-osk-toolbar: cannot create virtual keyboard: ${e}`);
        }
        return this._device;
    }

    _send(modifiers, keyval) {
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
            console.error(`tb-osk-toolbar: key injection failed: ${e}`);
        }
    }

    _activate(id) {
        switch (id) {
        case 'select-all':
            this._send([Clutter.KEY_Control_L], Clutter.KEY_a);
            break;
        case 'cut':
            this._send([Clutter.KEY_Control_L], Clutter.KEY_x);
            this._captureSoon();
            break;
        case 'copy':
            this._send([Clutter.KEY_Control_L], Clutter.KEY_c);
            this._captureSoon();
            break;
        case 'paste':
            this._send([Clutter.KEY_Control_L], Clutter.KEY_v);
            break;
        case 'undo':
            this._send([Clutter.KEY_Control_L], Clutter.KEY_z);
            break;
        case 'redo':
            this._send([Clutter.KEY_Control_L, Clutter.KEY_Shift_L], Clutter.KEY_z);
            break;
        case 'back':
            this._send([Clutter.KEY_Alt_L], Clutter.KEY_Left);
            break;
        case 'clipboard':
            this._openPanel();
            break;
        default:
            break;
        }
    }

    /* ----- clipboard -------------------------------------------------- */

    _readClipboard(callback) {
        const clipboard = St.Clipboard.get_default();
        const token = ++this._captureToken;
        try {
            clipboard.get_text(St.ClipboardType.CLIPBOARD, (_clipboard, text) => {
                if (token !== this._captureToken)
                    return;
                if (text)
                    this._remember(text);
                if (callback)
                    callback(text ?? '');
            });
        } catch (e) {
            console.error(`tb-osk-toolbar: clipboard read failed: ${e}`);
            if (callback)
                callback('');
        }
    }

    _remember(text) {
        const entry = text.replace(/\r\n/g, '\n');
        if (!entry.trim() || entry.length > HISTORY_MAX_LEN)
            return;

        const index = this._history.indexOf(entry);
        if (index === 0)
            return;
        if (index > 0)
            this._history.splice(index, 1);
        this._history.unshift(entry);
        if (this._history.length > HISTORY_MAX)
            this._history.length = HISTORY_MAX;
    }

    _captureSoon() {
        if (this._captureId)
            return;
        this._captureId = GLib.timeout_add_once(GLib.PRIORITY_DEFAULT,
            CAPTURE_DELAY_MS, () => {
                this._captureId = 0;
                this._readClipboard();
            });
    }

    _startPolling() {
        if (this._pollId)
            return;
        this._readClipboard();
        this._pollId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, POLL_INTERVAL_MS, () => {
            this._readClipboard();
            return GLib.SOURCE_CONTINUE;
        });
    }

    _stopPolling() {
        if (this._pollId) {
            GLib.source_remove(this._pollId);
            this._pollId = 0;
        }
        if (this._captureId) {
            GLib.source_remove(this._captureId);
            this._captureId = 0;
        }
    }

    _pasteText(text) {
        const clipboard = St.Clipboard.get_default();
        try {
            clipboard.set_text(St.ClipboardType.CLIPBOARD, text);
        } catch (e) {
            console.error(`tb-osk-toolbar: clipboard write failed: ${e}`);
        }
        this._remember(text);
        this._closePanel();
        this._send([Clutter.KEY_Control_L], Clutter.KEY_v);
    }

    /* ----- clipboard panel -------------------------------------------- */

    _openPanel() {
        if (this._panel) {
            this._closePanel();
            return;
        }

        this._closePanel();
        this._toolbar?.setClipboardActive(true);

        // Pick up whatever the user copied last before showing the list, but
        // never wait forever for a slow clipboard owner.
        let built = false;
        const build = () => {
            if (built)
                return;
            built = true;
            this._buildPanel();
        };
        this._readClipboard(build);
        GLib.timeout_add_once(GLib.PRIORITY_DEFAULT, 500, build);
    }

    _buildPanel() {
        this._closePanel();
        if (!this._toolbar || !Main.keyboard.visible)
            return;

        const monitor = Main.layoutManager.primaryMonitor;
        if (!monitor)
            return;

        const [toolbarX, toolbarY] = this._toolbar.get_transformed_position();
        const toolbarTop = Math.max(monitor.y,
            Math.round(Number.isFinite(toolbarY) ? toolbarY : monitor.y + monitor.height));

        // The backdrop only covers the area above the toolbar, so the
        // keyboard stays usable while the list is open.
        const backdrop = new St.Widget({
            style_class: 'tb-osk-clip-backdrop',
            reactive: true,
            x: monitor.x,
            y: monitor.y,
            width: monitor.width,
            height: Math.max(0, toolbarTop - monitor.y),
        });
        const click = new Clutter.ClickGesture();
        click.connect('recognize', () => this._closePanel());
        backdrop.add_action(click);
        Main.layoutManager.uiGroup.add_child(backdrop);
        this._backdrop = backdrop;

        const panel = new St.BoxLayout({
            style_class: 'tb-osk-clip-panel',
            orientation: Clutter.Orientation.VERTICAL,
            reactive: true,
        });

        const header = new St.BoxLayout({
            style_class: 'tb-osk-clip-header',
            orientation: Clutter.Orientation.HORIZONTAL,
            x_expand: true,
        });
        header.add_child(new St.Label({
            text: '剪贴板历史（点一条即粘贴）',
            style_class: 'tb-osk-clip-title',
            x_expand: true,
            y_align: Clutter.ActorAlign.CENTER,
        }));
        const clear = new St.Button({
            style_class: 'tb-osk-clip-clear',
            can_focus: false,
        });
        clear.set_label('清空');
        clear.connect('clicked', () => {
            this._history = [];
            this._buildPanel();
        });
        header.add_child(clear);
        panel.add_child(header);

        if (this._history.length === 0) {
            panel.add_child(new St.Label({
                text: '还没有记录：复制一次文字就会出现在这里。',
                style_class: 'tb-osk-clip-empty',
            }));
        } else {
            const scroll = new St.ScrollView({
                style_class: 'tb-osk-clip-scroll',
                hscrollbar_policy: St.PolicyType.NEVER,
                vscrollbar_policy: St.PolicyType.AUTOMATIC,
            });
            const list = new St.BoxLayout({
                style_class: 'tb-osk-clip-list',
                orientation: Clutter.Orientation.VERTICAL,
                x_expand: true,
            });

            for (const text of this._history) {
                const button = new St.Button({
                    style_class: 'tb-osk-clip-item',
                    x_expand: true,
                    can_focus: false,
                    track_hover: true,
                });
                const label = new St.Label({
                    text: text.replace(/\s+/g, ' ').trim().slice(0, 200),
                    style_class: 'tb-osk-clip-item-label',
                    x_expand: true,
                    y_align: Clutter.ActorAlign.CENTER,
                });
                label.clutter_text.ellipsize = Pango.EllipsizeMode.END;
                label.clutter_text.line_wrap = false;
                button.set_child(label);
                button.connect('clicked', () => this._pasteText(text));
                list.add_child(button);
            }

            scroll.set_child(list);
            panel.add_child(scroll);
        }

        Main.layoutManager.uiGroup.add_child(panel);
        this._panel = panel;

        const width = Math.min(Math.round(monitor.width * 0.86), 760);
        panel.set_width(width);

        const [, naturalHeight] = panel.get_preferred_height(width);
        const limit = Math.max(140, toolbarTop - monitor.y - 16);
        const height = Math.min(Math.max(naturalHeight, 120), limit);

        panel.set_position(
            Math.round(monitor.x + (monitor.width - width) / 2),
            Math.max(monitor.y + 8, toolbarTop - height - 10));
        panel.set_height(height);
    }

    _closePanel() {
        if (this._panel) {
            this._panel.destroy();
            this._panel = null;
        }
        if (this._backdrop) {
            this._backdrop.destroy();
            this._backdrop = null;
        }
        this._toolbar?.setClipboardActive(false);
    }
}
