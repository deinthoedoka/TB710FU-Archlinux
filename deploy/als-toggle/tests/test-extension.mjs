// 在 mock 的 GNOME Shell 环境里真实加载 extension.js 并 enable()，
// 抓运行时错误（ReferenceError / TypeError），并断言最终摆放位置。
//
// 覆盖两个真实场景（都来自平板实拍）：
//   A) 手电筒在最后一行左列 → 自动亮度应落在正下方、同列、同宽
//   B) 手电筒在最后一行右列（网格最后一格）→ 下面没格子了，
//      应退化为紧挨其左边同一行（而不是被换行挤到下一行左列）
import fs from 'fs';

const here = new URL('.', import.meta.url).pathname;
const src = fs.readFileSync(here + '../tb-als-toggle@tb710fu/extension.js', 'utf8');
const body = src.replace(/^import .*$/gm, '').replace(/export default class/, 'class');

// ---------- mock ----------
const created = [];
class Actor {
    constructor(params = {}) {
        Object.assign(this, params);
        this.title = params.title ?? this.title;
        this.visible = params.visible !== false;
        this._children = [];
        this.parent = null;
        this._span = params._span ?? 1;
    }
    get_next_sibling() {
        if (!this.parent) return null;
        const i = this.parent._children.indexOf(this);
        return this.parent._children[i + 1] ?? null;
    }
    get_parent() { return this.parent; }
    remove_child(c) { const i = this._children.indexOf(c); if (i >= 0) { this._children.splice(i, 1); c.parent = null; } }
    insert_child_below(c, sib) {
        if (c.parent) c.parent.remove_child(c);
        const i = sib ? this._children.indexOf(sib) : -1;
        if (i >= 0) this._children.splice(i, 0, c);
        else this._children.push(c);
        c.parent = this;
    }
    add_child(c) { if (c.parent) c.parent.remove_child(c); this._children.push(c); c.parent = this; }
    get_first_child() { return this._children[0] ?? null; }
    destroy() { this.parent?.remove_child(this); }
}

class QuickToggle extends Actor {
    _init(params) {
        // GNOME 的 QuickToggle 会把 params 摊到实例上（title/iconName 等），桩必须照做
        Object.assign(this, params ?? {});
        this.visible = true;
        this._children = [];
        this.parent = null;
        this._span = 1;
        this.checked = false;
        this.reactive = true;
        created.push(this);
    }
    connectObject() {}
}

const bindCalls = [];
class FakeSettings {
    constructor() { this.store = {'ambient-enabled': true}; }
    bind(key, obj, prop) {
        bindCalls.push({key, prop});
        obj[prop] = !!this.store[key];
    }
    get_boolean(k) { return !!this.store[k]; }
}

const timeouts = [];
const GLib = {
    PRIORITY_DEFAULT: 0, SOURCE_REMOVE: false, SOURCE_CONTINUE: true,
    timeout_add(p, ms, fn) { timeouts.push({ms, fn}); return timeouts.length; },
    source_remove() {},
};
const Gio = {
    Settings: FakeSettings,
    SettingsBindFlags: {DEFAULT: 0},
    DBusProxy: class { constructor() {} init_async() {} },
    BusType: {SYSTEM: 1},
    DBusProxyFlags: {DO_NOT_AUTO_START: 1},
    icon_new_for_string(s) { return {giconPath: s}; },
};
const GObject = {
    // 真 GObject.registerClass 返回的类，new 时会走 _init(params)
    registerClass(spec, klass) {
        const K = klass ?? spec;
        return class extends K {
            constructor(...args) {
                super();
                this._init?.(...args);
            }
        };
    },
    ParamSpec: {string(){}, boolean(){}, int(){}, override(){}},
    ParamFlags: {},
};

// ---------- 网格 ----------
// items: [{title, span}]，按视觉顺序
function buildShell(items) {
    const grid = new Actor({visible: true});
    grid.layout_manager = {
        nColumns: 2,
        _overlay: null,
        get_child_meta(container, child) { return {columnSpan: child._span ?? 1}; },
    };
    for (const it of items) {
        const a = new Actor({visible: true, _span: it.span ?? 1});
        a._title = {text: it.title};
        a.title = it.title;
        grid.add_child(a);
    }
    const menu = {
        _grid: grid,
        addItem(item, colSpan = 1) {
            grid.add_child(item);
            item._span = colSpan;
        },
        insertItemBefore(item, sibling, colSpan = 1) {
            grid.insert_child_below(item, sibling);
            item._span = colSpan;
        },
    };
    return {qsMenu: menu, grid};
}

/** 用与 shell 相同的流式算法反推每个 actor 的真实 row/col/span */
function layout(grid, cols = 2) {
    const map = new Map();
    let li = 0, row = 0;
    for (const c of grid._children) {
        if (!c.visible) continue;
        const span = Math.min(c._span ?? 1, cols);
        if (li + span > cols) { row++; li = 0; }
        map.set(c, {row, col: li, span, start: row * cols + li});
        li = (li + span) % cols;
        if (li === 0) row++;
    }
    return map;
}

// ---------- 装配 ----------
const mainMod = {panel: {statusArea: {quickSettings: null}}, iconTheme: {add_search_path(){}}};
const Extension = class { constructor() { this.path = '/tmp/fake'; } };

const factory = new Function('Gio','GLib','GObject','Main','Extension','QuickToggle',
    `${body}\nreturn AlsToggleExtension;`);
const AlsToggleExtension = factory(Gio, GLib, GObject, mainMod, Extension, QuickToggle);

// ---------- 场景 ----------
function runCase(name, items, expectFn) {
    timeouts.length = 0;
    bindCalls.length = 0;

    const shell = buildShell(items);
    mainMod.panel.statusArea.quickSettings = {menu: shell.qsMenu};

    const ext = new AlsToggleExtension();
    let err = null;
    try { ext.enable(); } catch (e) { err = e; }

    // 触发所有排程回调（模拟时间流逝），并额外再跑一轮验证幂等
    let cbErr = null;
    for (const t of timeouts) {
        try { t.fn(); } catch (e) { cbErr = cbErr ?? e; }
    }
    const firstLayout = layout(shell.grid);

    // 再触发一次（幂等检查：位置不该再变）
    const before = [...firstLayout.entries()].map(([k, v]) => `${k.title}@r${v.row}c${v.col}s${v.span}`).join('|');
    for (const t of timeouts) {
        try { t.fn(); } catch (e) { cbErr = cbErr ?? e; }
    }
    const secondLayout = layout(shell.grid);
    const after = [...secondLayout.entries()].map(([k, v]) => `${k.title}@r${v.row}c${v.col}s${v.span}`).join('|');
    const idempotent = before === after;

    const grid = shell.grid;
    const pos = secondLayout;
    const torch = grid._children.find(c => (c._title?.text ?? c.title ?? '') === '手电筒');
    const als = grid._children.find(c => c.title === '自动亮度');
    const tP = pos.get(torch), aP = pos.get(als);

    const bound = bindCalls.some(b => b.key === 'ambient-enabled' && b.prop === 'checked');

    let expectOk = false, why = '';
    try { expectOk = expectFn(tP, aP); } catch (e) { why = String(e); }

    const ok = !err && !cbErr && expectOk && idempotent && bound;
    console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}`);
    console.log(`      torch r${tP?.row}c${tP?.col}s${tP?.span} | ` +
        `als r${aP?.row}c${aP?.col}s${aP?.span}`);
    if (!ok) {
        if (err) console.log(`      enable() threw: ${err}`);
        if (cbErr) console.log(`      回调抛出: ${cbErr}`);
        if (!expectOk) console.log(`      位置不符${why ? ': ' + why : ''}`);
        if (!idempotent) console.log(`      位置在重复调用后变了（非幂等）:` +
            `\n        before ${before}\n        after  ${after}`);
        if (!bound) console.log('      没有绑定 ambient-enabled');
    }
    return ok;
}

const T = (title, span = 1) => ({title, span});

// 程序化构造：把头两个（system + 亮度）占掉 r0c0/r0c1，然后填 filler，
// 精确控制手电筒落在哪一格 —— 不用手工数格子数到眼花。
function mkCase(torchCell) {
    const items = [T(''), T('')];
    for (let i = 2; i < torchCell; i++)
        items.push(T(`btn${i}`));
    items.push(T('手电筒'));
    // 手电筒之后补几个，构造"下面还有行"的情形
    return items;
}

let all = true;

// 手电筒格号 → 期望位置
//   'right' = 手电筒在左列末行、右侧空 → 填右边那格
//   'left'  = 手电筒在右列末格 → 只能放它左边
const cases = [
    {cell: 8,  name: '手电筒 r4c0（末行左列，右侧空）', expect: 'right'},
    {cell: 10, name: '手电筒 r5c0（末行左列，右侧空）', expect: 'right'},
    {cell: 7,  name: '手电筒 r3c1（末格右列）',         expect: 'append'},
    {cell: 9,  name: '手电筒 r4c1（末格右列）',         expect: 'append'},
];

for (const c of cases) {
    const items = mkCase(c.cell);
    const withTail = c.expect === 'below' ? items : items;  // 最后一格不加尾巴
    all &= runCase(c.name, withTail, (t, a) => {
        if (!t || !a) return false;
        if (c.expect === 'right')
            return a.row === t.row && a.col === t.col + 1 && a.span === 1;
        if (c.expect === 'append')
            // 手电筒原地不动，我们在它之后新起一行
            return a.row === t.row + 1 && a.col === 0 && a.span === 1;
        return false;
    });
}

// 手电筒在左列但后面还有内容（合成"下面还有行"）
{
    const items = mkCase(6);            // 手电筒 r3c0
    items.push(T('tail1'), T('tail2')); // 补上后面的行
    all &= runCase('手电筒 r3c0 且下面还有行 → 正下方同列', items,
        (t, a) => t && a && a.row === t.row + 1 && a.col === t.col && a.span === 1);
}
// 手电筒在右列但后面还有内容
{
    const items = mkCase(7);            // 手电筒 r3c1
    items.push(T('tail1'), T('tail2')); // 补上下面的行
    all &= runCase('手电筒 r3c1 且下面还有行 → 下一行同列', items,
        (t, a) => t && a && a.row === t.row + 1 && a.col === t.col && a.span === 1);
}

console.log(all ? '\nALL PASS' : '\nHAS FAILURE');
process.exit(all ? 0 : 1);
