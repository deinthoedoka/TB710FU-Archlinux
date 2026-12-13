import GObject from 'gi://GObject';
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {QuickToggle, SystemIndicator} from 'resource:///org/gnome/shell/ui/quickSettings.js';

const BUS_NAME = 'org.tb710fu.UsbMode';
const OBJ_PATH = '/org/tb710fu/UsbMode';
const IFACE_NAME = 'org.tb710fu.UsbMode';

function formatSubtitle(mode, state, speed, locked) {
    if (mode !== 'mtp')
        return '仅充电';
    if (state === 'configured') {
        if (locked)
            return '已锁定';
        if (speed === 'super-speed-plus')
            return 'USB3 10G';
        if (speed === 'super-speed')
            return 'USB3 5G';
        if (speed === 'high-speed')
            return 'USB2';
        return '已连接';
    }
    return 'MTP 待连接';
}

const UsbModeToggle = GObject.registerClass(
class UsbModeToggle extends QuickToggle {
    _init() {
        super._init({
            title: 'USB 传输',
            iconName: 'drive-harddisk-usb-symbolic',
            toggleMode: true,
        });

        this._alive = true;
        this._busy = false;
        this._syncing = false;
        this._sigId = 0;

        this._clickedId = this.connect('clicked', () => {
            if (this._syncing || this._busy)
                return;
            const target = this.checked ? 'mtp' : 'charge';
            this._setMode(target);
        });

        this._subscribeSignals();
        this._refreshStatus();
    }

    _subscribeSignals() {
        try {
            this._sigId = Gio.DBus.system.signal_subscribe(
                BUS_NAME,
                IFACE_NAME,
                'StatusChanged',
                OBJ_PATH,
                null,
                Gio.DBusSignalFlags.NONE,
                (_conn, _sender, _path, _iface, _sig, params) => {
                    if (!this._alive || this._busy)
                        return;
                    try {
                        const [mode, state, speed, locked] = params.deep_unpack();
                        this._applyStatus(mode, state, speed, locked);
                    } catch (e) {
                        console.warn(`tb-usb-toggle: StatusChanged unpack failed: ${e}`);
                    }
                }
            );
        } catch (e) {
            console.warn(`tb-usb-toggle: signal_subscribe failed: ${e}`);
        }
    }

    _applyStatus(mode, state, speed, locked) {
        this._syncing = true;
        try {
            this.checked = (mode === 'mtp');
            this.subtitle = formatSubtitle(mode, state, speed, locked);
            this.reactive = true;
            this.opacity = 255;
        } finally {
            this._syncing = false;
        }
    }

    _refreshStatus() {
        Gio.DBus.system.call(
            BUS_NAME,
            OBJ_PATH,
            IFACE_NAME,
            'GetStatus',
            null,
            GLib.VariantType.new('(sssb)'),
            Gio.DBusCallFlags.NONE,
            3000,
            null,
            (conn, res) => {
                if (!this._alive)
                    return;
                try {
                    const reply = conn.call_finish(res);
                    const [mode, state, speed, locked] = reply.deep_unpack();
                    this._applyStatus(mode, state, speed, locked);
                } catch (e) {
                    this.subtitle = '服务未就绪';
                    this.reactive = false;
                    this.opacity = 128;
                }
            }
        );
    }

    _setMode(target) {
        this._busy = true;
        this.reactive = false;
        this.subtitle = '切换中…';

        Gio.DBus.system.call(
            BUS_NAME,
            OBJ_PATH,
            IFACE_NAME,
            'SetMode',
            GLib.Variant.new('(s)', [target]),
            GLib.VariantType.new('(bs)'),
            Gio.DBusCallFlags.NONE,
            30000,
            null,
            (conn, res) => {
                if (!this._alive)
                    return;
                this._busy = false;
                try {
                    const reply = conn.call_finish(res);
                    const [ok, msg] = reply.deep_unpack();
                    if (!ok)
                        console.warn(`tb-usb-toggle: SetMode(${target}) failed: ${msg}`);
                } catch (e) {
                    console.warn(`tb-usb-toggle: SetMode(${target}) error: ${e}`);
                }
                this._refreshStatus();
            }
        );
    }

    destroy() {
        this._alive = false;
        if (this._sigId) {
            try {
                Gio.DBus.system.signal_unsubscribe(this._sigId);
            } catch (e) {
                // ignore
            }
            this._sigId = 0;
        }
        if (this._clickedId) {
            this.disconnect(this._clickedId);
            this._clickedId = 0;
        }
        super.destroy();
    }
});

const UsbModeIndicator = GObject.registerClass(
class UsbModeIndicator extends SystemIndicator {
    _init() {
        super._init();
        this._toggle = new UsbModeToggle();
        this.quickSettingsItems.push(this._toggle);
    }

    destroy() {
        this.quickSettingsItems.forEach(item => item.destroy());
        super.destroy();
    }
});

export default class UsbToggleExtension extends Extension {
    enable() {
        this._indicator = new UsbModeIndicator();
        Main.panel.statusArea.quickSettings.addExternalIndicator(this._indicator);
    }

    disable() {
        this._indicator?.destroy();
        this._indicator = null;
    }
}
