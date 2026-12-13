// Quick Settings menu for switching TB710FU USB-C DisplayPort cast modes:
//   mirror - mirror builtin DSI-1 onto external display via tb-dp-mirror
//   pad    - external display as primary desktop, tablet as DexHid keyboard+trackpad
//   extend - standard multi-monitor extended desktop
//   off    - turn off external display output (internal display only)

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import * as QuickSettings from 'resource:///org/gnome/shell/ui/quickSettings.js';

const CONFIG_NAME = 'tb-dp-cast.conf';
const CAST_CMD = '/usr/local/bin/tb-dp-cast';
const ICON_NAME = 'display-projector-symbolic';

const MODES = [
    {
        id: 'mirror',
        menuLabel: '镜像投屏',
        subtitle: '镜像投屏',
        idleSubtitle: '镜像 · 待机',
    },
    {
        id: 'pad',
        menuLabel: '触控板模式',
        subtitle: '触控板模式',
        idleSubtitle: '触控板 · 待机',
    },
    {
        id: 'extend',
        menuLabel: '扩展屏幕',
        subtitle: '扩展屏幕',
        idleSubtitle: '扩展 · 待机',
    },
    {
        id: 'off',
        menuLabel: '关闭投屏',
        subtitle: '已关闭',
        idleSubtitle: '已关闭',
    },
];

const MODE_MAP = new Map(MODES.map(m => [m.id, m]));

function configPath() {
    return GLib.build_filenamev([GLib.get_user_config_dir(), CONFIG_NAME]);
}

function logMessage(message) {
    log(`[tb-dp-cast] ${message}`);
}

export default class DpCastExtension extends Extension {
    enable() {
        this._mode = this._readMode();
        this._lastActiveMode = this._mode === 'off' ? 'mirror' : this._mode;
        this._connected = this._detectExternalConnected();
        this._items = new Map();
        this._addId = 0;
        this._reloadId = 0;
        this._monitorsChangedId = 0;
        this._menuOpenId = 0;
        this._fileMonitor = null;
        this._fileMonitorId = 0;

        this._toggle = new QuickSettings.QuickMenuToggle({
            title: '投屏模式',
            iconName: ICON_NAME,
        });
        this._toggle.menuEnabled = true;

        for (const mode of MODES) {
            const item = new PopupMenu.PopupMenuItem(mode.menuLabel);
            item.connect('activate', () => {
                this._applyMode(mode.id, true);
            });
            this._toggle.menu.addMenuItem(item);
            this._items.set(mode.id, item);
        }

        // Tapping the main tile flips quickly between mirror and pad (or wakes from off).
        this._toggle.connect('clicked', () => {
            let next;
            if (this._mode === 'off')
                next = this._lastActiveMode || 'mirror';
            else if (this._mode === 'mirror')
                next = 'pad';
            else
                next = 'mirror';
            this._applyMode(next, false);
        });

        this._menuOpenId = this._toggle.menu.connect('open-state-changed', (_menu, isOpen) => {
            if (isOpen)
                this._refresh();
        });

        this._monitorsChangedId = Main.layoutManager.connect('monitors-changed', () => {
            this._connected = this._detectExternalConnected();
            this._update();
        });

        this._watchConfig();

        const quickSettings = Main.panel.statusArea.quickSettings;
        if (quickSettings) {
            quickSettings.menu.addItem(this._toggle);
        } else {
            this._addId = GLib.idle_add(GLib.PRIORITY_DEFAULT, () => {
                this._addId = 0;
                if (!this._toggle)
                    return GLib.SOURCE_REMOVE;
                const menu = Main.panel.statusArea.quickSettings;
                if (menu)
                    menu.menu.addItem(this._toggle);
                return GLib.SOURCE_REMOVE;
            });
        }

        this._update();
        logMessage(`enabled mode=${this._mode} connected=${this._connected}`);
    }

    disable() {
        if (this._addId) {
            GLib.source_remove(this._addId);
            this._addId = 0;
        }
        if (this._reloadId) {
            GLib.source_remove(this._reloadId);
            this._reloadId = 0;
        }
        if (this._monitorsChangedId) {
            Main.layoutManager.disconnect(this._monitorsChangedId);
            this._monitorsChangedId = 0;
        }
        if (this._fileMonitor) {
            if (this._fileMonitorId) {
                this._fileMonitor.disconnect(this._fileMonitorId);
                this._fileMonitorId = 0;
            }
            this._fileMonitor.cancel();
            this._fileMonitor = null;
        }
        if (this._toggle) {
            if (this._menuOpenId) {
                this._toggle.menu.disconnect(this._menuOpenId);
                this._menuOpenId = 0;
            }
            this._toggle.destroy();
            this._toggle = null;
        }
        this._items?.clear();
        this._items = null;
    }

    _watchConfig() {
        try {
            const file = Gio.File.new_for_path(configPath());
            this._fileMonitor = file.monitor_file(Gio.FileMonitorFlags.NONE, null);
            this._fileMonitorId = this._fileMonitor.connect('changed', () => {
                if (this._reloadId)
                    GLib.source_remove(this._reloadId);
                this._reloadId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 80, () => {
                    this._reloadId = 0;
                    this._refresh();
                    return GLib.SOURCE_REMOVE;
                });
            });
        } catch (e) {
            logError(e, '[tb-dp-cast] failed to watch config file');
        }
    }

    _readMode() {
        try {
            const [ok, bytes] = GLib.file_get_contents(configPath());
            if (ok) {
                const parsed = JSON.parse(new TextDecoder().decode(bytes));
                const mode = String(parsed?.mode ?? '').trim().toLowerCase();
                if (MODE_MAP.has(mode))
                    return mode;
            }
        } catch (_e) {
            // Default to mirror if config does not exist yet.
        }
        return 'mirror';
    }

    _detectExternalConnected() {
        try {
            const dir = Gio.File.new_for_path('/sys/class/drm');
            const enumerator = dir.enumerate_children(
                'standard::name',
                Gio.FileQueryInfoFlags.NONE,
                null);
            let info;
            while ((info = enumerator.next_file(null)) !== null) {
                const name = info.get_name();
                if (!/^card\d+-(DP|HDMI-A)-/.test(name))
                    continue;
                const statusPath = `/sys/class/drm/${name}/status`;
                try {
                    const [ok, bytes] = GLib.file_get_contents(statusPath);
                    if (ok && new TextDecoder().decode(bytes).trim() === 'connected') {
                        enumerator.close(null);
                        return true;
                    }
                } catch (_e) {
                    // Ignore transient sysfs read error.
                }
            }
            enumerator.close(null);
        } catch (_e) {
            // Fall back to compositor monitor count.
        }
        return Main.layoutManager.monitors.length > 1;
    }

    _refresh() {
        if (!this._toggle)
            return;
        const mode = this._readMode();
        this._mode = mode;
        if (mode !== 'off')
            this._lastActiveMode = mode;
        this._connected = this._detectExternalConnected();
        this._update();
    }

    _applyMode(mode, closePanel) {
        if (!MODE_MAP.has(mode))
            return;
        this._mode = mode;
        if (mode !== 'off')
            this._lastActiveMode = mode;
        this._update();

        if (closePanel)
            Main.panel.closeQuickSettings();

        try {
            const proc = Gio.Subprocess.new(
                [CAST_CMD, mode],
                Gio.SubprocessFlags.STDERR_PIPE);
            proc.communicate_utf8_async(null, null, (p, res) => {
                try {
                    const [_ok, _stdout, stderr] = p.communicate_utf8_finish(res);
                    if (!p.get_successful())
                        logMessage(`tb-dp-cast ${mode} failed: ${(stderr || '').trim()}`);
                } catch (e) {
                    logError(e, `[tb-dp-cast] tb-dp-cast ${mode} error`);
                }
                if (this._toggle)
                    this._refresh();
            });
        } catch (e) {
            logError(e, `[tb-dp-cast] failed to spawn ${CAST_CMD} ${mode}`);
        }
    }

    _update() {
        if (!this._toggle)
            return;
        const meta = MODE_MAP.get(this._mode) ?? MODES[0];
        this._toggle.checked = this._connected && this._mode !== 'off';
        this._toggle.subtitle = this._connected ? meta.subtitle : meta.idleSubtitle;
        this._toggle.menu.setHeader(
            ICON_NAME,
            '投屏模式',
            this._connected ? '外接显示器已连接' : '未连接外接显示器');

        for (const [id, item] of this._items.entries()) {
            item.setOrnament(
                id === this._mode ? PopupMenu.Ornament.CHECK : PopupMenu.Ornament.NONE);
        }
    }
}
