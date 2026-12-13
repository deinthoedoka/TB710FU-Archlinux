// 纯 JS 复刻 QuickSettingsLayout._getRows（源码 gnome-51 js/ui/quickSettings.js）
// + 我们的 cellMap，互相对照，验证换行计算。
const COLS = 2;

// 参照实现：按源码逐行搬
function getRows(children) {
    const rows = [];
    let lineIndex = 0;
    let curRow;
    const appendRow = () => { curRow = []; rows.push(curRow); lineIndex = 0; };
    for (const ch of children) {
        if (!ch.visible) continue;
        if (lineIndex === 0) appendRow();
        const span = Math.min(ch.span, COLS);
        const fitsRow = lineIndex + span <= COLS;
        if (!fitsRow) appendRow();
        curRow.push(ch);
        lineIndex = (lineIndex + span) % COLS;
    }
    return rows;
}

// 我的实现（extension.js 里的 cellMap）
function cellMap(children) {
    const out = [];
    let lineIndex = 0, row = 0;
    for (const ch of children) {
        if (!ch.visible) continue;
        let span = Math.min(ch.span, COLS);
        if (lineIndex + span > COLS) { row++; lineIndex = 0; }
        out.push({actor: ch, start: row * COLS + lineIndex, span, row, col: lineIndex});
        lineIndex = (lineIndex + span) % COLS;
        if (lineIndex === 0) row++;
    }
    return out;
}

function check(name, children) {
    const rows = getRows(children);
    const mine = cellMap(children);
    // 用参照实现反推每个 child 的真实 (row, col)
    let ok = true;
    rows.forEach((r, ri) => {
        let ci = 0;
        for (const ch of r) {
            const m = mine.find(x => x.actor === ch);
            if (!m || m.row !== ri || m.col !== ci) {
                ok = false;
                console.log(`  MISMATCH ${ch.name}: ref row=${ri} col=${ci} | mine row=${m?.row} col=${m?.col}`);
            }
            ci += Math.min(ch.span, COLS);
        }
    });
    console.log(`${ok ? 'PASS' : 'FAIL'}  ${name}`);
    if (!ok) {
        console.log('  ref rows:', rows.map(r => r.map(c => `${c.name}(${c.span})`).join(' ')));
        console.log('  mine    :', mine.map(m => `${m.actor.name}@r${m.row}c${m.col}s${m.span}`).join(' '));
    }
    return ok;
}

const c = (name, span = 1) => ({name, span, visible: true});

let all = true;
// 1) 全是 1 格：手电筒在末尾（实际场景：12 个按钮，手电筒第 12 个 → 行 5 列 1）
all &= check('12×1格，手电筒在末格', Array.from({length: 12}, (_, i) => c(`i${i}`)));
// 2) 手电筒在行末(奇偶)，我们 2 格宽紧接其后
all &= check('偶数个1格 + 手电筒 + 我们(2格)', [...Array.from({length: 11}, (_, i) => c(`i${i}`)), c('torch'), c('us', 2)]);
// 3) 手电筒在行首（奇数位置），我们 2 格宽
all &= check('奇数个1格 + 手电筒 + 我们(2格)', [...Array.from({length: 12}, (_, i) => c(`i${i}`)), c('torch'), c('us', 2)]);
// 4) 已有 2 格宽按钮混在中间
all &= check('混入2格宽按钮', [c('a'), c('wide', 2), c('b'), c('torch'), c('us', 2)]);
// 5) 不可见 child 被跳过
all &= check('含不可见 child', [c('a'), {...c('hidden'), visible: false}, c('torch'), c('us', 2)]);
// 6) 我们已在正确位置（幂等场景）
all &= check('我们已在手电筒下一行', [...Array.from({length: 11}, (_, i) => c(`i${i}`)), c('torch'), c('us', 2)]);

console.log(all ? '\nALL PASS' : '\nHAS FAILURE');
process.exit(all ? 0 : 1);

// ---- 追加：模拟 get_child_meta 版本（columnSpan 记为 span） ----
function cellMapMeta(children, cols = COLS, getSpan = ch => ch.span) {
    const out = [];
    let lineIndex = 0, row = 0;
    for (const ch of children) {
        if (!ch.visible) continue;
        const span = Math.min(getSpan(ch), cols);
        if (lineIndex + span > cols) { row++; lineIndex = 0; }
        out.push({actor: ch, start: row * cols + lineIndex, span, row, col: lineIndex});
        lineIndex = (lineIndex + span) % cols;
        if (lineIndex === 0) row++;
    }
    return out;
}

console.log('\n--- get_child_meta 语义校验 ---');
// 场景：手电筒在 row 5 col 1，我们 2 格宽紧跟其后
const kids = [...Array.from({length: 11}, (_, i) => c(`i${i}`)), c('torch'), c('us', 2)];
const metaSpans = Object.fromEntries(kids.map(k => [k.name, k.span]));
const res = cellMapMeta(kids, COLS, ch => metaSpans[ch.name]);
const torchR = res.find(r => r.actor.name === 'torch');
const usR = res.find(r => r.actor.name === 'us');
console.log(`torch: row=${torchR.row} col=${torchR.col}`);
console.log(`us   : row=${usR.row} col=${usR.col} span=${usR.span}`);
const good = usR.row === torchR.row + 1 && usR.col === 0 && usR.span === 2;
console.log(good ? '[PASS] 整行宽 + 正下方' : '[FAIL] 位置/跨度不对');
process.exit(good ? 0 : 1);
