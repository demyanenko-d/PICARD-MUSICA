// SPDX-License-Identifier: MIT
// Таблицы SID: node scripts/tools/gen_sid_tables.js
//   backend/core/chips/sid_fir.inc    - КИХ прореживания шагов чипа до 44.1 кГц
//   backend/core/chips/sid_waves.inc  - сочетания волн: пороги разрядов
//   backend/core/chips/sid_analog.inc - каскады фильтра 6581
'use strict';
const fs = require('fs');
const path = require('path');
const OUT = path.join(__dirname, '../../backend/core/chips');

function rows(a, per, map = String) {
    const out = [];
    for (let i = 0; i < a.length; i += per) out.push('    ' + a.slice(i, i + per).map(map).join(', ') + ',');
    return out.join('\n');
}
function save(name, text) {
    fs.writeFileSync(path.join(OUT, name), '// SPDX-License-Identifier: MIT\n// Создано scripts/tools/gen_sid_tables.js.\n// clang-format off\n' + text + '// clang-format on\n');
}

// --- 6581. Напряжения в вольтах; сопротивления - транзисторы с затвором на
// питании: ток между узлами a и b пропорционален (kGate - a)^2 - (kGate - b)^2.
const kVdd = 12.18, kVth = 1.31, kGate = kVdd - kVth;
const kUt = 0.02585;
const kBeta = 20e-6;       // u * Cox
const kCap = 470e-12;
const kStep = 4 / 985248;  // шаг аналоговой части, с
const kSnake = 1 / 190;    // змеевик, W / L
const kVcr = 9;            // управляемый транзистор
const kScale = 3000;       // единиц таблиц на вольт

// Инвертор каскада: вход - выход, В. Узлы сглаженной кривой ОУ.
const kAmp = [[0.8, 10.31], [2.5, 10.31], [2.9, 10.17], [3.2, 9.58], [3.6, 8.35], [4.0, 6.89], [4.3, 5.65], [4.54, 4.54], [4.7, 3.62], [4.85, 2.65],
    [4.95, 2.03], [5.1, 1.69], [5.4, 1.43], [6.0, 1.21], [7.2, 1.0], [10.31, 0.81]];
// Монотонный кубический сплайн (Фрич - Карлсон).
function spline(p) {
    const n = p.length, d = [], m = [];
    for (let i = 0; i + 1 < n; ++i) d.push((p[i + 1][1] - p[i][1]) / (p[i + 1][0] - p[i][0]));
    m.push(d[0]);
    for (let i = 1; i + 1 < n; ++i) m.push(d[i - 1] * d[i] <= 0 ? 0 : 2 / (1 / d[i - 1] + 1 / d[i]));
    m.push(d[n - 2]);
    return (x) => {
        if (x <= p[0][0]) return p[0][1];
        if (x >= p[n - 1][0]) return p[n - 1][1];
        let i = 0;
        while (x > p[i + 1][0]) ++i;
        const h = p[i + 1][0] - p[i][0], t = (x - p[i][0]) / h, t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * p[i][1] + (t3 - 2 * t2 + t) * h * m[i] + (3 * t2 - 2 * t3) * p[i + 1][1] + (t3 - t2) * h * m[i + 1];
    };
}
const amp = spline(kAmp);
function solve(f, lo, hi) { // корень возрастающей f
    for (let i = 0; i < 60; ++i) {
        const mid = (lo + hi) / 2;
        if (f(mid) > 0) hi = mid; else lo = mid;
    }
    return (lo + hi) / 2;
}
const sq = (x) => x * x;
// Каскад: входы проводимостью n (в сумме) против обратной связи 1; q -
// среднее (kGate - Vвх)^2 по входам.
function stage(n, q) {
    const x = solve((v) => sq(kGate - amp(v)) - (n + 1) * sq(kGate - v) + n * q, 0.8, 10.31);
    return amp(x);
}
const kQMax = 104;     // (kGate - 0.8)^2 с запасом
const kPoints = 128;   // отрезков таблиц каскадов
const stageTable = (n) => Array.from({length: kPoints + 1}, (_, i) => Math.round(stage(n, i * kQMax / kPoints) * kScale));
// Отрезки кривой f шагом 1 / step от нуля: [a, b] у a + b * x. Прямая через
// края поднята на среднюю ошибку, 2/3 ошибки в середине: иначе она смещена в
// одну сторону.
const lines = (n, step, f) => Array.from({length: n}, (_, i) => {
    const x0 = i / step, y0 = f(x0), y1 = f((i + 0.5) / step), y2 = f((i + 1) / step), b = (y2 - y0) * step;
    return [y0 + (y1 - (y0 + y2) / 2) * 2 / 3 - b * x0, b];
});
// Интегратор: на конденсаторе u = Vвх - Vвых; Vвх по u. Оба - со сдвигом
// kShift: индекс таблицы - целая часть без вычитания.
const kShift = 9.6, kNodeStep = 8;
const node = lines(Math.ceil(2 * kShift * kNodeStep), kNodeStep, (w) => solve((v) => v - amp(v) - (w - kShift), 0.8, 10.31) + kShift);
// Ток управляемого транзистора за шаг: ln^2(1 + e^(y / 2Ut)), y - затвор
// минус узел, со сдвигом kYMax.
const kYMax = 0.4, kYStep = 128;
const kVcrStep = 2 * kBeta * kVcr * sq(kUt) * kStep / kCap;
const ekv = lines(Math.ceil(2 * kYMax * kYStep), kYStep, (y) => kVcrStep * sq(Math.log1p(Math.exp((y - kYMax) / (2 * kUt)))));
// Кривая среза: средняя по чипам, Гц.
const cutoff = (fc) => 240 + 10500 * (1 + Math.tanh((fc - 1134) / 335));
// Затвор по выходу ЦАП среза v и входу: полсуммы квадратов; отсюда v для
// среза f у малого сигнала в рабочей точке.
const work = 4.54;
const conduct = (v) => {
    const g = kGate - Math.sqrt((sq(kGate - v) + sq(kGate - work)) / 2) - kVth;
    const e = Math.exp((g - work) / (2 * kUt));
    return kBeta * kSnake * (kGate - work) + 2 * kBeta * kVcr * kUt * Math.log1p(e) * e / (1 + e);
};
const gate = Array.from({length: kPoints + 1}, (_, i) => {
    // Не ниже полки, которую даёт змеевик.
    const want = Math.max(2 * Math.PI * cutoff(i * 2048 / kPoints) * kCap, 1.02 * conduct(0));
    return sq(kGate - solve((v) => conduct(v) - want, 2, kGate));
});
const num = (x) => { const s = Number(x.toPrecision(8)).toString(); return (/[.e]/.test(s) ? s : s + '.0') + 'f'; };
const pair = (p) => `{${num(p[0])}, ${num(p[1])}}`;
const table = (name, note, list, n) => `// ${note}\nalignas(4) constexpr int16_t ${name}[${list.length}][${n}] = {\n${list.map((t) => '    {\n' + rows(t, 20) + '\n    },').join('\n')}\n};\n`;
const kInput = 1.3;   // входы микшера против обратной связи
const kVolume = 11;   // громкость: разряд против обратной связи
save('sid_analog.inc',
    `constexpr float kGate      = ${num(kGate)};\n` +
    `constexpr float kThreshold = ${num(kVth)};\n` +
    `constexpr float kTableVolt = ${num(1 / kScale)}; // вольт на единицу таблиц\n` +
    `constexpr float kQStep     = ${num(kPoints / kQMax)}; // отрезков таблиц каскадов на единицу квадрата\n` +
    `constexpr float kShift     = ${num(kShift)};\n` +
    `constexpr uint32_t kNodeStep = ${kNodeStep}; // отрезков на вольт\n` +
    `constexpr float kYMax      = ${num(kYMax)};\n` +
    `constexpr uint32_t kYStep   = ${kYStep};\n` +
    `constexpr float kYSquare   = ${num(kVcrStep / sq(2 * kUt))}; // за таблицей ln^2(1 + e^x) = x^2\n` +
    `constexpr float kSnake     = ${num(kBeta * kSnake / 2 * kStep / kCap)}; // токи за шаг, В на конденсаторе\n` +
    `constexpr uint32_t kSumMin = 2; // входов у сумматора\n` +
    table('kSumTable', 'Сумматор: 2-5 входов.', [2, 3, 4, 5].map((n) => stageTable(n)), kPoints + 1) +
    table('kResTable', 'Обратная связь BP по регистру резонанса.', Array.from({length: 16}, (_, r) => stageTable((15 - r) / 8)), kPoints + 1) +
    table('kMixTable', 'Микшер: 1-6 входов.', [1, 2, 3, 4, 5, 6].map((n) => stageTable(n * kInput)), kPoints + 1) +
    table('kVolTable', 'Громкость 0-15.', Array.from({length: 16}, (_, v) => stageTable(v / kVolume)), kPoints + 1) +
    `// Вход интегратора по напряжению конденсатора: a + b * x.\nSOUNDSINTH_HOT_SWAP("sid_tables")\nconst float kNode[${node.length}][2] = {\n${rows(node, 4, pair)}\n};\n` +
    `// Управляемый транзистор: a + b * x.\nSOUNDSINTH_HOT_SWAP("sid_tables")\nconst float kEkv[${ekv.length}][2] = {\n${rows(ekv, 4, pair)}\n};\n` +
    `// Квадрат выхода ЦАП среза, регистр / ${2048 / kPoints}.\nconstexpr float kCutoffGate[${gate.length}] = {\n${rows(gate, 8, num)}\n};\n`);

// --- Сочетания волн. Разряд выхода равен 1, когда единицы дают все волны и
// сумма весов единичных разрядов входа с добавкой (последнее число) не меньше
// нуля: нули соседей тянут линию вниз. Вход TP - треугольник, остальных -
// пила. Веса подобраны по замерам OSC3 (медиана чипов модели); строка - на
// разряд выхода с младшего, 8 старших разрядов из 12.
const kWaves = {
    6581: {
        TP: [
            [0, 6, 7, 11, -35, 13, 11, 9, 9, 9, 7, 7, -35],
            [0, 2, 2, 2, 2, -8, 2, 2, 2, 2, 2, 2, -8],
            [0, 7, 7, 8, 8, 9, -31, 9, 9, 9, 9, 9, -31],
            [0, 9, 9, 10, 11, 11, 12, -42, 13, 13, 13, 13, -42],
            [0, 7, 8, 9, 10, 12, 12, 14, -44, 16, 16, 16, -44],
            [0, 4, 5, 5, 6, 7, 8, 8, 10, -27, 11, 11, -27],
            [0, 4, 4, 5, 6, 7, 7, 9, 10, 11, -26, 13, -26],
            [0, 5, 5, 6, 6, 7, 8, 8, 10, 11, 12, -25, -25],
        ],
        TS: [
            [1, 8, 14, -16, -16, 14, 13, 5, 2, 1, 1, 0, -16],
            [0, 2, 5, 12, -11, -11, 12, 6, 3, 0, 0, 0, -11],
            [0, 0, 2, 5, 10, -10, -10, 11, 6, 3, 0, 0, -10],
            [0, 1, 1, 9, 17, 29, -29, -29, 31, 15, 7, 1, -29],
            [0, 0, 1, 2, 3, 7, 14, -15, -15, 15, 9, 5, -15],
            [0, 0, 0, 0, 1, 1, 1, 5, -5, -5, 7, 5, -5],
            [-1, -1, -2, -2, -2, 1, 1, 1, 1, -3, -3, 18, -3],
            [0, 0, 0, 1, 1, 2, 2, 2, 2, 10, -3, -3, -3],
        ],
        SP: [
            [2, 2, 2, 2, -8, 2, 2, 2, 2, 2, 2, 2, -8],
            [3, 3, 3, 3, 4, -14, 4, 4, 4, 4, 4, 4, -14],
            [7, 7, 7, 8, 8, 8, -30, 9, 9, 9, 9, 9, -30],
            [5, 5, 5, 6, 6, 7, 7, -25, 8, 8, 8, 9, -25],
            [5, 5, 6, 6, 8, 8, 9, 10, -32, 12, 12, 15, -32],
            [5, 5, 5, 6, 6, 7, 7, 8, 9, -26, 10, 13, -26],
            [5, 5, 5, 5, 5, 6, 6, 7, 8, 9, -23, 14, -23],
            [4, 4, 4, 4, 5, 6, 6, 7, 9, 10, 12, -16, -16],
        ],
        TSP: [
            [2, 2, 3, -8, -8, 3, 3, 3, 3, 3, 3, 3, -8],
            [2, 3, 3, 5, -12, -12, 5, 5, 5, 5, 5, 4, -12],
            [1, 2, 2, 3, 4, -9, -9, 4, 4, 4, 4, 3, -9],
            [2, 3, 4, 3, 5, 7, -14, -14, 7, 7, 6, 6, -14],
            [2, 3, 4, 4, 5, 7, 9, -17, -17, 10, 10, 8, -17],
            [1, 3, 3, 4, 4, 6, 8, 10, -16, -16, 11, 9, -16],
            [1, 3, 3, 4, 5, 6, 9, 12, 15, -19, -19, 15, -19],
            [1, 2, 2, 3, 3, 4, 4, 8, 11, 14, -12, -12, -12],
        ],
    },
    8580: {
        TP: [
            [0, 2, 3, 5, -18, 6, 6, 6, 4, 4, 4, 4, -18],
            [0, 4, 4, 6, 8, -29, 11, 9, 9, 9, 7, 7, -29],
            [0, 3, 4, 5, 7, 8, -29, 12, 10, 10, 9, 9, -29],
            [0, 1, 1, 2, 3, 5, 5, -18, 9, 8, 7, 7, -18],
            [0, 1, 2, 2, 3, 5, 7, 7, -21, 12, 11, 10, -21],
            [0, 1, 3, 3, 5, 6, 10, 13, 17, -34, 25, 23, -34],
            [0, 1, 2, 3, 4, 6, 8, 12, 16, 28, -32, 36, -32],
            [0, 1, 2, 2, 3, 4, 5, 7, 12, 15, 25, -15, -15],
        ],
        TS: [
            [0, 4, 7, -8, -8, 7, 7, 2, 1, 0, 0, 0, -8],
            [2, 2, 12, 19, -22, -22, 23, 15, 5, 3, 1, 1, -22],
            [-1, 1, 2, 7, 10, -14, -14, 15, 10, 4, 3, 2, -14],
            [0, 0, 1, 2, 5, 5, -11, -11, 13, 7, 4, 4, -11],
            [0, 0, 0, 1, 1, 3, 3, -9, -9, 13, 8, 6, -9],
            [-1, 0, 0, 1, 6, 6, 6, 25, -24, -24, 31, 23, -24],
            [0, 1, 1, 1, 1, 1, 1, 1, 11, -6, -6, 10, -6],
            [0, 0, 1, 1, 1, 4, 5, 5, 15, 20, -11, -11, -11],
        ],
        SP: [
            [7, 8, 10, 10, -30, 10, 8, 8, 5, 4, 4, 4, -30],
            [6, 6, 7, 9, 11, -32, 11, 10, 8, 6, 6, 5, -32],
            [5, 6, 7, 8, 12, 15, -43, 16, 14, 12, 11, 10, -43],
            [4, 5, 5, 6, 8, 10, 13, -38, 16, 14, 13, 12, -38],
            [2, 2, 3, 3, 4, 6, 7, 9, -25, 13, 12, 11, -25],
            [3, 3, 3, 4, 6, 7, 10, 14, 21, -41, 29, 26, -41],
            [2, 2, 2, 3, 4, 5, 7, 11, 15, 26, -31, 32, -31],
            [3, 3, 3, 4, 4, 7, 9, 13, 18, 23, 38, -28, -28],
        ],
        TSP: [
            [2, 4, 5, -15, -15, 7, 7, 7, 5, 5, 5, 4, -15],
            [1, 3, 3, 6, -17, -17, 9, 9, 7, 7, 7, 6, -17],
            [1, 3, 6, 6, 13, -30, -30, 19, 16, 16, 15, 11, -30],
            [1, 2, 4, 5, 5, 15, -28, -28, 21, 18, 17, 14, -28],
            [1, 2, 2, 5, 6, 6, 18, -26, -26, 22, 21, 17, -26],
            [1, 2, 1, 6, 8, 8, 8, 25, -28, -28, 31, 25, -28],
            [0, 0, 1, 2, 3, 4, 6, 6, 15, -12, -12, 15, -12],
            [0, 1, 1, 2, 4, 4, 8, 10, 19, 30, -16, -16, -16],
        ],
    },
};

// Три таблицы по тетраде входа: восемь сумм байтами, сдвинутые так, что
// разряд 7 итога - ответ.
function nibbles(rows8) {
    const out = [];
    const part = (r, k, v) => { let x = 0; for (let j = 0; j < 4; ++j) if (v >> j & 1) x += r[k * 4 + j]; return x; };
    const low = rows8.map((r) => [0, 1, 2].map((k) => Math.min(...Array.from({length: 16}, (_, v) => part(r, k, v)))));
    for (let k = 0; k < 3; ++k) {
        for (let v = 0; v < 16; ++v) {
            const byte = rows8.map((r, b) => part(r, k, v) - low[b][k] + (k === 0 ? 128 + r[12] + low[b][0] + low[b][1] + low[b][2] : 0));
            if (byte.some((x) => x < 0 || x > 255)) throw new Error('wave weights do not fit a byte');
            for (const at of [0, 4]) out.push(byte.slice(at, at + 4).reduce((a, x, i) => a + x * 2 ** (8 * i), 0));
        }
    }
    return out;
}
const hex = (x) => '0x' + x.toString(16).padStart(8, '0');
save('sid_waves.inc', '// [модель][TP, TS, SP, TSP][тетрада входа][значение][разряды 0-3, 4-7]\nconstexpr uint32_t kSidWaves[2][4][3][16][2] = {\n' +
    [6581, 8580].map((m) => '    // ' + m + '\n' + ['TP', 'TS', 'SP', 'TSP'].map((k) => rows(nibbles(kWaves[m][k]), 8, hex)).join('\n')).join('\n') + '\n};\n');

// --- Прореживание, первая ступень: шаги вдвое. Нули - в полосе, которая
// ложится на слышимую.
const kStepRate = 985248 / 4;
const half = (() => {
    const w = (f) => 2 * Math.PI * f / kStepRate;
    const make = (f1, f2) => [f1, f2].reduce((h, f) => {
        const q = [1, -2 * Math.cos(w(f)), 1], r = new Array(h.length + 2).fill(0);
        h.forEach((x, i) => q.forEach((y, k) => { r[i + k] += x * y; }));
        return r;
    }, [1, 1]);
    const at = (h, f) => Math.abs(h.reduce((a, x, i) => a + x * Math.cos(w(f) * (i - 2.5)), 0) / h.reduce((a, x) => a + x));
    let best = null, least = 1;
    for (let f1 = 103000; f1 < 123000; f1 += 250) {
        for (let f2 = f1 + 250; f2 < 123000; f2 += 250) {
            const h = make(f1, f2);
            let worst = 0;
            for (let f = kStepRate / 2 - 20000; f < kStepRate / 2; f += 500) worst = Math.max(worst, at(h, f));
            if (worst < least) { least = worst; best = h; }
        }
    }
    const sum = best.reduce((a, x) => a + x), q = best.map((x) => Math.round(x / sum * 32768));
    q[2] += (32768 - q.reduce((a, x) => a + x)) / 2;
    q[3] = q[2];
    console.log('первая ступень', q.join(' '), 'подавление', (20 * Math.log10(least)).toFixed(1), 'дБ');
    return {q, at: (f) => at(q, f)};
})();

// --- Вторая ступень: sinc со срезом 22.05 кГц, поправленный на спад первой,
// окно Кайзера. Строка p - место отсчёта через p / kPhases пары шагов после
// последней пары; строка
// kPhases - p - та же задом наперёд, в таблице - первая половина.
const kTaps = 48, kPhases = 24, kFilterRate = kStepRate / 2;
const bessel = (x) => { let sum = 1, t = 1; for (let k = 1; k < 40; ++k) { t *= (x / 2 / k) ** 2; sum += t; } return sum; };
const tap = (t) => {
    const u = 2 * t / kTaps - 1;
    if (Math.abs(u) >= 1) return 0;
    let sum = 0;
    for (let f = 11.025; f < 22050; f += 22.05) sum += Math.cos(2 * Math.PI * f / kFilterRate * (t - kTaps / 2)) / half.at(f);
    return sum * bessel(5.6 * Math.sqrt(1 - u * u)) / bessel(5.6);
};
const fir = [];
for (let p = 0; p <= kPhases / 2; ++p) {
    const r = Array.from({length: kTaps}, (_, i) => tap(kTaps - 1 - i + p / kPhases));
    const sum = r.reduce((a, b) => a + b);
    const q = r.map((v) => Math.round(v / sum * 32768));
    q[q.indexOf(Math.max(...q))] += 32768 - q.reduce((a, b) => a + b);
    fir.push(q);
}
save('sid_fir.inc', 'alignas(4) SOUNDSINTH_HOT_SWAP("sid_tables") const int16_t kSidHalf[SidOut::kHalfTaps] = {' + half.q.join(', ') + '};\n' +
    `constexpr uint32_t kFirPhases = ${kPhases};\n` + 'alignas(4) SOUNDSINTH_HOT_SWAP("sid_tables") const int16_t kSidFir[kFirPhases / 2 + 1][SidOut::kTaps] = {\n' +
    fir.map((r) => '    {\n' + rows(r, 24) + '\n    },').join('\n') + '\n};\n');
