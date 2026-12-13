// TB710FU 手电筒（GNOME Shell 快捷设置）
//
// 后端：org.tb710fu.Torch1（/usr/local/libexec/tb-torch-daemon）写
//       /sys/class/leds/tb710fu:flash:rear/brightness。这里只做 UI。
//
// 布局：
//   开关（QuickToggle）  —— quickSettings.menu.addItem()，进网格，和「自动旋转/刷新率」同一区
//   亮度条（QuickSlider）—— 屏幕亮度滑块正下方一整行，只有开关打开后才能拖
//
// 图标：自绘 torch-symbolic.svg / torch-on-symbolic.svg。
//       造型上刻意不用「亮度太阳/半圆」元素，避免和屏幕亮度条撞脸。
//
// API 约定（GNOME 51，已由多个开源扩展交叉验证）：
//   - QuickSlider 的滑块是公开成员 `this.slider`（不是 `_slider`），`.value` 0..1
//   - 拖动用 `this.slider.connectObject('notify::value'|'drag-end', ...)`
//   - QuickToggle 在 toggleMode 下由 shell 自己翻 checked → 监听 `notify::checked`
//   - 往网格里加按钮：`Main.panel.statusArea.quickSettings.menu.addItem(item)`
//   - 往网格里插到指定位置：`menu.insertItemBefore(item, sibling, columns)`

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import {
    QuickSlider,
    QuickToggle,
    SystemIndicator,
} from 'resource:///org/gnome/shell/ui/quickSettings.js';

const BUS_NAME = 'org.tb710fu.Torch1';
const OBJECT_PATH = '/org/tb710fu/Torch1';
const MAX_BRIGHTNESS = 255;
const ICON_OFF_FILE = 'torch-symbolic.svg';
const ICON_ON_FILE = 'torch-on-symbolic.svg';
const ICON_LEVEL_FILE = 'torch-level-symbolic.svg';

function loadSymbolicIcon(iconsDir, filename) {
    return Gio.icon_new_for_string(`${iconsDir}/${filename}`);
}

const TorchProxy = Gio.DBusProxy.makeProxyWrapper(`<node>
  <interface name="${BUS_NAME}">
    <method name="SetEnabled"><arg type="b" direction="in"/></method>
    <method name="GetState">
      <arg type="b" direction="out"/><arg type="u" direction="out"/>
    </method>
    <method name="SetBrightness"><arg type="u" direction="in"/></method>
    <method name="GetBrightness"><arg type="u" direction="out"/></method>
    <signal name="Changed"><arg type="b"/><arg type="u"/></signal>
  </interface>
</node>`);

// ---------------------------------------------------------------------------
// 开关
// ---------------------------------------------------------------------------
const TorchToggle = GObject.registerClass(
class TorchToggle extends QuickToggle {
    _init(iconsDir) {
        this._iconOff = loadSymbolicIcon(iconsDir, ICON_OFF_FILE);
        this._iconOn = loadSymbolicIcon(iconsDir, ICON_ON_FILE);
        super._init({
            title: '手电筒',
            gicon: this._iconOff,
            toggleMode: true,
        });
        this._alive = true;
        this._onToggled = null;

        // toggleMode 下 shell 自己翻转 checked，监听属性变化即可
        this.connectObject('notify::checked', () => {
            if (!this._alive) return;
            this.gicon = this.checked ? this._iconOn : this._iconOff;
            this._onToggled?.(this.checked);
        }, this);
    }

    connectToggled(cb) { this._onToggled = cb; }

    /** 外部同步（屏蔽回声，避免回写 D-Bus） */
    setState(enabled) {
        if (this.checked === enabled) {
            this.gicon = enabled ? this._iconOn : this._iconOff;
            return;
        }
        const cb = this._onToggled;
        this._onToggled = null;
        try {
            this.checked = enabled;
            this.gicon = enabled ? this._iconOn : this._iconOff;
        } finally {
            this._onToggled = cb;
        }
    }

    setAvailable(available) {
        this.reactive = available;
        this.opacity = available ? 255 : 128;
    }

    destroy() {
        this._alive = false;
        this._onToggled = null;
        super.destroy();
    }
});

// ---------------------------------------------------------------------------
// 亮度条
// ---------------------------------------------------------------------------
const TorchSlider = GObject.registerClass(
class TorchSlider extends QuickSlider {
    _init(iconsDir) {
        super._init({gicon: loadSymbolicIcon(iconsDir, ICON_LEVEL_FILE)});
        this._blockSliderChanged = false;
        this._alive = true;
        this._commit = null;
        this._lastBrightness = Math.round(MAX_BRIGHTNESS * 0.4);

        this.title = '手电筒亮度';
        this.slider.accessible_name = '手电筒亮度';

        // 松手提交；notify::value 兜底（键盘/无障碍调值不走 drag-end）
        this.slider.connectObject('drag-end', () => this._emitCommit(), this);
        this.slider.connectObject('notify::value', () => {
            if (this._blockSliderChanged || !this._alive) return;
            this._emitCommit();
        }, this);
    }

    connectCommit(cb) { this._commit = cb; }

    _emitCommit() {
        if (this._blockSliderChanged || !this._alive || !this._commit) return;
        this._commit(this.slider.value);
    }

    /** 未开灯时整条置灰不可拖 */
    setAdjustable(adjustable) {
        this.sensitive = adjustable;
        this.opacity = adjustable ? 255 : 110;
    }

    /** 外部同步亮度（不回调） */
    setBrightnessValue(brightness) {
        if (brightness > 0) this._lastBrightness = brightness;
        const v = (brightness > 0 ? brightness : this._lastBrightness) / MAX_BRIGHTNESS;
        this._blockSliderChanged = true;
        try {
            this.slider.value = Math.max(0, Math.min(1, v));
        } finally {
            this._blockSliderChanged = false;
        }
    }

    destroy() {
        this._alive = false;
        this._commit = null;
        // QuickSlider 自带 menu 挂在浮层上，不销毁会泄漏
        this.menu?.destroy();
        super.destroy();
    }
});

// ---------------------------------------------------------------------------
// 扩展
// ---------------------------------------------------------------------------
export default class TorchExtension extends Extension {
    enable() {
        const iconsDir = `${this.path}/icons`;

        this._alive = true;
        this._proxy = null;
        this._toggle = null;
        this._slider = null;

        this._toggle = new TorchToggle(iconsDir);
        this._toggle.connectToggled(checked => {
            if (!this._alive || !this._proxy?.g_name_owner) return;
            this._proxy.SetEnabledRemote(checked, (_r, error) => {
                if (!this._alive) return;
                if (error) console.warn(`tb-torch: SetEnabled failed: ${error.message}`);
                this._sync();
            });
        });

        this._slider = new TorchSlider(iconsDir);
        this._slider.connectCommit(value => {
            if (!this._alive || !this._proxy?.g_name_owner) return;
            const brightness = Math.max(1, Math.round(value * MAX_BRIGHTNESS));
            this._proxy.SetBrightnessRemote(brightness, (_r, error) => {
                if (!this._alive) return;
                if (error) console.warn(`tb-torch: SetBrightness failed: ${error.message}`);
            });
        });

        this._applyEnabled(false);
        this._addWhenReady();
        this._connectBus();
    }

    _addWhenReady() {
        const qs = Main.panel.statusArea.quickSettings;
        if (!qs?._brightness) {
            this._retryId = GLib.timeout_add(GLib.PRIORITY_DEFAULT, 200, () => {
                this._retryId = 0;
                if (this._alive) this._addWhenReady();
                return GLib.SOURCE_REMOVE;
            });
            return;
        }

        // 开关：进网格，和「自动旋转 / 刷新率」同一区
        if (!this._toggleAdded) {
            try {
                qs.menu.addItem(this._toggle);
                this._toggleAdded = true;
            } catch (e) {
                console.warn(`tb-torch: addItem failed: ${e}`);
            }
        }

        // 亮度条：屏幕亮度滑块正下方一整行
        if (!this._sliderAdded) {
            try {
                const indicator = new SystemIndicator();
                indicator.quickSettingsItems.push(this._slider);
                qs._indicators.add_child(indicator);
                this._sliderIndicator = indicator;

                const brightnessItem = qs._brightness.quickSettingsItems.at(-1);
                const sibling = brightnessItem?.get_next_sibling() ?? null;
                const columns = qs.menu._grid.layout_manager.nColumns ?? 2;
                qs.menu.insertItemBefore(this._slider, sibling, columns);
                this._sliderAdded = true;
            } catch (e) {
                console.warn(`tb-torch: slider placement failed: ${e}`);
            }
        }
    }

    _connectBus() {
        this._proxy = new TorchProxy(Gio.DBus.system, BUS_NAME, OBJECT_PATH,
            (proxy, error) => {
                if (!this._alive) return;
                if (error) {
                    console.warn(`tb-torch: ${error.message}`);
                    this._toggle?.setAvailable(false);
                    return;
                }
                this._proxy = proxy;
                proxy.connectSignal('Changed', (_p, _sender, [enabled, brightness]) => {
                    if (this._alive) this._applyState(enabled, brightness);
                });
                proxy.connect('notify::g-name-owner', () => this._sync());
                this._sync();
            }, null);
    }

    _applyEnabled(enabled) {
        this._enabled = enabled;
        this._toggle?.setState(enabled);
        this._slider?.setAdjustable(enabled);
    }

    _applyState(enabled, brightness) {
        this._applyEnabled(enabled);
        if (enabled && brightness > 0) this._slider?.setBrightnessValue(brightness);
        else if (!enabled) this._slider?.setBrightnessValue(0);
    }

    _sync() {
        if (!this._alive) return;
        if (!this._proxy?.g_name_owner) {
            this._toggle?.setAvailable(false);
            this._applyEnabled(false);
            return;
        }
        this._toggle?.setAvailable(true);
        this._proxy.GetStateRemote((result, error) => {
            if (!this._alive || error) return;
            this._applyState(result[0], result[1]);
        });
    }

    disable() {
        this._alive = false;
        if (this._retryId) {
            GLib.source_remove(this._retryId);
            this._retryId = 0;
        }
        this._toggle?.destroy();
        this._sliderIndicator?.destroy();
        this._slider?.destroy();
        this._toggle = this._slider = this._sliderIndicator = this._proxy = null;
        this._toggleAdded = this._sliderAdded = false;
    }
}
