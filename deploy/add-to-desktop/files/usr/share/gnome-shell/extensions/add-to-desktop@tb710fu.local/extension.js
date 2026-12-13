// TB710FU：应用图标菜单加「添加到桌面 / 从桌面移除」开关。
//
// 为什么不是拖拽：GNOME 51 的 shell DND（js/ui/dnd.js）是纯合成器内部
// 实现——没有 mime 载荷、没有 Gdk.ContentProvider、不会跨进程，落点只找
// shell 自己的 actor。拖拽永远到不了桌面（DING 是 Wayland 客户端，连
// X11 XDND 桥都不适用）；且总览全屏时桌面不可见。上游 GNOME / DING 均
// 无此功能（2026-11-19 实锤）。
//
// 桌面快捷方式的真实载体：把应用的 .desktop 拷进 ~/桌面，DING 自动渲染
// 成启动器（已验证：拷入即显示）。
//
// 做法：monkey-patch AppMenu.prototype.setApp/open，在菜单里懒创建一个
// PopupMenuItem，插在「固定到快速启动」之后：
//   - ~/桌面 没有同名 .desktop → 「添加到桌面」：拷贝 app_info 源文件
//   - 已有                     → 「从桌面移除」：删除
// 应用没有 .desktop 源文件（罕见）时该项隐藏。setApp 只在菜单首次创建时
// 调用，所以文案刷新挂在 open 上，保证每次弹出时状态正确。
//
// 影响范围：所有用 AppMenu 的地方——应用网格长按/右键、Dock 图标右键。
// disable() 恢复原方法；已打开的菜单关掉后自然还原。
import GLib from 'gi://GLib';
import Gio from 'gi://Gio';

import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as AppMenu from 'resource:///org/gnome/shell/ui/appMenu.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';

export default class AddToDesktopExtension extends Extension {
    enable() {
        this._zh = GLib.get_language_names().some(l => l.startsWith('zh'));
        this._addLabel = this._zh ? '添加到桌面' : 'Add to Desktop';
        this._removeLabel = this._zh ? '从桌面移除' : 'Remove from Desktop';

        const self = this;
        const origSetApp = AppMenu.AppMenu.prototype.setApp;
        const origOpen = AppMenu.AppMenu.prototype.open;

        AppMenu.AppMenu.prototype.setApp = function (app) {
            try {
                self._ensureItem(this);
                self._refreshItem(this, app);
            } catch (e) {
                logError(e, 'add-to-desktop');
            }
            return origSetApp.call(this, app);
        };

        // setApp 只在菜单首次创建时被调用；文案必须在每次弹出时刷新，
        // 否则通过另一个入口（网格 vs Dock）增删后这里的开关会过期。
        AppMenu.AppMenu.prototype.open = function (animate) {
            try {
                if (this._tbItem && this._app)
                    self._refreshItem(this, this._app);
            } catch (e) {
                logError(e, 'add-to-desktop');
            }
            return origOpen.call(this, animate);
        };

        this._origSetApp = origSetApp;
        this._origOpen = origOpen;
    }

    disable() {
        if (this._origSetApp)
            AppMenu.AppMenu.prototype.setApp = this._origSetApp;
        if (this._origOpen)
            AppMenu.AppMenu.prototype.open = this._origOpen;
        this._origSetApp = null;
        this._origOpen = null;
    }

    // 返回 [源 .desktop 路径, 目标 ~/桌面/<id>.desktop]，没有就 null
    _desktopPaths(app) {
        const appInfo = app?.app_info;
        const src = appInfo?.get_filename?.() ?? null;
        if (!src || !GLib.file_test(src, GLib.FileTest.EXISTS))
            return null;
        const deskDir =
            GLib.get_user_special_dir(GLib.UserDirectory.DIRECTORY_DESKTOP);
        if (!deskDir || appInfo.get_id() === null)
            return null;
        return [src, GLib.build_filenamev([deskDir, appInfo.get_id()])];
    }

    _ensureItem(menu) {
        if (menu._tbItem)
            return;

        const item = new PopupMenu.PopupMenuItem('');
        item.connect('activate', () => this._toggle(menu));

        // 插在「固定到快速启动」之后；找不到锚点就丢到「退出」前面。
        // addMenuItem 的 position 语义是“插到 items[position] 之前”。
        const items = menu._getMenuItems();
        let idx = items.indexOf(menu._toggleFavoriteItem);
        if (idx === -1)
            idx = items.indexOf(menu._detailsItem);
        if (idx === -1)
            idx = items.length - 2;
        menu.addMenuItem(item, idx + 1);

        menu._tbItem = item;
    }

    _refreshItem(menu, app) {
        const paths = this._desktopPaths(app);
        menu._tbItem.visible = paths !== null;
        if (!paths)
            return;
        const exists = GLib.file_test(paths[1], GLib.FileTest.EXISTS);
        menu._tbItem.label.text = exists ? this._removeLabel : this._addLabel;
    }

    _toggle(menu) {
        const paths = this._desktopPaths(menu._app);
        if (!paths)
            return;
        const [src, dst] = paths;

        try {
            if (GLib.file_test(dst, GLib.FileTest.EXISTS)) {
                GLib.unlink(dst);
            } else {
                Gio.File.new_for_path(src).copy(
                    Gio.File.new_for_path(dst),
                    Gio.FileCopyFlags.NONE, null, null);
                // DING 的 trustedDesktopFile 要求「可执行 + metadata::trusted」
                // 两者（fileItem.js:981），缺一个就显示成未信任文件：无应用
                // 图标、双击报「桌面文件权限无效」。系统 .desktop 源文件是
                // 644 无执行位，所以拷完必须补这两样。
                GLib.chmod(dst, 0o755);
                const info = new Gio.FileInfo();
                info.set_attribute_string('metadata::trusted', 'true');
                Gio.File.new_for_path(dst).set_attributes_from_info(
                    info, Gio.FileQueryInfoFlags.NONE, null);
            }
        } catch (e) {
            logError(e, 'add-to-desktop');
            return;
        }

        // 菜单实例是按图标常驻的，直接刷新文案
        this._refreshItem(menu, menu._app);
        // 从网格里操作时收起总览，让用户看到新图标
        Main.overview.hide();
    }
}
