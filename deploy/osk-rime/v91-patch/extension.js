/* SPDX-License-Identifier: GPL-2.0-or-later */

import Clutter from 'gi://Clutter';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';
import St from 'gi://St';

import * as IBusManager from 'resource:///org/gnome/shell/misc/ibusManager.js';
import * as Keyboard from 'resource:///org/gnome/shell/ui/keyboard.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {getInputSourceManager} from 'resource:///org/gnome/shell/ui/status/keyboard.js';
import {Extension, InjectionManager} from 'resource:///org/gnome/shell/extensions/extension.js';

import {CandidateBar} from './candidateBar.js';

const AUTO_CAPITALIZATION_HINTS = Clutter.InputContentHintFlags.AUTO_CAPITALIZATION |
    Clutter.InputContentHintFlags.TITLECASE;

// GNOME Shell event emitters and GObjects both return disconnectable IDs.
function listen(group, object, signal, callback) {
    group.push([object, object.connect(signal, callback)]);
}

function disconnectAll(group) {
    for (const [object, id] of group.splice(0)) {
        if (!(object instanceof GObject.Object) || GObject.signal_handler_is_connected(object, id))
            object.disconnect(id);
    }
}

export default class IbusOskOptimization extends Extension {
    enable() {
        this._keyboards = new Map();
        this._panelSignals = [];
        this._signals = [];
        this._refreshId = 0;
        this._clearComposition();

        this._injections = new InjectionManager();
        const extension = this;
        this._injections.overrideMethod(Keyboard.Keyboard.prototype, '_updateLevelFromHints', original => {
            return function (userInputHappened) {
                const hints = this._contentHints;
                // Suppress automatic Shift locally. Keep the other hints and
                // the stock handling of one-shot Shift and Caps Lock.
                this._contentHints = hints & ~AUTO_CAPITALIZATION_HINTS;
                try {
                    return original.call(this, userInputHappened);
                } finally {
                    this._contentHints = hints;
                }
            };
        });
        // Runs synchronously during keyboard construction, before its first
        // allocation. Covers a11y-created and touch-created keyboard actors.
        this._injections.overrideMethod(Keyboard.Keyboard.prototype, '_relayout', original => {
            return function (...args) {
                extension._attachKeyboard(this);
                // The stock method queries its own preferred height while its
                // previous explicit height is still set. That masks enlarged
                // text, allowing children to overflow.
                this.set_height(-1);
                const [minimum] = this.get_preferred_height(-1);
                const result = original.apply(this, args);
                const monitor = Main.layoutManager.keyboardMonitor;
                if (monitor) {
                    // CandidateBar reports its strip height through
                    // vfunc_get_preferred_height, so `minimum` (captured above
                    // with the explicit height cleared) already includes it and
                    // the key grid gets the remainder. Do not add it again.
                    this.height = Math.min(monitor.height, Math.max(this.height, minimum));
                }
                return result;
            };
        });

        const theme = St.ThemeContext.get_for_stage(global.stage);
        listen(this._signals, theme, 'changed', () => this._queueRefresh());
        this._ibus = IBusManager.getIBusManager();
        this._inputSources = getInputSourceManager();
        for (const signal of ['current-source-changed', 'sources-changed'])
            listen(this._signals, this._inputSources, signal, () => this._renderInputMode());
        listen(this._signals, this._ibus, 'ready', () => this._bindPanel());
        listen(this._signals, this._ibus._ibus, 'global-engine-changed', () => {
            this._clearComposition();
            this._renderInputMode();
        });
        this._bindPanel();

        const keyboard = Main.keyboard.keyboardActor;
        if (keyboard) {
            this._attachKeyboard(keyboard);
            keyboard._relayout();
        }
    }

    disable() {
        this._injections.clear();
        disconnectAll(this._panelSignals);
        disconnectAll(this._signals);
        for (const [keyboard, bar] of this._keyboards) {
            bar.detach();
            keyboard._relayout();
        }
        this._keyboards.clear();
        if (this._refreshId)
            GLib.source_remove(this._refreshId);
        this._refreshId = 0;
        this._inputSources = null;
        this._panel = null;
        this._ibus = null;
    }

    _attachKeyboard(keyboard) {
        if (this._keyboards.has(keyboard) || !keyboard._suggestions)
            return;

        // Cancel any capitalization request made before the extension loaded.
        if (keyboard._surroundingTextId) {
            Main.inputMethod.disconnect(keyboard._surroundingTextId);
            keyboard._surroundingTextId = 0;
        }
        const hints = keyboard._contentHints;
        if ((hints & AUTO_CAPITALIZATION_HINTS) &&
            !(hints & Clutter.InputContentHintFlags.UPPERCASE) &&
            keyboard._currentPage === keyboard._layers.shift)
            keyboard._updateLevelFromHints(true);

        const bar = new CandidateBar(keyboard, direction => this._changePage(direction),
            () => this._getInputMode()?.activate?.(), () => this._queueRefresh());
        this._keyboards.set(keyboard, bar);
        keyboard._aspectContainer.connectObject('notify::height', keys => {
            // Key font metrics can settle after the theme-change idle.
            const monitor = Main.layoutManager.keyboardMonitor;
            if (monitor && keyboard.height < monitor.height &&
                keys.y + keys.height > keyboard.height)
                this._queueRefresh();
        }, bar);
        keyboard.connectObject('destroy', () => {
            // GNOME only disconnects this in _animateHide; a11y can destroy an
            // open keyboard directly and otherwise leave a stale callback.
            keyboard._clearKeyboardRestTimer();
            if (keyboard._keyboardHeightNotifyId) {
                Main.layoutManager.keyboardBox.disconnect(keyboard._keyboardHeightNotifyId);
                keyboard._keyboardHeightNotifyId = 0;
            }
            this._keyboards.delete(keyboard);
        }, bar);
        this._renderComposition();
        bar.setMode(this._getInputMode());
        bar.measure();
    }

    _queueRefresh() {
        if (this._refreshId)
            return;
        this._refreshId = GLib.idle_add(GLib.PRIORITY_HIGH_IDLE, () => {
            this._refreshId = 0;
            for (const [keyboard, bar] of this._keyboards) {
                bar.measure();
                keyboard._relayout();
            }
            return GLib.SOURCE_REMOVE;
        });
    }

    _bindPanel() {
        const panel = this._ibus._panelService;
        if (this._panel === panel)
            return;
        disconnectAll(this._panelSignals);
        this._panel = panel;
        this._clearComposition();
        this._renderInputMode();
        if (!panel)
            return;

        const connect = (signal, callback) => {
            listen(this._panelSignals, panel, signal, callback);
        };
        for (const kind of ['preedit', 'auxiliary']) {
            connect(`update-${kind}-text`, (_panel, text, ...args) => {
                this._composition[kind] = text.get_text();
                this._composition[`${kind}Visible`] = args.at(-1);
                this._renderComposition();
            });
            connect(`show-${kind}-text`, () => {
                this._composition[`${kind}Visible`] = true;
                this._renderComposition();
            });
            connect(`hide-${kind}-text`, () => {
                this._composition[`${kind}Visible`] = false;
                this._composition[kind] = '';
                this._renderComposition();
            });
        }
        connect('update-lookup-table', (_panel, table, visible) => {
            this._composition.candidateCount = table.get_number_of_candidates();
            this._composition.tableVisible = visible;
            this._renderComposition();
        });
        connect('show-lookup-table', () => {
            this._composition.tableVisible = true;
            this._renderComposition();
        });
        connect('hide-lookup-table', () => {
            this._composition.tableVisible = false;
            this._renderComposition();
        });
        connect('focus-out', () => this._clearComposition());
        connect('destroy', () => {
            disconnectAll(this._panelSignals);
            this._panel = null;
            this._clearComposition();
            this._renderInputMode();
        });

        // Shell may temporarily rebase this extension when another extension
        // is toggled. Recover the active composition from its cached popup so
        // the user does not need another keystroke to see their Pinyin again.
        const popup = this._ibus._candidatePopup;
        const row = Main.keyboard.keyboardActor?._suggestions;
        if (row?.get_n_children() > 0 && popup?._candidateArea) {
            this._composition = {
                auxiliary: popup._auxText.text,
                auxiliaryVisible: popup._auxText.visible,
                preedit: popup._preeditText.text,
                preeditVisible: popup._preeditText.visible,
                candidateCount: row.get_n_children(),
                tableVisible: popup._candidateArea.visible,
            };
            this._renderComposition();
        }
    }

    _clearComposition() {
        this._composition = {preedit: '', auxiliary: '', preeditVisible: false,
            auxiliaryVisible: false, candidateCount: 0, tableVisible: false};
        this._renderComposition();
    }

    get _hasCandidates() {
        return this._composition.tableVisible && this._composition.candidateCount > 0;
    }

    _changePage(direction) {
        if (!this._hasCandidates || !this._panel)
            return;
        // Let the engine handle page boundaries. Some engines (including Rime)
        // publish only the current page, so table length cannot reveal the end.
        if (direction < 0)
            this._panel.page_up();
        else
            this._panel.page_down();
    }

    _getInputMode() {
        const {currentSource, inputSources} = this._inputSources;
        if (currentSource?.type === 'xkb' && currentSource.id === 'us') {
            const rime = Object.values(inputSources).find(source =>
                source.type === 'ibus' && source.id === 'rime');
            if (rime) {
                return {label: '英', name: '当前为英语键盘，切换到中州韵',
                    activate: () => rime.activate(true)};
            }
        }
        if (currentSource?.type !== 'ibus' || currentSource.id !== 'rime')
            return null;

        if (this._panel && this._ibus._currentEngineName === 'rime') {
            const props = currentSource.properties;
            for (let i = 0, prop; (prop = props?.get(i)); i++) {
                if (prop.get_key() !== 'InputMode' || !prop.get_sensitive())
                    continue;

                // Rime uses the same property state in both modes. Its icon
                // identifies ASCII, Chinese and maintenance independently of schema names.
                const icon = prop.get_icon() ?? '';
                const ascii = icon.endsWith('/abc.png');
                if (ascii || icon.endsWith('/zh.png')) {
                    return {label: ascii ? '英' : '中',
                        name: ascii ? '当前为英文，切换到中文' : '当前为中文，切换到英文',
                        activate: () => this._ibus.activateProperty('InputMode', prop.get_state())};
                }
            }
        }
        return {label: '中/英', name: '等待中州韵输入法'};
    }

    _renderInputMode() {
        if (!this._keyboards.size)
            return;
        const mode = this._getInputMode();
        for (const bar of this._keyboards.values())
            bar.setMode(mode);
    }

    _renderComposition() {
        const state = this._composition;
        // Rime's preview mode sends Hanzi inline and Pinyin as auxiliary text.
        // Do not mistake mode hints ("中文", "Abc") for composition.
        let text = '';
        const hasCandidates = this._hasCandidates;
        if (hasCandidates) {
            if (state.auxiliaryVisible && state.auxiliary)
                text = state.auxiliary;
            else if (state.preeditVisible)
                text = state.preedit;
        }
        for (const bar of this._keyboards.values())
            bar.setComposition(text, hasCandidates);
    }
}
