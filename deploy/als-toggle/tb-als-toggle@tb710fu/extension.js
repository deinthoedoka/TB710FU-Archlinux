// TB710FU 自动亮度开关（GNOME Shell 快捷设置）
//
// 作用：在快捷设置网格里放一个「自动亮度」开关，位置在手电筒那一行的正下方
// （整行宽）。开关直接 GSettings 双向绑定
// org.gnome.settings-daemon.plugins.power 的 ambient-enabled 键 —— 就是
// 「设置 → 电源 → 节能 → 自动屏幕亮度」那个开关，也是 tb-als@tb710fu 扩展
// 里读的那个键。所以：
//   - 这里的勾选状态和设置面板里的永远一致（同一个键，双向同步）
//   - 关掉它 = 关掉 tb-als 的按光照调节亮度
//   - 打开它 = tb-als 进入快速追赶，约 0.5~1s 平滑到位
// 不需要额外的 daemon 或 D-Bus 服务，纯 UI + 一个 GSettings 绑定。
//
// ---------------------------------------------------------------------------
// 为什么是「整行宽」而不是「手电筒后面那个小格子」
// ---------------------------------------------------------------------------
// 网格固定 2 列（panel.js: N_QUICK_SETTINGS_COLUMNS = 2），布局按 child 顺序
// 流式填格（quickSettings.js: QuickSettingsLayout._getRows / vfunc_allocate）。
//
// 手电筒扩展是用 menu.addItem() 追加的，也就是排在网格末尾。如果我们在它后面
// 只插一个 1 格宽的按钮，结果取决于手电筒落在哪一列：
//   - 手电筒在第 0 列 → 我们的按钮落到同一行第 1 列 = 它的「右边」，不是下面
//   - 手电筒在第 1 列 → 才正好是下一行第 0 列
// 而 2 格宽的按钮永远塞不进只剩 1 格的行里，必然换行，于是「紧挨手电筒插入」
// 就等价于「从下一行行首开始、占满整行」= 稳稳在手电筒正下方。顺带触摸目标
// 也更大，平板上更好按。
//
// 两个扩展的 enable 顺序不保证（手电筒扩展内部还要等 quickSettings._brightness
// 就绪，有 200ms×N 轮询），所以放置走多轮校正，幂等。
//
// API 约定（GNOME Shell 51，已核对 js/ui/quickSettings.js、js/ui/panel.js）：
//   - menu.addItem(item, colSpan) / menu.insertItemBefore(item, sibling, colSpan)
//   - insertItemBefore = _grid.insert_child_below(item, sibling)，sibling 为 null
//     等价于追加到末尾；_completeAddItem 负责写 column-span
//   - 布局会跳过 layout_manager 的 overlay actor（即网格首 child 的 placeholder）
//   - QuickToggle 在 toggleMode 下由 shell 自己翻转 checked → 监听 notify::checked
//   - 原生 display-brightness-symbolic 和屏幕亮度滑块是同一个图标，会撞脸，
//     所以自绘 als-auto-symbolic.svg（太阳 + 循环箭头 = 自动）
//   - 选中/未选中不需要两个图标：主题里 .quick-toggle:checked 会切到系统强调色
//     背景，视觉上已经分得很清楚

import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import GObject from 'gi://GObject';

import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import {QuickToggle} from 'resource:///org/gnome/shell/ui/quickSettings.js';

const POWER_SCHEMA = 'org.gnome.settings-daemon.plugins.power';
const KEY_AMBIENT = 'ambient-enabled';

const SENSOR_NAME = 'net.hadess.SensorProxy';
const SENSOR_PATH = '/net/hadess/SensorProxy';
const SENSOR_IFACE = 'net.hadess.SensorProxy';

const ICON_FILE = 'als-auto-symbolic.svg';

// 手电筒按钮的标题（torch@tb710fu 里写死的中文标题），作为放置锚点。
const TORCH_TITLE = '手电筒';

// 放置校正的时间点（ms）。前几个兜住正常启动，后面几个兜住「手电筒最后才加进来」
// 以及别的扩展后来插队改变网格结构的情况。
const PLACEMENT_SCHEDULE_MS = [80, 250, 600, 1200, 2500, 5000, 8000];

// ---------------------------------------------------------------------------
// 开关本身
// ---------------------------------------------------------------------------
const AlsToggle = GObject.registerClass(
class AlsToggle extends QuickToggle {
    _init(iconsDir) {
        super._init({
            title: '自动亮度',
            gicon: Gio.icon_new_for_string(`${iconsDir}/${ICON_FILE}`),
            toggleMode: true,
        });
        this._alive = true;

        this._settings = new Gio.Settings({schema_id: POWER_SCHEMA});

        // 双向绑定：点 UI 写入键；键被别处（设置面板 / gsettings）改，UI 跟着变。
        // 一个 bind 就把两边同步做完了，不用手写两个方向的回调。
        this._settings.bind(KEY_AMBIENT, this, 'checked',
            Gio.SettingsBindFlags.DEFAULT);
    }

    /** 光感不存在时置灰，避免给人「开关按了没用」的错觉 */
    setSensorDetected(detected) {
        this.reactive = detected;
        this.opacity = detected ? 255 : 128;
        this.subtitle = detected ? null : '未检测到光感';
    }

    destroy() {
        this._alive = false;
        this._settings = null;
        super.destroy();
    }
});

// ---------------------------------------------------------------------------
// 网格位置工具
// ---------------------------------------------------------------------------

/**
 * 读某个 child 的列跨度。必须走 get_child_meta —— 这跟 shell 自己的
 * QuickSettingsLayout._getColSpan 是同一套 API：
 *     const {columnSpan} = this.get_child_meta(container, child);
 * 用 child_get_property(container, child, 'column-span') 读不出来，会一直
 * 拿到默认值 1，于是「整行宽按钮」被算成 1 格，行号判断全错。
 */
function colSpanOf(lm, container, child) {
    try {
        const meta = lm.get_child_meta?.(container, child);
        const span = meta?.columnSpan;
        if (Number.isFinite(span) && span > 0)
            return span;
    } catch (e) {
        // 拿不到就退回 1
    }
    return 1;
}

/**
 * 按 child 顺序算每个 actor 的起始格，严格复刻 QuickSettingsLayout._getRows：
 *   - 跳过不可见的 child
 *   - 跳过 layout_manager 的 overlay（网格首 child 那个 placeholder）
 *   - 每个 child 占 column-span 格（拿不到就算 1）
 *   - **关键**：塞不下就换行，换行后从行首重新开始
 *     （源码：const fitsRow = lineIndex + colSpan <= this.nColumns;
 *       if (!fitsRow) appendRow(); 然后 lineIndex 从 0 重新累加）
 *
 * 少了这条换行规则，跨 2 格的按钮会被算成「上一行最后一格」，而实际渲染
 * 是「下一行行首」—— 差一整行，位置判断就全错了。
 */
function cellMap(grid) {
    const lm = grid.layout_manager;
    const overlay = lm?._overlay ?? null;
    const cols = lm?.nColumns ?? 2;
    const out = [];
    let lineIndex = 0;   // 行内已占列数
    let row = 0;

    for (let child = grid.get_first_child(); child; child = child.get_next_sibling()) {
        if (!child.visible || child === overlay)
            continue;

        const span = Math.min(colSpanOf(lm, grid, child), cols);

        // 塞不进当前行 → 换行，从行首开始
        if (lineIndex + span > cols) {
            row++;
            lineIndex = 0;
        }

        out.push({actor: child, start: row * cols + lineIndex, span, row, col: lineIndex});
        lineIndex = (lineIndex + span) % cols;
        if (lineIndex === 0)
            row++;
    }
    return out;
}



// ---------------------------------------------------------------------------
// 扩展
// ---------------------------------------------------------------------------
export default class AlsToggleExtension extends Extension {
    enable() {
        const iconsDir = `${this.path}/icons`;

        this._alive = true;
        this._toggle = null;
        this._placed = false;
        this._scheduleIds = [];
        this._sensorProxy = null;

        this._toggle = new AlsToggle(iconsDir);
        this._connectSensor();

        for (const delay of PLACEMENT_SCHEDULE_MS) {
            const id = GLib.timeout_add(GLib.PRIORITY_DEFAULT, delay, () => {
                if (this._alive)
                    this._ensurePlacement();
                return GLib.SOURCE_REMOVE;
            });
            this._scheduleIds.push(id);
        }
    }

    /**
     * 把按钮放到「手电筒正下方、同一列、同样大小」。幂等：位置对了就什么都不做。
     *
     * 流式布局（2 列，逐 child 累加列号，满就换行）决定了几个事实：
     *   1. 手电筒在左列 → 下一行行首就是它正下方，能精确拿到；
     *   2. 手电筒在右列 → 「正下方」= 下一行行首，位置在它左下角；
     *   3. 手电筒是网格最后一格 → 下面根本没格子，只能退化为同行紧挨其左。
     * 三种情况都往「目标格原本那个 actor 前面」插 —— 纯流式布局下，插在 X 前面
     * 就等于接管 X 原来的格子。
     *
     * ⚠️ 必须先把自己摘下来，再重新算一遍网格再插入。原因：摘除会让它后面所有
     * actor 的 start 前移，用摘除前算出来的 start 去找锚点会整体偏移一格。
     */
    _ensurePlacement() {
        if (!this._alive || !this._toggle)
            return;

        // 整个流程包在 try 里：这个方法是定时器回调，抛异常会一路冒到主循环，
        // 每次都刷一条 JS ERROR，而且按钮就永远摆不正了。宁可记一条警告。
        try {
            const qs = Main.panel.statusArea.quickSettings;
            const grid = qs?.menu?._grid;
            if (!grid)
                return;

            const lm = grid.layout_manager;
            const cols = lm?.nColumns ?? 2;

            const findTorch = () => cellMap(grid).find(e => {
                const t = e.actor?._title?.text ?? e.actor?.title ?? '';
                return t === TORCH_TITLE;
            });

            let torch = findTorch();
            if (!torch) {
                // 手电筒扩展没装 / 被禁用：追加到末尾，别让按钮消失
                if (cellMap(grid).some(e => e.actor === this._toggle))
                    return;
                qs.menu.addItem(this._toggle, 1);
                this._placed = true;
                console.log('tb-als-toggle: 手电筒未就位，追加到网格末尾');
                return;
            }

            // 到位判断：目标格 = 手电筒下一行同列，已在那就直接返回，不做任何改动。
            // 这一步必须放在「摘除」之前，否则每次重排都会无谓地挪一下（非幂等）。
            const beforeCells = cellMap(grid);
            const mineNow = beforeCells.find(e => e.actor === this._toggle);
            // "手电筒是不是最后一格" 要在**排除自己**之后判断，否则自己也会被算进去
            const othersLast = beforeCells
                .filter(e => e.actor !== this._toggle)
                .reduce((mx, e) => Math.max(mx, e.start + e.span), 0);
            const torchIsLastNow = torch.start + torch.span >= othersLast;

            if (mineNow) {
                let wantNow;
                if (torchIsLastNow) {
                    wantNow = torch.col === 0 && torch.col + torch.span < cols
                        ? torch.start + 1          // 右邻（手电筒在末行左列）
                        : othersLast;              // 追加（手电筒在末格右列）
                } else {
                    wantNow = (torch.row + 1) * cols + Math.min(torch.col, cols - 1);
                }
                if (mineNow.start === wantNow && mineNow.span === torch.span)
                    return;
            }

            // 先把自己摘掉，后面所有计算都基于「没有我」的干净网格
            if (mineNow)
                grid.remove_child(this._toggle);

            // 摘除会让手电筒的位置也可能变化（若它在我后面），重新取一次
            torch = findTorch();
            if (!torch) {
                qs.menu.addItem(this._toggle, 1);
                return;
            }

            const cells = cellMap(grid);   // 此时已不含自己

            const lastCell = cells.reduce((mx, e) => Math.max(mx, e.start + e.span), 0);
            const torchIsLastCell = torch.start + torch.span >= lastCell;

            // 目标格：手电筒下一行、同一列。
            let wantCell = (torch.row + 1) * cols + Math.min(torch.col, cols - 1);
            let mode = 'below';

            // 手电筒是最后一行的「半行」时（后面没有别的 actor 了），它右边还空着：
            // 流式布局会把新按钮直接填进那个空格 → 视觉上是它的右边，不是下面。
            // 这是 2 列网格的物理约束，躲不掉。此时「紧挨它右边」就是最合理的位置，
            // 反正两者相邻，也符合"放在手电筒旁边"的直觉。
            if (torchIsLastCell) {
                if (torch.col === 0 && torch.col + torch.span < cols) {
                    // 手电筒在左列、右侧空 → 填进右边那格（wantCell 指向的正是它）
                    wantCell = torch.start + 1;
                    mode = 'right-of-last';
                } else if (torch.col > 0) {
                    // 手电筒在右列、且是最后一格：下面没格子了。
                    // ⚠️ 不能"插它前面拿左边那格" —— 插在前面会把**手电筒自己**
                    // 往后挤一格（格号 +1 → 换到下一行行首），等于把用户要找的
                    // 那个按钮挪走了。所以只能追加：新建一行、落在行首，手电筒原地不动。
                    wantCell = lastCell;   // 追加位置 = 手电筒之后
                    mode = 'append-after-last';
                }
            }

            // 找锚点：目标格上原本那个 actor。纯流式布局下，插在它前面 = 接管它的格子。
            const exact = cells.find(e => e.start === wantCell);
            // 目标格被跨列 actor 占住（塞不进去）→ 只能插它前面，位置会偏
            const straddle = !exact && cells.find(e =>
                e.start < wantCell && e.start + e.span > wantCell);

            if (exact) {
                qs.menu.insertItemBefore(this._toggle, exact.actor, 1);
            } else if (straddle) {
                qs.menu.insertItemBefore(this._toggle, straddle.actor, 1);
                mode += '/straddle';
            } else {
                // 目标格是「手电筒之后的新行」且还没有 actor 占着（手电筒是最后一格
                // 的左列情形）→ 追加到末尾正好让流式布局新建一行、落在行首
                qs.menu.addItem(this._toggle, 1);
                mode += '/append';
            }

            // 放完实测一遍，不符合预期就退回「紧接手电筒之后」这个保底位置
            let after = cellMap(grid).find(e => e.actor === this._toggle);
            if (!after || after.start !== wantCell) {
                console.warn(`tb-als-toggle: 首次放置没落到位（want cell ${wantCell}，` +
                    `got ${after?.start}），改用追加`);
                grid.remove_child(this._toggle);
                qs.menu.addItem(this._toggle, 1);
                after = cellMap(grid).find(e => e.actor === this._toggle);
                mode += '/fallback';
            }

            this._placed = true;
            console.log(`tb-als-toggle: placed at r${after?.row}c${after?.col} ` +
                `span ${after?.span} (torch r${torch.row}c${torch.col} ` +
                `span ${torch.span}, mode=${mode})`);
        } catch (e) {
            console.warn(`tb-als-toggle: placement failed: ${e}`);
        }
    }

    _connectSensor() {
        try {
            const proxy = new Gio.DBusProxy({
                g_bus_type: Gio.BusType.SYSTEM,
                g_name: SENSOR_NAME,
                g_object_path: SENSOR_PATH,
                g_interface_name: SENSOR_IFACE,
                // 和 GNOME 设置面板一致：只观察，不主动拉起服务
                g_flags: Gio.DBusProxyFlags.DO_NOT_AUTO_START,
            });
            proxy.init_async(GLib.PRIORITY_DEFAULT, null, (obj, result) => {
                if (!this._alive)
                    return;
                try {
                    obj.init_finish(result);
                } catch (e) {
                    this._toggle?.setSensorDetected(false);
                    return;
                }
                this._sensorProxy = obj;
                obj.connectObject('notify::g-name-owner',
                    () => this._syncSensor(), this);
                this._syncSensor();
            });
        } catch (e) {
            console.warn(`tb-als-toggle: sensor watch failed: ${e}`);
        }
    }

    _syncSensor() {
        const has = this._sensorProxy?.g_name_owner != null &&
            this._sensorProxy.get_cached_property('HasAmbientLight')?.unpack() === true;
        this._toggle?.setSensorDetected(has);
    }

    disable() {
        this._alive = false;
        for (const id of this._scheduleIds)
            GLib.source_remove(id);
        this._scheduleIds = [];

        // 从网格里摘掉（destroy 也会解父，但显式 remove 更清楚）
        try {
            if (this._toggle?.get_parent())
                this._toggle.get_parent().remove_child(this._toggle);
        } catch (e) {
            // 已经不在树上，忽略
        }
        this._toggle?.destroy();
        this._toggle = null;
        this._sensorProxy = null;
        this._placed = false;
    }
}
