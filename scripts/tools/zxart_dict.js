// Словарь каталогов виртуального диска zxart для прошивки.
//
// Читает выгрузку сайта (страницы author_*, prod_*, release_* по 1000 -
// zxart_fetch.js) и дерево категорий, пишет backend/net/zxart/
// zxart_dict.inc: префиксы делимых списков, жанры разделов, годы, в
// которых у раздела есть программы.
//
// Префиксы списка - дерево глубиной до трёх знаков, строки - только в
// листьях. Хранится оно не строками, а потоком битов (младший разряд байта
// первым), узлы в порядке обхода: маска знаков следующего уровня по
// алфавиту позиции (kDictAlphabetN), затем на каждый знак маски бит "делится
// дальше" (у третьего уровня его нет) и следом узлы делимых знаков. Номер
// префикса - номер листа по порядку обхода. Алфавит позиции - в порядке
// сортировки списка (знак, сведённый в "_", - на месте "_").
//
// Деление списка (названия программ или имена авторов): до kLimit - не
// делится; больше - буквы, буква больше kLimit - пары, пара больше kLimit
// - тройки. Каталог - один фильтр сайта (префикс), поэтому группа, которой
// нужно несколько префиксов (знаки, сведённые в "_"), не создаётся. Сайт
// сравнивает без регистра и надстрочных знаков.
//
// node scripts/tools/zxart_dict.js <каталог выгрузки> <cats.json> <out.inc> <дата YYYYMMDD>
'use strict';
const fs = require('fs');
const path = require('path');

const kLimit = 200;
const [rawDir, catsFile, outFile, built] = process.argv.slice(2);
if (!built) {
    console.error('usage: zxart_dict.js <raw dir> <cats.json> <out.inc> <YYYYMMDD>');
    process.exit(2);
}

const pages = prefix => fs.readdirSync(rawDir).filter(f => f.startsWith(prefix + '_')).sort()
    .map(f => JSON.parse(fs.readFileSync(path.join(rawDir, f), 'utf8')));
const norm = s => (s || '').trim().normalize('NFD').replace(/[̀-ͯ]/g, '').toUpperCase();
const alnum = c => /[\p{L}\p{N}]/u.test(c);
const fold = c => (alnum(c) ? c : '_');

// Разделы - в порядке kSections прошивки.
const kSections = [92177, 204819, 92183, 244880, 92534, 244858, 202588, 92188];
const kRootSection = 15;

const cats = JSON.parse(fs.readFileSync(catsFile, 'utf8')).responseData.zxProdCategory;
const byId = new Map(cats.map(c => [c.id, c]));
const owner = new Map(); // категория -> {sec, genre}
kSections.forEach((sid, sec) => {
    owner.set(sid, { sec, genre: 0 });
    for (const g of byId.get(sid).categories || []) {
        const walk = id => {
            owner.set(id, { sec, genre: g });
            for (const k of (byId.get(id) || {}).categories || []) walk(k);
        };
        walk(g);
    }
});

const authors = new Map();
for (const p of pages('author')) for (const a of p.responseData.author) authors.set(a.id, a.title || '');
const withImage = new Set();
for (const p of pages('release')) for (const r of p.responseData.zxRelease) withImage.add(r.prodId);
const prods = new Map();
for (const p of pages('prod')) for (const x of p.responseData.zxProd) prods.set(x.id, x);

// Поле года ключа: 0 - нет, 1 - не указан (zxProdYear=0), иначе год - 1978.
const yearField = y => (y ? y - 1978 : 1);

// Ключ списка: 1 разряд (авторы), раздел 4, год 7, жанр 20.
const listKey = (isAuthors, sec, year, genre) => ((isAuthors ? 1 : 0) << 31 | sec << 27 | year << 20 | genre) >>> 0;

let dropped = 0;
function split(keys) {
    if (keys.length <= kLimit) return null;
    const groups = (list, depth) => {
        const m = new Map();
        for (const k of list) {
            if ([...k].length < depth) {
                ++dropped;
                continue;
            }
            const chars = [...k].slice(0, depth);
            const p = chars.map(fold).join('');
            if (!m.has(p)) m.set(p, { keys: [], real: new Set() });
            m.get(p).keys.push(k);
            m.get(p).real.add(chars.join(''));
        }
        return [...m].sort((a, b) => (a[0] < b[0] ? -1 : 1));
    };
    const out = [];
    const add = e => {
        if (e.real.size > 1) {
            dropped += e.keys.length;
            return;
        }
        out.push([...e.real][0]);
    };
    for (const [, e1] of groups(keys, 1)) {
        if (e1.keys.length <= kLimit || e1.real.size > 1) { add(e1); continue; }
        for (const [, e2] of groups(e1.keys, 2)) {
            if (e2.keys.length <= kLimit || e2.real.size > 1) { add(e2); continue; }
            for (const [, e3] of groups(e2.keys, 3)) add(e3);
        }
    }
    return out;
}

const lists = [];
const put = (key, keys) => {
    const d = split(keys);
    if (d) lists.push({ key, prefixes: d });
};
const titles = ps => ps.map(p => norm(p.title));
const authorNames = ps => {
    const ids = new Set();
    for (const p of ps) for (const a of p.authorsInfo || []) if (authors.has(a.authorId)) ids.add(a.authorId);
    return [...ids].map(id => norm(authors.get(id)));
};
const byYear = ps => {
    const m = new Map();
    for (const p of ps) {
        const y = yearField(p.year || 0);
        if (!m.has(y)) m.set(y, []);
        m.get(y).push(p);
    }
    return m;
};

const genres = [];
const yearMasks = [];
const mask = m => {
    let v = 0n;
    for (const y of m.keys()) if (y < 64) v |= 1n << BigInt(y);
    return v;
};
kSections.forEach((sid, sec) => {
    // Программы с образом - для названий; все программы раздела - для
    // авторов: фильтр авторов сайта образы не учитывает.
    const inSec = p => (p.connectedCategoriesIds || []).some(c => (owner.get(c) || {}).sec === sec);
    const all = [...prods.values()].filter(inSec);
    const img = all.filter(p => withImage.has(p.id));
    put(listKey(false, sec, 0, 0), titles(img));
    put(listKey(true, sec, 0, 0), authorNames(all));
    const yi = byYear(img), ya = byYear(all);
    yearMasks.push({ key: listKey(false, sec, 0, 0), mask: mask(yi) });
    for (const [y, ps] of yi) put(listKey(false, sec, y, 0), titles(ps));
    for (const [y, ps] of ya) put(listKey(true, sec, y, 0), authorNames(ps));
    const gmap = new Map();
    for (const p of all) for (const c of p.connectedCategoriesIds || []) {
        const o = owner.get(c);
        if (!o || o.sec !== sec || !o.genre) continue;
        if (!gmap.has(o.genre)) gmap.set(o.genre, new Set());
        gmap.get(o.genre).add(p);
    }
    for (const [g, set] of [...gmap].sort((a, b) => byId.get(a[0]).title.localeCompare(byId.get(b[0]).title))) {
        const gall = [...set], gimg = gall.filter(p => withImage.has(p.id));
        if (gimg.length === 0) continue;
        genres.push({ sec, id: g, name: byId.get(g).title });
        put(listKey(false, sec, 0, g), titles(gimg));
        put(listKey(true, sec, 0, g), authorNames(gall));
        const gy = byYear(gimg);
        yearMasks.push({ key: listKey(false, sec, 0, g), mask: mask(gy) });
        for (const [y, ps] of gy) put(listKey(false, sec, y, g), titles(ps));
    }
});
put(listKey(true, kRootSection, 0, 0), [...authors.values()].map(norm));

lists.sort((a, b) => a.key - b.key);
yearMasks.sort((a, b) => a.key - b.key);
// Строка C: не ASCII - восьмеричным escape из трёх цифр, он не съедает
// следующий знак.
const cstr = s => {
    let o = '"';
    for (const b of Buffer.from(s, 'utf8')) o += b >= 0x20 && b < 0x7f && b !== 0x22 && b !== 0x5c && b !== 0x3f ? String.fromCharCode(b) : '\\' + b.toString(8).padStart(3, '0');
    return o + '"';
};
// Алфавиты позиций: порядок как у сортировки групп - по знаку после fold.
const kDepth = 3;
const alpha = [0, 1, 2].map(d => {
    const set = new Set();
    for (const l of lists) for (const p of l.prefixes) if ([...p].length > d) set.add([...p][d]);
    return [...set].sort((a, b) => (fold(a) < fold(b) ? -1 : fold(a) > fold(b) ? 1 : a < b ? -1 : a > b ? 1 : 0));
});
for (const a of alpha) for (const c of a) if (Buffer.byteLength(c, 'utf8') > 3) throw new Error('symbol longer than 3 bytes');
const bits = [];
const node = (items, depth) => {
    const groups = new Map();
    for (const p of items) {
        const c = p[depth];
        if (!groups.has(c)) groups.set(c, []);
        groups.get(c).push(p);
    }
    const idx = c => alpha[depth].indexOf(c);
    const present = [...groups.keys()].sort((a, b) => idx(a) - idx(b));
    for (let i = 0; i < alpha[depth].length; ++i) bits.push(groups.has(alpha[depth][i]) ? 1 : 0);
    const split = present.map(c => !(groups.get(c).length === 1 && groups.get(c)[0].length === depth + 1));
    if (depth === kDepth - 1 && split.some(x => x)) throw new Error('a prefix deeper than three symbols');
    if (depth < kDepth - 1) for (const x of split) bits.push(x ? 1 : 0);
    present.forEach((c, i) => {
        if (split[i]) {
            if (groups.get(c).some(p => p.length === depth + 1)) throw new Error('a prefix is the start of another');
            node(groups.get(c), depth + 1);
        }
    });
};
// Обход потока - как в прошивке: листья по порядку.
const leaves = start => {
    let pos = start;
    const out = [];
    const walk = (depth, path) => {
        const present = [];
        for (let i = 0; i < alpha[depth].length; ++i) if (bits[pos++]) present.push(i);
        const split = present.map(() => (depth < kDepth - 1 ? bits[pos++] === 1 : false));
        present.forEach((i, k) => {
            const p = path + alpha[depth][i];
            if (split[k]) walk(depth + 1, p);
            else out.push(p);
        });
    };
    walk(0, '');
    return out;
};
let prefixCount = 0;
const listLines = [];
for (const l of lists) {
    const start = bits.length;
    node(l.prefixes.map(p => [...p]), 0);
    const back = leaves(start);
    if (back.length !== l.prefixes.length || back.some((p, i) => p !== l.prefixes[i])) throw new Error(`list ${l.key.toString(16)}: the bit tree does not give the prefixes back`);
    listLines.push(`    {0x${l.key.toString(16).padStart(8, '0')}u, ${prefixCount}, ${l.prefixes.length}, ${start}},`);
    prefixCount += l.prefixes.length;
}
if (bits.length > 0xffffffff) throw new Error('bit offset');
const trie = [];
for (let i = 0; i < bits.length; i += 8) {
    let b = 0;
    for (let k = 0; k < 8 && i + k < bits.length; ++k) b |= bits[i + k] << k;
    trie.push(b);
}
const rows = (arr, per, fmt) => {
    const out = [];
    for (let i = 0; i < arr.length; i += per) out.push('    ' + arr.slice(i, i + per).map(fmt).join(', ') + ',');
    return out;
};
const out = [
    '// SPDX-License-Identifier: MIT',
    `// Generated by scripts/tools/zxart_dict.js from the ZX-Art export of ${built}. Do not edit.`,
    '// clang-format off',
    `inline constexpr uint32_t kDictBuilt = ${built}u;`,
    '',
    `inline constexpr DictList kDictLists[${lists.length}] = {`,
    ...listLines,
    '};',
    '',
    `inline constexpr uint32_t kDictLeafCount = ${prefixCount};`,
    ...[0, 1, 2].flatMap(d => [`inline constexpr char kDictAlphabet${d}[${alpha[d].length}][4] = {`, ...rows(alpha[d], 12, cstr), '};']),
    '',
    `inline constexpr uint8_t kDictTrie[${trie.length}] = {`,
    ...rows(trie, 16, b => '0x' + b.toString(16).padStart(2, '0')),
    '};',
    '',
    `inline constexpr Genre kGenres[${genres.length}] = {`,
    ...genres.map(g => `    {${g.sec}, ${g.id}u, ${cstr(g.name)}},`),
    '};',
    '',
    `inline constexpr CategorySection kCategorySections[${owner.size}] = {`,
    ...[...owner].sort((a, b) => a[0] - b[0]).map(([id, o]) => `    {${id}u, ${o.sec}},`),
    '};',
    '',
    `inline constexpr YearMask kYearMasks[${yearMasks.length}] = {`,
    ...yearMasks.map(y => `    {0x${y.key.toString(16).padStart(8, '0')}u, 0x${y.mask.toString(16)}ull},`),
    '};',
    '// clang-format on',
    '',
];
fs.writeFileSync(outFile, out.join('\n'));
console.log(`lists ${lists.length}, prefixes ${prefixCount}, tree ${trie.length} B, genres ${genres.length}, year masks ${yearMasks.length}, dropped ${dropped}`);
