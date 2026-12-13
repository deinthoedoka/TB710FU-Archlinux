/* SPDX-License-Identifier: GPL-2.0-or-later */

import Clutter from 'gi://Clutter';
import GObject from 'gi://GObject';
import Pango from 'gi://Pango';
import St from 'gi://St';

// Include CJK fallback fonts when measuring, even before the first candidate.
const SAMPLE = '国Mあ한';

function localY(actor, ancestor) {
    let y = 0;
    for (let current = actor; current && current !== ancestor;
        current = current.get_parent())
        y += current.y;
    return y;
}

function textInk(text, composition = false) {
    let layout = text.get_layout();
    // Rime's below-baseline caret must not move the Pinyin letters upward.
    if (composition && text.text.includes('‸')) {
        layout = layout.copy();
        layout.set_text(text.text.replaceAll('‸', ''), -1);
    }
    return layout.get_pixel_extents()[0];
}

// Clutter measures glyph ink at the monitor's raster scale.
function alignText(text, bar, height, composition = false) {
    const ink = textInk(text, composition);
    if (ink.height <= 0)
        return;
    const scale = text.get_resource_scale();
    const center = (ink.y + ink.height / 2) / scale;
    const shift = height / 2 - localY(text, bar) - center;
    text.translation_y = Math.round(shift * scale) / scale;
}

function saveHeight(actor) {
    return [actor.min_height, actor.natural_height,
        actor.min_height_set, actor.natural_height_set];
}

function restoreHeight(actor, values) {
    [actor.min_height, actor.natural_height,
        actor.min_height_set, actor.natural_height_set] = values;
}

export const CandidateBar = GObject.registerClass(class IbusOskCandidateBar extends St.Widget {
    _init(keyboard, changePage, toggleMode, toggleNineKey, queueRefresh) {
        super._init({x_expand: true});
        const row = keyboard._suggestions;
        this._keyboard = keyboard;
        this._originalOffsets = new WeakMap();
        const preedit = new St.BoxLayout({
            style_class: 'word-suggestions ibus-osk-preedit',
            x_expand: false,
            reactive: false,
        });
        const label = new St.Label({
            text: '',
            x_expand: true,
            y_align: Clutter.ActorAlign.CENTER,
        });
        label.clutter_text.set_single_line_mode(true);
        label.clutter_text.set_ellipsize(Pango.EllipsizeMode.MIDDLE);
        preedit.add_child(label);
        const pager = new St.BoxLayout({
            style_class: 'word-suggestions ibus-osk-controls',
        });
        const makePageButton = (icon, name, direction) => {
            const button = new St.Button({
                style_class: 'ibus-osk-page',
                child: new St.Icon({icon_name: icon, style_class: 'ibus-osk-arrow'}),
                accessible_name: name,
                can_focus: false,
                reactive: false,
                y_align: Clutter.ActorAlign.CENTER,
            });
            button.connect('clicked', () => changePage(direction));
            pager.add_child(button);
            return button;
        };
        const previousButton = makePageButton('go-previous-symbolic', '上一页候选词', -1);
        const nextButton = makePageButton('go-next-symbolic', '下一页候选词', 1);
        const nineKeyButton = new St.Button({
            style_class: 'ibus-osk-mode ibus-osk-ninekey',
            label: '九',
            can_focus: false,
            y_align: Clutter.ActorAlign.CENTER,
            accessible_name: '九宫格键盘开关',
        });
        nineKeyButton.connect('clicked', () => toggleNineKey(nineKeyButton));
        pager.add_child(nineKeyButton);
        const modeButton = new St.Button({
            style_class: 'ibus-osk-mode',
            x_expand: true,
            x_align: Clutter.ActorAlign.END,
            label: '中/英',
            can_focus: false,
            y_align: Clutter.ActorAlign.CENTER,
        });
        modeButton.connect('clicked', toggleMode);
        pager.add_child(modeButton);

        Object.assign(this, {row, preedit, label, pager, modeButton, nineKeyButton,
            previousButton, nextButton});
        this._originalRow = {expand: row.x_expand, clip: row.clip_to_allocation,
            height: saveHeight(row), hadClass: row.has_style_class_name('ibus-osk-candidates')};
        // Keep the Pinyin outside the native Suggestions actor: clear() and
        // setVisible() must continue to affect candidate buttons only.
        keyboard.insert_child_below(this, row);
        keyboard.remove_child(row);
        this.add_child(preedit);
        row.x_expand = true;
        row.clip_to_allocation = true;
        row.add_style_class_name('ibus-osk-candidates');
        this.add_child(row);
        this.add_child(pager);
        const keys = keyboard._aspectContainer;
        keys.connectObject('notify::x', () => this.queue_relayout(),
            'notify::width', () => this.queue_relayout(), this);
        for (const actor of [row, preedit, pager]) {
            actor.connectObject('style-changed', () => {
                if (!this._measuring)
                    queueRefresh();
            }, this);
        }
    }

    detach() {
        const {row, _keyboard: keyboard, _originalRow: original} = this;
        for (const button of row.get_children()) {
            const child = button.get_child();
            const text = child?.clutter_text ?? child;
            if (this._originalOffsets.has(text))
                text.translation_y = this._originalOffsets.get(text);
        }
        this.remove_child(row);
        keyboard.insert_child_below(row, this);
        this.destroy();
        row.x_expand = original.expand;
        row.clip_to_allocation = original.clip;
        if (!original.hadClass)
            row.remove_style_class_name('ibus-osk-candidates');
        restoreHeight(row, original.height);
    }

    setComposition(text, candidates) {
        if (this.label.text !== text)
            this.label.text = text;
        if (this._pagingVisible === candidates)
            return;
        this._pagingVisible = candidates;
        for (const button of [this.previousButton, this.nextButton]) {
            button.opacity = candidates ? 255 : 0;
            button.reactive = candidates;
        }
    }

    setMode(mode) {
        this.modeButton.visible = !!mode;
        this.modeButton.reactive = !!mode?.activate;
        const label = mode?.label ?? '';
        if (this.modeButton.label !== label)
            this.modeButton.label = label;
        this.modeButton.accessible_name = mode?.name ?? '';
    }

    setNineKey(active, available) {
        this.nineKeyButton.visible = !!available;
        this.nineKeyButton.reactive = !!available;
        if (active)
            this.nineKeyButton.add_style_pseudo_class('checked');
        else
            this.nineKeyButton.remove_style_pseudo_class('checked');
        this.nineKeyButton.accessible_name =
            active ? '九宫格键盘已开启，点击关闭' : '九宫格键盘已关闭，点击开启';
    }

    measure() {
        const {row, preedit, pager} = this;
        const sample = new St.Button({label: SAMPLE, opacity: 0, reactive: false, can_focus: false});
        this._measuring = true;
        try {
            // Actor height requests use stage pixels. Measure themed content
            // before imposing a shared height on the three regions.
            row.set_height(-1);
            pager.set_height(-1);
            row.ensure_style();
            row.add_child(sample);
            const [rowMin, rowNatural] = row.get_preferred_height(-1);
            const [pagerMin, pagerNatural] = pager.get_preferred_height(-1);
            const height = Math.ceil(Math.max(rowMin, rowNatural, pagerMin, pagerNatural));
            for (const actor of [row, preedit, pager, this])
                actor.set_height(height);
        } finally {
            sample.destroy();
            this._measuring = false;
        }
    }

    vfunc_get_preferred_width() {
        return [0, 0];
    }

    vfunc_allocate(box) {
        this.set_allocation(box);
        const {preedit, row, pager} = this;

        const width = box.get_width();
        const height = box.get_height();
        const scale = St.ThemeContext.get_for_stage(global.stage).scale_factor;
        const keys = this._keyboard?._aspectContainer;
        const start = keys?.width > 0 ? Math.clamp(keys.x - this.x, 0, width) : 0;
        const keyWidth = keys?.width > 0 ? Math.min(keys.width, width - start) : width;
        const [, pagerNatural] = pager.get_preferred_width(-1);
        const pagerWidth = Math.min(pagerNatural, keyWidth * 0.35);
        // The arrows follow the keys. The mode button uses the fixed right
        // edge of the bar, including while GNOME is rebuilding the key grid.
        const pagerLeft = Math.min(start + keyWidth - pagerWidth,
            Math.max(0, width - pagerNatural));
        const reserved = Math.max(0, start + keyWidth - pagerLeft);
        const gutter = Math.max(reserved, Math.min(keyWidth * 0.25,
            Math.max(120 * scale, reserved + 8 * scale)));
        const [, natural] = row.get_preferred_width(-1);
        const rowWidth = Math.min(natural, Math.max(0, keyWidth - 2 * gutter));
        const left = Math.round(start + (keyWidth - rowWidth) / 2);
        row.allocate(new Clutter.ActorBox({x1: left, y1: 0,
            x2: left + rowWidth, y2: height}));
        preedit.allocate(new Clutter.ActorBox({x1: start, y1: 0,
            x2: start + gutter, y2: height}));
        pager.allocate(new Clutter.ActorBox({x1: pagerLeft, y1: 0,
            x2: width, y2: height}));

        alignText(this.label.clutter_text, this, height, true);
        for (const button of row.get_children()) {
            const child = button.get_child();
            const text = child?.clutter_text ?? child;
            if (!text?.get_layout)
                continue;
            if (!this._originalOffsets.has(text))
                this._originalOffsets.set(text, text.translation_y);
            alignText(text, this, height);
        }
        for (const button of pager.get_children()) {
            if (!button.visible)
                continue;
            const child = button.get_child();
            if (child instanceof St.Label)
                alignText(child.clutter_text, this, height);
            else
                child.translation_y = Math.round(height / 2 - localY(child, this) - child.height / 2);
        }
    }
});
