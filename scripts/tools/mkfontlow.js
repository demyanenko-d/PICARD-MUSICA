// Часть знакогенератора отдельным файлом: знаки first..first+count-1.
//
// Навигатору образов не нужны управляющие коды (32, 224): метка _fw_font
// стоит на first * 8 байт раньше данных, адрес знака считается как у
// полного шрифта. Без аргументов - знаки 0..127.
//
//   node mkfontlow.js <font.s> <font_low.s> [first count]
//
// Источник - font.s библиотеки z80_fw, поэтому буквы везде одни.

const fs = require('fs');

const [, , src, dst, firstArg, countArg] = process.argv;
if (!src || !dst) {
    console.error('usage: mkfontlow.js <font.s> <font_low.s>');
    process.exit(1);
}

const text = fs.readFileSync(src, 'utf8');
const bytes = [];
for (const line of text.split(/\r?\n/)) {
    const m = line.match(/^\s*\.db\s+(.+)$/);
    if (!m) continue;
    for (const part of m[1].split(',')) {
        const v = part.trim();
        if (v === '') continue;
        bytes.push(parseInt(v, v.startsWith('0x') ? 16 : 10) & 0xff);
    }
}

const kFirst = firstArg ? parseInt(firstArg, 10) : 0;
const kChars = countArg ? parseInt(countArg, 10) : 128;
const need = (kFirst + kChars) * 8;
if (bytes.length < need) {
    console.error(`в ${src} только ${bytes.length} байт, нужно ${need}`);
    process.exit(1);
}

const out = [];
out.push(`;; Знакогенератор, знаки ${kFirst}..${kFirst + kChars - 1}.`);
out.push(';;');
out.push(`;; Сгенерирован из ${src.replace(/\\/g, '/')}, руками не правится.`);
out.push(';;');
out.push(';; Других кодов этот шрифт не рисует: вокруг него код и данные образа.');
out.push('');
out.push('        .module font_low');
out.push('        .globl  _fw_font');
out.push('');
out.push('        .area   _FONT');
out.push('');
out.push(kFirst === 0 ? '_fw_font::' : `_fw_font == . - ${kFirst * 8}`);
for (let i = kFirst * 8; i < need; i += 8) {
    const row = bytes.slice(i, i + 8).map((b) => '0x' + b.toString(16).toUpperCase().padStart(2, '0'));
    out.push('        .db     ' + row.join(', '));
}
out.push('');

fs.writeFileSync(dst, out.join('\n'));
console.log(`${dst}: ${kChars * 8} bytes, ${kChars} characters`);
