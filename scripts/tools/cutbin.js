// cutbin.js - вырезать из 64-килобайтного образа makebin то, что реально
// занимает программа.
//
//   node scripts/tools/cutbin.js вход.full выход.bin 0x6000 [карта.map]
//
// makebin выдаёт всё адресное пространство целиком, а в файл на диске надо
// положить только код и данные. Где они кончаются - говорит карта
// компоновщика: берём наибольший конец областей от адреса загрузки.
//
// Без карты режем до последнего ненулевого байта - грубее, но работает.

const fs = require('fs');

const inFile = process.argv[2];
const outFile = process.argv[3];
const start = parseInt(process.argv[4] || '0x6000', 16);
const mapFile = process.argv[5];

if (!inFile || !outFile) {
    console.error('нужно: node scripts/tools/cutbin.js вход.full выход.bin 0x6000 [карта.map]');
    process.exit(2);
}

const full = fs.readFileSync(inFile);
let end = 0;

if (mapFile && fs.existsSync(mapFile)) {
    // Строки карты вида: _CODE   00006000    00001085 = 4229. bytes
    const lines = fs.readFileSync(mapFile, 'utf8').split(/\r?\n/);
    const areas = new Map();
    for (const l of lines) {
        const m = l.match(/^(\S+)\s+([0-9A-F]{8})\s+([0-9A-F]{8})\s+=/);
        if (!m) continue;
        const [, name, addrHex, sizeHex] = m;
        const addr = parseInt(addrHex, 16);
        const size = parseInt(sizeHex, 16);
        if (size === 0) continue;
        if (addr < start) continue;
        areas.set(name, { name, addr, size });
        const e = addr + size;
        if (e > end) end = e;
    }
    // Область по своему адресу (-b) компоновщик не сторожит: код, доросший
    // до неё, молча ляжет поверх.
    const sorted = [...areas.values()].sort((a, b) => a.addr - b.addr);
    for (let i = 1; i < sorted.length; ++i) {
        const p = sorted[i - 1], c = sorted[i];
        if (p.addr + p.size > c.addr)
            throw new Error(`overlap: ${p.name} ends at 0x${(p.addr + p.size).toString(16)}, ${c.name} starts at 0x${c.addr.toString(16)}`);
    }
    // Приложение TR-DOS: ниже 0xC000 код и переменные кончаются до таблицы
    // векторов 0xB600; области с 0xC000 - страница интерфейса. В файле она
    // идёт сразу за загружаемым кодом, с s__DATA (переменные там ещё не
    // заведены), до 0xC000, и crt0 (uifar.s) копирует её в страницу.
    if (start === 0x6000) {
        const kVectors = 0xB600, kWindow = 0xC000;
        const zeroed = new Set(['_DATA', '_INITIALIZED', '_BSEG', '_BSS', '_HEAP']);
        let low = 0, loaded = 0, bank = 0;
        for (const a of sorted) {
            const e = a.addr + a.size;
            if (a.addr >= kWindow) bank = Math.max(bank, e);
            else {
                low = Math.max(low, e);
                if (!zeroed.has(a.name)) loaded = Math.max(loaded, e);
            }
        }
        if (low > kVectors) throw new Error(`code and data end at 0x${low.toString(16)}, above the IM 2 table 0x${kVectors.toString(16)}`);
        if (bank !== 0) {
            const data = areas.get('_DATA');
            if (data && data.addr !== loaded) throw new Error(`_DATA starts at 0x${data.addr.toString(16)}, not right after the code 0x${loaded.toString(16)}`);
            // Таблицу векторов, стек и прочее выше 0xB600 заводят после
            // копирования. Хвост файла за 0xC000 ложится в страницу 0 и
            // переносится через место ниже 0xC000 порциями по kChunk
            // (UI_CHUNK в uifar.s); файл кончается до 0x10000.
            const kChunk = 0x1000, staged = loaded + (bank - kWindow);
            if (kWindow - loaded < kChunk) throw new Error(`only ${kWindow - loaded} bytes below 0xC000, the UI page copy needs ${kChunk}`);
            if (staged > 0x10000) throw new Error(`the file ends at 0x${staged.toString(16)}, above 0xFFFF`);
            const out = Buffer.concat([full.subarray(start, loaded), full.subarray(kWindow, bank)]);
            fs.writeFileSync(outFile, out);
            console.log(`${outFile}: 0x${start.toString(16)}..0x${loaded.toString(16)} + UI page 0x${kWindow.toString(16)}..0x${bank.toString(16)}, ` +
                        `${out.length} bytes; variables up to 0x${low.toString(16)}`);
            process.exit(0);
        }
    }
}

if (end === 0) {
    // Карты нет - ищем последний ненулевой байт.
    for (let i = full.length - 1; i >= start; --i) {
        if (full[i] !== 0) { end = i + 1; break; }
    }
}

if (end <= start) throw new Error('программа пуста: конец ' + end.toString(16));

fs.writeFileSync(outFile, full.subarray(start, end));
console.log(outFile + ': 0x' + start.toString(16) + '..0x' + end.toString(16) +
            ', ' + (end - start) + ' байт');
