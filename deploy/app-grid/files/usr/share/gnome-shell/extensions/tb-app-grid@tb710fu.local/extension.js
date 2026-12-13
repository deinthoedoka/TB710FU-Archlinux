// TB710FU：缩小 GNOME 应用列表（应用网格）的图标。
//
// 尺寸从哪来：应用网格是 js/ui/appDisplay.js 里的 AppGrid（继承
// IconGrid），布局管理器 IconGridLayout 在 _findBestIconSize() 里从
// IconSize 枚举（96/64/48/32/24/16）中挑一个“放得下”的最大值。
// 本机屏幕 3200x2000 @2x = 1600x1000 逻辑像素，网格按 6x4 排，
// 挑中的是 LARGE=96，所以应用列表看着偏大。
//
// 布局管理器有 fixed-icon-size 属性：一旦不是 -1 就直接返回它，
// 跳过自动选择。设成 72 就能把图标缩到原来的 3/4。
//
// 尺寸存在 /etc/tb-app-grid-size（一行整数），默认 72。每次概览
// 显示 / 应用网格变为可见时都会重读，所以改完文件重新打开应用
// 列表即可生效，不用注销。
//
// 为什么是扩展：GNOME 51 在 Arch 上的 shell JS 全部编进 libshell 的
// gresource 段，改文件要重打二进制；扩展可以在运行时设这个属性，
// 而且 disable() 会恢复 -1，完全可逆。
import GLib from 'gi://GLib';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';

const CONFIG_PATH = '/etc/tb-app-grid-size';
const DEFAULT_SIZE = 72;
const MIN_SIZE = 16;
const MAX_SIZE = 96;

function readConfiguredSize() {
    try {
        const [ok, contents] = GLib.file_get_contents(CONFIG_PATH);
        if (ok) {
            const text = new TextDecoder('utf-8').decode(contents).trim();
            const size = Number.parseInt(text, 10);
            if (Number.isInteger(size) && size >= MIN_SIZE && size <= MAX_SIZE)
                return size;
        }
    } catch (e) {
        // 配置读不到就用默认值，不打断 shell
    }

    return DEFAULT_SIZE;
}

export default class TbAppGridIconSizeExtension extends Extension {
    enable() {
        this._appDisplay = null;
        this._layout = null;
        this._visibilityId = 0;

        this._showingId = Main.overview.connect('showing', () => this._apply());

        this._apply();
    }

    disable() {
        if (this._showingId) {
            Main.overview.disconnect(this._showingId);
            this._showingId = 0;
        }
        this._disconnectVisibility();

        if (this._layout) {
            try {
                this._layout.fixedIconSize = -1;
                this._layout._pageWidth = -1;
                this._layout._pageHeight = -1;
                this._appDisplay?._grid?.queue_relayout();
            } catch (e) {
                console.error(`[tb-app-grid] 恢复默认尺寸失败: ${e.message}`);
            }
        }

        this._layout = null;
        this._appDisplay = null;
    }

    // 概览 actor 在 shell 启动时创建，但扩展不假设顺序：每次 apply
    // 都重新取，取不到就下次再说。
    _resolveAppDisplay() {
        const appDisplay = Main.overview?._overview?.controls?.appDisplay ?? null;

        if (appDisplay !== this._appDisplay) {
            this._disconnectVisibility();
            this._appDisplay = appDisplay;

            if (appDisplay) {
                // 在概览里切到“应用列表”这一页时也会重读配置，
                // 这样改 /etc/tb-app-grid-size 后不用重新进概览。
                this._visibilityId = appDisplay.connect('notify::visible', () => {
                    if (appDisplay.visible)
                        this._apply();
                });
            }
        }

        return this._appDisplay;
    }

    _disconnectVisibility() {
        if (this._visibilityId && this._appDisplay) {
            try {
                this._appDisplay.disconnect(this._visibilityId);
            } catch (e) {
                // 对象已经销毁时 disconnect 会抛，忽略
            }
        }
        this._visibilityId = 0;
    }

    _apply() {
        const appDisplay = this._resolveAppDisplay();
        const layout = appDisplay?._grid?.layout_manager;
        if (!layout)
            return;

        this._layout = layout;

        const size = readConfiguredSize();
        if (layout.fixedIconSize === size)
            return;

        layout.fixedIconSize = size;
        console.log(`[tb-app-grid] 应用列表图标尺寸 = ${size}（默认 96）`);

        // IconGridLayout.adaptToSize() 在页面尺寸没变时会直接 return，
        // 清掉缓存的页面尺寸才能逼它重新跑 _findBestIconSize()。
        layout._pageWidth = -1;
        layout._pageHeight = -1;
        appDisplay._grid.queue_relayout();
    }
}
