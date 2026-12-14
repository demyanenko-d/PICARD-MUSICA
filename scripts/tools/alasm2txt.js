// Исходник ALASM (токенизированный, файл типа H) в текст.
//   node alasm2txt.js <файл.H> [выход.asm]
// Без выхода - в stdout. Файл берётся как есть с диска TR-DOS (сектора
// целиком) или без хвоста.
//
// Формат - по al50stri.H из дистрибутива ALASM 5.07 (процедура str2txt):
// заголовок 0x40 байт, с 0x28 - подпись F3 76 C7 DD FD ED B0 D9; дальше
// строки. Строка: байт длины (вместе с ним), затем тело; длина 0 - конец
// текста. Коды тела - у line_text.
"use strict";
const fs = require("fs");

const kMnemonics = [
    "INCLUDE", "INCBIN", "MACRO", "LOCAL", "RLCA", "RRCA", "HALT", "CALL", "PUSH", "RETN", "RETI", "DJNZ", "OUTI", "OUTD", "LDIR", "CPIR",
    "INIR", "OTIR", "LDDR", "CPDR", "INDR", "OTDR", "DD", "DEFB", "DEFW", "DEFS", "DISP", "ENDM", "EDUP", "ENDL", "MAIN", "ELSE",
    "DISPLAY", "EXA", "DB", "DW", "DS", "NOP", "INC", "DEC", "RLA", "RRA", "DAA", "CPL", "SCF", "CCF", "ADD", "ADC",
    "SUB", "SBC", "AND", "XOR", "RET", "POP", "RST", "EXX", "RLC", "RRC", "SLA", "SRA", "SLI", "SRL", "BIT", "RES",
    "SET", "OUT", "NEG", "RRD", "RLD", "LDI", "CPI", "INI", "LDD", "CPD", "IND", "ORG", "EQU", "ENT", "INF", "DUP",
    "IFN", "REPEAT", "UNTIL0", "IF0", "LD", "JR", "JP", "OR", "CP", "EX", "DI", "EI", "IN", "RL", "RR", "IM",
    "ENDIF", "EXD", "JNZ", "JZ", "JNC", "JC", "RUN",
]; // 0x80..0xE6
const kRegisters = {
    0x9f: "(BC)", 0xa0: "(DE)", 0xa1: "(HL)", 0xa2: "(SP)", 0xa3: "(IX)", 0xa4: "(IY)",
    0xd0: "(C)", 0xd1: "(IX", 0xd2: "(IY", 0xd3: "AF'",
    0xe0: "BC", 0xe1: "DE", 0xe2: "HL", 0xe3: "AF", 0xe4: "IX", 0xe5: "IY", 0xe6: "SP", 0xe7: "NZ", 0xe8: "NC", 0xe9: "PO", 0xea: "PE",
    0xeb: "HX", 0xec: "LX", 0xed: "HY", 0xee: "LY", 0xef: "B", 0xf0: "C", 0xf1: "D", 0xf2: "E", 0xf3: "H", 0xf4: "L", 0xf5: "A",
    0xf6: "P", 0xf7: "M", 0xf8: "Z", 0xf9: "R", 0xfa: "I",
};
const kSignature = Buffer.from([0xf3, 0x76, 0xc7, 0xdd, 0xfd, 0xed, 0xb0, 0xd9]);
const kTextAt = 0x40;
// Текст комментариев и строк: 0x20..0x7E - ASCII, 0x80..0xFE - CP866.
const kCp866 = new TextDecoder("ibm866");
const text_bytes = (bytes) => kCp866.decode(Uint8Array.from([...bytes].filter((b) => b >= 0x20 && b !== 0x7f && b !== 0xff)));

// Строка как у str2txt ALASM: байт n < 0x10 - n пробелов; 0xFF - заполнитель;
// ';' и 0x10 - дальше текст до конца строки; кавычки - текст до закрывающей;
// токен: до колонки 8 добивается пробелами, если перед ним не было пробелов
// или 0xFF; первый токен - мнемоника с пробелом после, остальные - регистры.
function line_text(body) {
    let out = "", mnemonic = true, no_pad = false;
    for (let i = 0; i < body.length; ++i) {
        const c = body[i], pad_off = no_pad;
        no_pad = false;
        if (c === 0xff) {
            no_pad = true;
        } else if (c === 0x3b || c === 0x10) {
            out += (c === 0x3b ? ";" : "") + text_bytes(body.subarray(i + 1));
            break;
        } else if (c === 0x22) {
            let j = i + 1;
            while (j < body.length && body[j] !== 0x22) ++j;
            out += '"' + text_bytes(body.subarray(i + 1, j)) + (j < body.length ? '"' : "");
            i = j;
        } else if (c < 0x10) {
            out += " ".repeat(c);
            no_pad = true;
        } else if (c >= 0x80) {
            if (out.length < 8 && !pad_off) out = out.padEnd(8);
            if (mnemonic) {
                out += (kMnemonics[c - 0x80] !== undefined ? kMnemonics[c - 0x80] : `<${c.toString(16)}>`) + " ";
                mnemonic = false;
            } else {
                out += kRegisters[c] !== undefined ? kRegisters[c] : `<${c.toString(16)}>`;
            }
        } else {
            out += String.fromCharCode(c);
        }
    }
    return out.replace(/[ \t]+$/, "");
}

function convert(data) {
    if (data.length < kTextAt || !data.subarray(0x28, 0x30).equals(kSignature)) throw new Error("no ALASM signature at 0x28");
    const lines = [];
    let p = kTextAt;
    while (p < data.length && data[p] !== 0) {
        const n = data[p];
        lines.push(line_text(data.subarray(p + 1, p + n)));
        p += n;
    }
    return lines.join("\n") + "\n";
}

const [input, output] = process.argv.slice(2);
if (input === undefined) {
    console.error("usage: node alasm2txt.js <file.H> [out.asm]");
    process.exit(2);
}
const text = convert(fs.readFileSync(input));
if (output !== undefined) {
    fs.writeFileSync(output, text);
} else {
    process.stdout.write(text);
}
