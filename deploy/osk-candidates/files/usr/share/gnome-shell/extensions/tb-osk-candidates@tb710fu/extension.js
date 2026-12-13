/* TB710FU OSK Non-Squeezing Candidate Bar
 *
 * In GNOME Shell 51.1, Keyboard (St.BoxLayout, vertical) fixes its own total
 * height in `_relayout()` (monitor.height / 3 landscape, / 4 portrait) and
 * places both `_suggestions` (.word-suggestions) and `_aspectContainer`
 * (keys, y_expand: true) inside that fixed height.
 *
 * When IME candidates appear, `.word-suggestions` grows taller than its empty
 * min-height, squeezing `_aspectContainer` vertically AND horizontally (due to
 * aspect-ratio locking), shrinking and shifting the keys under the user's
 * fingers.
 *
 * Fix (zero-guesswork, pixel-locked key area):
 *   1. Lock `_aspectContainer` to the exact stock key-area height
 *      (`stockTotalHeight - stockEmptySuggestionsHeight`) with `y_expand = false`.
 *   2. Set `kb.height = -1` so the Keyboard St.BoxLayout sizes naturally to
 *      `(visible suggestions height) + (locked key-area height)`.
 *   3. Hide `_suggestions` when there are no visible candidates; show it when
 *      candidates exist. Keep `kb.translation_y = -kb.height` synced whenever
 *      height changes while visible.
 *
 * Result:
 *   - Initial keyboard size matches stock key size (never oversized).
 *   - When Chinese candidates appear/disappear, the candidate bar expands
 *     purely upward above the keyboard while the key area never moves or
 *     resizes by even a single pixel.
 */

import GLib from 'gi://GLib';
import St from 'gi://St';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';

// Stock GNOME Shell theme: .word-suggestions { min-height: 17pt (~22.7px); padding: 12px; }
const STOCK_EMPTY_SUGGESTIONS_LOGICAL_PX = 47;

function hasVisibleSuggestions(suggestions) {
    if (!suggestions)
        return false;
    for (const child of suggestions.get_children()) {
        if (child.visible)
            return true;
    }
    return false;
}

export default class OskCandidatesExtension extends Extension {
    enable() {
        this._patched = null;
        this._updateQueued = false;
        this._relayoutIdleId = 0;

        this._visibilityId = Main.keyboard.connect('visibility-changed',
            () => this._sync());
        this._monitorsId = Main.layoutManager.connect('monitors-changed',
            () => this._onMonitorsChanged());

        this._sync();
    }

    disable() {
        this._updateQueued = false;
        if (this._relayoutIdleId) {
            GLib.source_remove(this._relayoutIdleId);
            this._relayoutIdleId = 0;
        }

        if (this._visibilityId) {
            Main.keyboard.disconnect(this._visibilityId);
            this._visibilityId = 0;
        }
        if (this._monitorsId) {
            Main.layoutManager.disconnect(this._monitorsId);
            this._monitorsId = 0;
        }

        const kb = this._patched?.kb ?? null;
        this._unpatch();

        if (kb && this._isAlive(kb)) {
            try {
                if (kb._aspectContainer && this._isAlive(kb._aspectContainer)) {
                    kb._aspectContainer.y_expand = true;
                    kb._aspectContainer.height = -1;
                }
                if (kb._suggestions && this._isAlive(kb._suggestions))
                    kb._suggestions.visible = true;
                if (typeof kb._relayout === 'function')
                    kb._relayout();
                if (kb._keyboardVisible)
                    kb.translation_y = -kb.height;
            } catch (e) {
                console.debug(`tb-osk-candidates: restore failed: ${e}`);
            }
        }
    }

    _isAlive(actor) {
        if (!actor)
            return false;
        try {
            return typeof actor.is_destroyed === 'function' ? !actor.is_destroyed() : true;
        } catch {
            return false;
        }
    }

    _onMonitorsChanged() {
        this._sync();
        if (this._relayoutIdleId) {
            GLib.source_remove(this._relayoutIdleId);
            this._relayoutIdleId = 0;
        }
        // Keyboard's own monitors-changed handler is bound to the original
        // _relayout function reference, so re-apply on idle to win regardless
        // of signal connection order.
        this._relayoutIdleId = GLib.idle_add(GLib.PRIORITY_DEFAULT_IDLE, () => {
            this._relayoutIdleId = 0;
            this._sync();
            return GLib.SOURCE_REMOVE;
        });
    }

    _sync() {
        const kb = Main.keyboard?.keyboardActor ?? null;
        if (!kb || !this._isAlive(kb)) {
            this._unpatch();
            return;
        }

        this._patch(kb);
        this._applyLayout(kb);
    }

    _patch(kb) {
        if (this._patched && this._patched.kb === kb)
            return;

        this._unpatch();

        const origRelayout = kb._relayout;
        const origAddSuggestion = kb.addSuggestion;
        const origResetSuggestions = kb.resetSuggestions;
        const origSetSuggestionsVisible = kb.setSuggestionsVisible;

        if (typeof origRelayout !== 'function')
            return;

        const destroyId = kb.connect('destroy', () => {
            if (this._patched?.kb === kb)
                this._patched = null;
        });

        const heightNotifyId = kb.connect('notify::height', () => {
            if (!this._isAlive(kb))
                return;
            if (kb._keyboardVisible && !kb._gestureInProgress &&
                !kb.get_transition('translation-y')) {
                kb.translation_y = -kb.height;
            }
        });

        kb._relayout = () => {
            this._applyLayout(kb);
        };

        if (typeof origAddSuggestion === 'function') {
            kb.addSuggestion = (text, callback) => {
                origAddSuggestion.call(kb, text, callback);
                this._queueSuggestionsSync(kb);
            };
        }

        if (typeof origResetSuggestions === 'function') {
            kb.resetSuggestions = () => {
                origResetSuggestions.call(kb);
                this._queueSuggestionsSync(kb);
            };
        }

        if (typeof origSetSuggestionsVisible === 'function') {
            kb.setSuggestionsVisible = visible => {
                origSetSuggestionsVisible.call(kb, visible);
                this._queueSuggestionsSync(kb);
            };
        }

        this._patched = {
            kb,
            destroyId,
            heightNotifyId,
            origRelayout,
            origAddSuggestion,
            origResetSuggestions,
            origSetSuggestionsVisible,
        };
    }

    _unpatch() {
        if (!this._patched)
            return;

        const {
            kb,
            destroyId,
            heightNotifyId,
            origRelayout,
            origAddSuggestion,
            origResetSuggestions,
            origSetSuggestionsVisible,
        } = this._patched;
        this._patched = null;

        if (!this._isAlive(kb))
            return;

        try {
            if (destroyId)
                kb.disconnect(destroyId);
            if (heightNotifyId)
                kb.disconnect(heightNotifyId);
            kb._relayout = origRelayout;
            if (origAddSuggestion)
                kb.addSuggestion = origAddSuggestion;
            if (origResetSuggestions)
                kb.resetSuggestions = origResetSuggestions;
            if (origSetSuggestionsVisible)
                kb.setSuggestionsVisible = origSetSuggestionsVisible;
        } catch (e) {
            console.debug(`tb-osk-candidates: unpatch failed: ${e}`);
        }
    }

    _queueSuggestionsSync(kb) {
        if (this._updateQueued)
            return;
        this._updateQueued = true;

        // Coalesce resetSuggestions() + N * addSuggestion() in the same tick.
        Promise.resolve().then(() => {
            this._updateQueued = false;
            if (!this._patched || this._patched.kb !== kb || !this._isAlive(kb))
                return;
            this._syncSuggestionsVisibility(kb);
        });
    }

    _syncSuggestionsVisibility(kb) {
        const suggestions = kb._suggestions ?? null;
        if (!suggestions || !this._isAlive(suggestions))
            return;

        const show = hasVisibleSuggestions(suggestions);
        if (suggestions.visible !== show)
            suggestions.visible = show;
    }

    _applyLayout(kb) {
        const monitor = Main.layoutManager.keyboardMonitor;
        if (!monitor)
            return;

        const scaleFactor = St.ThemeContext.get_for_stage(global.stage).scale_factor || 1;
        const stockTotalHeight = monitor.width > monitor.height
            ? Math.round(monitor.height / 3)
            : Math.round(monitor.height / 4);
        const stockEmptySugHeight = Math.round(STOCK_EMPTY_SUGGESTIONS_LOGICAL_PX * scaleFactor);
        const lockedKeyHeight = Math.max(
            Math.round(monitor.height * 0.18),
            stockTotalHeight - stockEmptySugHeight);

        kb.width = monitor.width;

        const aspect = kb._aspectContainer ?? null;
        if (aspect && this._isAlive(aspect)) {
            if (aspect.y_expand)
                aspect.y_expand = false;
            if (aspect.height !== lockedKeyHeight)
                aspect.height = lockedKeyHeight;
        }

        this._syncSuggestionsVisibility(kb);

        // Let Keyboard (St.BoxLayout) size naturally to suggestions + lockedKeyHeight
        // so showing/hiding candidates grows upward without ever squeezing keys.
        if (kb.height !== -1)
            kb.height = -1;

        if (kb._keyboardVisible && !kb._gestureInProgress &&
            !kb.get_transition('translation-y')) {
            kb.translation_y = -kb.height;
        }
    }
}
