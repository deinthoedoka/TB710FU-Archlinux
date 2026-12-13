// TB710FU：把音量 OSD 从“屏幕底部横向”改成“屏幕右侧竖向”。
//
// 为什么是扩展而不是改文件：GNOME 51 在 Arch 上已不再安装 /usr/share/
// gnome-shell/js/*.js，全部 JS 都被编进 libshell-51.so 的 gresource 段
// （.gresource.shell_js_resources，未压缩，strings 能直接看到源码）。
// 改系统文件要重打包二进制，风险太大；扩展可以在运行时替换
// Main.osdWindowManager.showAll，完全可逆。
//
// 音量键的 OSD 唯一来源是 js/ui/status/volume.js 里的
//     Main.osdWindowManager.showAll(gicon, null, level, maxLevel)
// gicon 是 Gio.ThemedIcon，名字在 audio-volume-*-symbolic 里。
// 所以我们只拦截这一类图标；亮度/切换器等其他 OSD 原样交回原来的实现。
//
// 布局：右侧、垂直居中、胶囊背景；上面音量图标，下面竖向进度条，
// 进度从下往上长，超过 100%（放大音量）的部分画成主题里 OSD 用的红色。
import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import St from 'gi://St';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const HIDE_TIMEOUT = 1500;
const FADE_TIME = 100;
const LEVEL_ANIMATION_TIME = 100;
const EDGE_MARGIN = 24; // 逻辑像素，离屏幕右边缘的距离

function isVolumeIcon(icon) {
    if (!icon)
        return false;

    let names = [];
    try {
        // Gio.ThemedIcon.get_names() 返回 null 结尾的 strv；部分 gjs 版本
        // 只暴露 names 属性，两个都试试。
        names = icon.get_names?.() ?? icon.names ?? [];
    } catch (_e) {
        return false;
    }

    return names.some(n => n?.startsWith('audio-volume'));
}

// 竖向进度条。BarLevel（js/ui/barLevel.js）只会横着画，而且它的
// vfunc_repaint 在注册时就固定进 GObject vtable，运行期改不了；所以这里
// 自己注册一个 St.DrawingArea 子类，属性名保持 value/maximum-value，
// 这样 ease_property('value', ...) 的动画照样能用。
const VerticalBar = GObject.registerClass({
    Properties: {
        'value': GObject.ParamSpec.double(
            'value', 'value', 'value',
            GObject.ParamFlags.READWRITE, 0, 2, 0),
        'maximum-value': GObject.ParamSpec.double(
            'maximum-value', 'maximum-value', 'maximum-value',
            GObject.ParamFlags.READWRITE, 1, 2, 1),
        'overdrive-start': GObject.ParamSpec.double(
            'overdrive-start', 'overdrive-start', 'overdrive-start',
            GObject.ParamFlags.READWRITE, 0, 2, 1),
    },
}, class VerticalBar extends St.DrawingArea {
    _init(params = {}) {
        this._value = 0;
        this._maxValue = 1;
        this._overdriveStart = 1;

        super._init({
            style_class: 'tb-volume-bar',
            ...params,
        });
    }

    get value() {
        return this._value;
    }

    set value(value) {
        value = Math.max(Math.min(value, this._maxValue), 0);
        if (this._value === value)
            return;

        this._value = value;
        this.notify('value');
        this.queue_repaint();
    }

    get maximumValue() {
        return this._maxValue;
    }

    set maximumValue(value) {
        value = Math.max(value, 1);
        if (this._maxValue === value)
            return;

        this._maxValue = value;
        this._overdriveStart = Math.min(this._overdriveStart, this._maxValue);
        if (this._value > this._maxValue)
            this._value = this._maxValue;

        this.notify('maximum-value');
        this.queue_repaint();
    }

    get overdriveStart() {
        return this._overdriveStart;
    }

    set overdriveStart(value) {
        value = Math.max(Math.min(value, this._maxValue), 0);
        if (this._overdriveStart === value)
            return;

        this._overdriveStart = value;
        this.notify('overdrive-start');
        this.queue_repaint();
    }

    vfunc_repaint() {
        const cr = this.get_context();
        const [width, height] = this.get_surface_size();
        const themeNode = this.get_theme_node();

        const thickness = themeNode.get_length('-tb-volume-thickness');
        const background = themeNode.get_color('-tb-volume-background-color');
        const active = themeNode.get_color('-tb-volume-active-color');
        const overdrive = themeNode.get_color('-tb-volume-overdrive-color');

        const radius = thickness / 2;
        const left = (width - thickness) / 2;

        const capsule = () => {
            cr.newSubPath();
            cr.arc(left + radius, radius,
                radius, Math.PI, 1.5 * Math.PI);
            cr.arc(left + thickness - radius, radius,
                radius, 1.5 * Math.PI, 2 * Math.PI);
            cr.arc(left + thickness - radius, height - radius,
                radius, 0, 0.5 * Math.PI);
            cr.arc(left + radius, height - radius,
                radius, 0.5 * Math.PI, Math.PI);
            cr.closePath();
        };

        // 底槽
        capsule();
        cr.setSourceColor(background);
        cr.fill();

        if (this._value > 0 && this._maxValue > 0) {
            capsule();
            cr.clip();

            const fillTop = height * (1 - Math.min(this._value / this._maxValue, 1));
            const odTop = height * (1 - Math.min(this._overdriveStart / this._maxValue, 1));

            // 超过 100% 的那一段（fillTop..odTop）用红色
            if (odTop > fillTop) {
                cr.rectangle(left, fillTop, thickness, odTop - fillTop);
                cr.setSourceColor(overdrive);
                cr.fill();
            }

            // 正常音量段
            const whiteTop = Math.max(fillTop, odTop);
            if (height > whiteTop) {
                cr.rectangle(left, whiteTop, thickness, height - whiteTop);
                cr.setSourceColor(active);
                cr.fill();
            }

            // 100% 分界线，和 GNOME 横向条上的分隔一致
            if (this._value > this._overdriveStart && odTop > fillTop) {
                cr.rectangle(left, odTop - 1, thickness, 2);
                cr.setSourceColor(background);
                cr.fill();
            }
        }

        cr.$dispose();
    }
});

class VerticalVolumeOsd {
    constructor() {
        this._hideTimeoutId = 0;

        this._box = new St.BoxLayout({
            // GNOME 51 的 St.BoxLayout 没有 vertical 属性了，用 orientation
            // （系统自带的 osdWindow.js 也是这么写的）。
            orientation: Clutter.Orientation.VERTICAL,
            style_class: 'tb-volume-osd',
        });
        this._box.hide();

        this._icon = new St.Icon({style_class: 'tb-volume-icon'});
        this._box.add_child(this._icon);

        this._bar = new VerticalBar();
        this._box.add_child(this._bar);

        Main.uiGroup.add_child(this._box);
    }

    show(icon, level, maxLevel) {
        this._icon.gicon = icon;

        const max = Number.isFinite(maxLevel) && maxLevel > 0 ? maxLevel : 1;
        this._bar.maximumValue = max;
        this._bar.overdriveStart = 1;

        if (level == null) {
            this._bar.hide();
        } else {
            this._bar.show();
            const target = Math.min(level, max);
            if (this._box.visible) {
                this._bar.ease_property('value', target, {
                    mode: Clutter.AnimationMode.EASE_OUT_QUAD,
                    duration: LEVEL_ANIMATION_TIME,
                });
            } else {
                this._bar.value = target;
            }
        }

        this._box.remove_all_transitions();
        if (!this._box.visible) {
            this._box.opacity = 0;
            this._box.show();
        }
        Main.uiGroup.set_child_above_sibling(this._box, null);
        this._box.ease({
            opacity: 255,
            duration: FADE_TIME,
            mode: Clutter.AnimationMode.EASE_OUT_QUAD,
        });

        this._reposition();

        if (this._hideTimeoutId)
            GLib.source_remove(this._hideTimeoutId);
        this._hideTimeoutId = GLib.timeout_add_once(
            GLib.PRIORITY_DEFAULT, HIDE_TIMEOUT, () => {
                this._hideTimeoutId = 0;
                this._hide();
            });
        GLib.Source.set_name_by_id(this._hideTimeoutId, '[tb-volume-osd] hide');
    }

    _reposition() {
        const monitor = Main.layoutManager.primaryMonitor;
        if (!monitor)
            return;

        const scale = St.ThemeContext.get_for_stage(global.stage).scale_factor;
        // 用 get_preferred_width/height(-1)（返回 [min, natural]），比
        // get_preferred_size() 的四元组在不同 GNOME 版本里更稳。
        const [, width] = this._box.get_preferred_width(-1);
        const [, height] = this._box.get_preferred_height(-1);

        if (width <= 0 || height <= 0)
            return;

        const margin = Math.round(EDGE_MARGIN * scale);
        const x = monitor.x + monitor.width - width - margin;
        const y = monitor.y + Math.round((monitor.height - height) / 2);
        this._box.set_position(x, y);

        // 第一次显示时记一行几何，方便部署后从 journal 核对位置/尺寸。
        if (!this._loggedGeometry) {
            this._loggedGeometry = true;
            console.log(`[tb-volume-osd] monitor=${monitor.width}x${monitor.height} ` +
                `osd=${Math.round(width)}x${Math.round(height)} at ${Math.round(x)},${Math.round(y)}`);
        }
    }

    _hide() {
        this._box.ease({
            opacity: 0,
            duration: FADE_TIME,
            mode: Clutter.AnimationMode.EASE_OUT_QUAD,
            onComplete: () => this._box.hide(),
        });
    }

    destroy() {
        if (this._hideTimeoutId) {
            GLib.source_remove(this._hideTimeoutId);
            this._hideTimeoutId = 0;
        }
        this._box.destroy();
        this._box = null;
    }
}

export default class TbVolumeOsdExtension extends Extension {
    enable() {
        this._manager = Main.osdWindowManager;
        this._osd = new VerticalVolumeOsd();

        this._originalShowAll = this._manager.showAll;
        const manager = this._manager;
        const osd = this._osd;
        this._patchedShowAll = (icon, label, level, maxLevel) => {
            if (isVolumeIcon(icon)) {
                osd.show(icon, level, maxLevel);
                // 如果同时还挂着一个系统自带的横向 OSD，让它退场。
                for (const w of manager._osdWindows ?? [])
                    w?.cancel();
                return;
            }

            return this._originalShowAll.call(manager, icon, label, level, maxLevel);
        };
        this._manager.showAll = this._patchedShowAll;

        console.debug('[tb-volume-osd] enabled');
    }

    disable() {
        if (this._manager && this._patchedShowAll &&
            this._manager.showAll === this._patchedShowAll)
            this._manager.showAll = this._originalShowAll;

        this._osd?.destroy();

        this._manager = null;
        this._osd = null;
        this._originalShowAll = null;
        this._patchedShowAll = null;
    }
}
