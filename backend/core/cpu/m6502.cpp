// SPDX-License-Identifier: MIT
#include "core/cpu/m6502.h"

namespace soundsinth::cpu {

namespace {

// Способ адресации команды и флаг добавки такта за переход страницы.
enum : uint8_t { kImp, kImm, kZp, kZpx, kZpy, kAbs, kAbx, kAby, kIzx, kIzy, kRel, kInd };
constexpr uint8_t kCross = 0x80;

// По сетке кодов: столбец - младшая тетрада, нечётные строки - индексные
// формы. Добавка за страницу - только у чтений.
constexpr uint8_t mode_of(uint32_t op) {
    const bool odd = ((op >> 4) & 1u) != 0;
    switch (op & 15u) {
        case 0:
            if (odd) return kRel;
            return op == 0x20 ? kAbs : op >= 0x80 ? kImm : kImp;
        case 1:
        case 3:
            return odd ? kIzy : kIzx;
        case 2:
            return op == 0x82 || op == 0xA2 || op == 0xC2 || op == 0xE2 ? kImm : kImp;
        case 4:
        case 5:
        case 6:
        case 7:
            if (!odd) return kZp;
            return op == 0x96 || op == 0x97 || op == 0xB6 || op == 0xB7 ? kZpy : kZpx;
        case 8:
        case 10:
            return kImp;
        case 9:
        case 11:
            return odd ? kAby : kImm;
        default:
            if (!odd) return op == 0x6C ? kInd : kAbs;
            return op == 0x9E || op == 0x9F || op == 0xBE || op == 0xBF ? kAby : kAbx;
    }
}

constexpr bool cross_of(uint32_t op) {
    if (((op >> 4) & 1u) == 0) return false;
    switch (op & 15u) {
        case 1:
            return op != 0x91;
        case 3:
            return op == 0xB3;
        case 9:
            return op != 0x99;
        case 11:
            return op == 0xBB;
        case 12:
            return op != 0x9C;
        case 13:
            return op != 0x9D;
        case 14:
            return op == 0xBE;
        case 15:
            return op == 0xBF;
        default:
            return false;
    }
}

struct Modes {
    uint8_t m[256] = {};
    constexpr Modes() {
        for (uint32_t op = 0; op < 256; ++op) {
            m[op] = static_cast<uint8_t>(mode_of(op) | (cross_of(op) ? kCross : 0u));
        }
    }
};
constexpr Modes kModes{};

// Такты NMOS 6502 без добавок за страницу и переход.
constexpr uint8_t kCycles[256] = {
    7, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 4, 4, 6, 6, // 00
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 10
    6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 4, 4, 6, 6, // 20
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 30
    6, 6, 2, 8, 3, 3, 5, 5, 3, 2, 2, 2, 3, 4, 6, 6, // 40
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 50
    6, 6, 2, 8, 3, 3, 5, 5, 4, 2, 2, 2, 5, 4, 6, 6, // 60
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // 70
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, // 80
    2, 6, 2, 6, 4, 4, 4, 4, 2, 5, 2, 5, 5, 5, 5, 5, // 90
    2, 6, 2, 6, 3, 3, 3, 3, 2, 2, 2, 2, 4, 4, 4, 4, // A0
    2, 5, 2, 5, 4, 4, 4, 4, 2, 4, 2, 4, 4, 4, 4, 4, // B0
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, // C0
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // D0
    2, 6, 2, 8, 3, 3, 5, 5, 2, 2, 2, 2, 4, 4, 6, 6, // E0
    2, 5, 2, 8, 4, 4, 6, 6, 2, 4, 2, 7, 4, 4, 7, 7, // F0
};

} // namespace

void M6502::reset() {
    a = x = y = 0;
    s         = 0xFF;
    p         = kI | kU;
    jammed    = false;
}

uint16_t M6502::fetch16() {
    const uint16_t lo = fetch();
    return static_cast<uint16_t>(lo | fetch() << 8);
}

void M6502::wb(uint16_t addr, uint8_t v) {
    if (io(addr)) {
        bus.write(bus.self, addr, v);
    } else {
        mem[addr] = v;
    }
}

void M6502::call(uint16_t addr) {
    const auto ret = static_cast<uint16_t>(stop_pc - 1u);
    push(static_cast<uint8_t>(ret >> 8));
    push(static_cast<uint8_t>(ret));
    pc = addr;
}

void M6502::interrupt(uint16_t vector, bool brk) {
    push(static_cast<uint8_t>(pc >> 8));
    push(static_cast<uint8_t>(pc));
    push(static_cast<uint8_t>(p | kU | (brk ? kB : 0)));
    p   = static_cast<uint8_t>(p | kI);
    pc  = static_cast<uint16_t>(rb(vector) | rb(static_cast<uint16_t>(vector + 1)) << 8);
    t  += 7;
}

void M6502::nmi() {
    interrupt(0xFFFA, false);
}

void M6502::irq() {
    if ((p & kI) == 0) interrupt(0xFFFE, false);
}

void M6502::run(uint32_t until) {
    while (t < until) {
        if (pc == stop_pc || jammed) {
            t = until;
            return;
        }
        step();
    }
}

void M6502::adc(uint8_t v) {
    const uint32_t c = p & kC;
    if ((p & kD) == 0) {
        const uint32_t r = a + v + c;
        p                = static_cast<uint8_t>((p & ~(kC | kV)) | (r > 0xFF ? kC : 0) | ((~(a ^ v) & (a ^ r) & 0x80) != 0 ? kV : 0));
        a                = static_cast<uint8_t>(r);
        nz(a);
        return;
    }
    // NMOS: Z по двоичной сумме, N и V - по сумме после поправки младшей
    // тетрады, C - после старшей.
    uint32_t r = (a & 0x0Fu) + (v & 0x0Fu) + c;
    if (r > 9) r += 6;
    r                     = (r <= 0x0F ? r & 0x0Fu : (r & 0x0Fu) + 0x10u) + (a & 0xF0u) + (v & 0xF0u);
    const bool z          = ((a + v + c) & 0xFFu) == 0;
    const bool n          = (r & 0x80u) != 0;
    const bool overflowed = ((a ^ r) & 0x80u) != 0 && ((a ^ v) & 0x80u) == 0;
    if ((r & 0x1F0u) > 0x90u) r += 0x60;
    p = static_cast<uint8_t>((p & ~(kC | kV | kN | kZ)) | ((r & 0xFF0u) > 0xF0u ? kC : 0) | (overflowed ? kV : 0) | (n ? kN : 0) | (z ? kZ : 0));
    a = static_cast<uint8_t>(r);
}

void M6502::sbc(uint8_t v) {
    const uint32_t borrow = (p & kC) != 0 ? 0u : 1u;
    const uint32_t r      = static_cast<uint32_t>(a) - v - borrow;
    const uint8_t flags   = static_cast<uint8_t>((r < 0x100 ? kC : 0) | (((a ^ v) & (a ^ r) & 0x80) != 0 ? kV : 0));
    uint8_t out           = static_cast<uint8_t>(r);
    if ((p & kD) != 0) {
        // NMOS: флаги - по двоичной разности, результат - с поправкой тетрад.
        int32_t lo = static_cast<int32_t>(a & 0x0Fu) - static_cast<int32_t>(v & 0x0Fu) - static_cast<int32_t>(borrow);
        int32_t hi = static_cast<int32_t>(a >> 4) - static_cast<int32_t>(v >> 4);
        if (lo < 0) {
            lo -= 6;
            --hi;
        }
        if (hi < 0) hi -= 6;
        out = static_cast<uint8_t>((hi << 4) | (lo & 0x0F));
    }
    p = static_cast<uint8_t>((p & ~(kC | kV)) | flags);
    nz(static_cast<uint8_t>(r));
    a = out;
}

void M6502::cmp(uint8_t r, uint8_t v) {
    const uint32_t d = static_cast<uint32_t>(r) - v;
    p                = static_cast<uint8_t>((p & ~kC) | (d < 0x100 ? kC : 0));
    nz(static_cast<uint8_t>(d));
}

uint8_t M6502::asl(uint8_t v) {
    p = static_cast<uint8_t>((p & ~kC) | (v >> 7));
    v = static_cast<uint8_t>(v << 1);
    nz(v);
    return v;
}

uint8_t M6502::lsr(uint8_t v) {
    p = static_cast<uint8_t>((p & ~kC) | (v & 1u));
    v = static_cast<uint8_t>(v >> 1);
    nz(v);
    return v;
}

uint8_t M6502::rol(uint8_t v) {
    const uint8_t c = p & kC;
    p               = static_cast<uint8_t>((p & ~kC) | (v >> 7));
    v               = static_cast<uint8_t>(v << 1 | c);
    nz(v);
    return v;
}

uint8_t M6502::ror(uint8_t v) {
    const uint8_t c = p & kC;
    p               = static_cast<uint8_t>((p & ~kC) | (v & 1u));
    v               = static_cast<uint8_t>(v >> 1 | c << 7);
    nz(v);
    return v;
}

void M6502::branch(bool take) {
    const auto off = static_cast<int8_t>(fetch());
    if (!take) return;
    const auto to  = static_cast<uint16_t>(pc + off);
    t             += ((to ^ pc) & 0xFF00u) != 0 ? 2u : 1u;
    pc             = to;
}

void M6502::step() {
    const uint8_t op   = fetch();
    const uint8_t mode = kModes.m[op];
    uint16_t ea        = 0;
    bool crossed       = false;
    switch (mode & 0x0F) {
        case kImm:
            ea = pc++;
            break;
        case kZp:
            ea = fetch();
            break;
        case kZpx:
            ea = static_cast<uint8_t>(fetch() + x);
            break;
        case kZpy:
            ea = static_cast<uint8_t>(fetch() + y);
            break;
        case kAbs:
            ea = fetch16();
            break;
        case kAbx:
        case kAby: {
            const uint16_t base = fetch16();
            ea                  = static_cast<uint16_t>(base + ((mode & 0x0F) == kAbx ? x : y));
            crossed             = ((base ^ ea) & 0xFF00u) != 0;
            break;
        }
        case kIzx: {
            const auto z = static_cast<uint8_t>(fetch() + x);
            ea           = static_cast<uint16_t>(mem[z] | mem[static_cast<uint8_t>(z + 1)] << 8);
            break;
        }
        case kIzy: {
            const uint8_t z = fetch();
            const auto base = static_cast<uint16_t>(mem[z] | mem[static_cast<uint8_t>(z + 1)] << 8);
            ea              = static_cast<uint16_t>(base + y);
            crossed         = ((base ^ ea) & 0xFF00u) != 0;
            break;
        }
        case kInd: {
            // Ошибка NMOS: старший байт берётся из той же страницы.
            const uint16_t ptr = fetch16();
            ea                 = static_cast<uint16_t>(rb(ptr) | rb(static_cast<uint16_t>((ptr & 0xFF00u) | ((ptr + 1u) & 0xFFu))) << 8);
            break;
        }
        default:
            break;
    }
    t += kCycles[op] + ((mode & kCross) != 0 && crossed ? 1u : 0u);
    // Нестабильные записи SHA, SHX, SHY, TAS: значение и старший байт адреса + 1.
    const auto hi1 = static_cast<uint8_t>((ea >> 8) + 1u);

    // clang-format off
    switch (op) {
        // Загрузки, записи, пересылки.
        case 0xA9: case 0xA5: case 0xB5: case 0xAD: case 0xBD: case 0xB9: case 0xA1: case 0xB1: a = rb(ea); nz(a); break;
        case 0xA2: case 0xA6: case 0xB6: case 0xAE: case 0xBE: x = rb(ea); nz(x); break;
        case 0xA0: case 0xA4: case 0xB4: case 0xAC: case 0xBC: y = rb(ea); nz(y); break;
        case 0x85: case 0x95: case 0x8D: case 0x9D: case 0x99: case 0x81: case 0x91: wb(ea, a); break;
        case 0x86: case 0x96: case 0x8E: wb(ea, x); break;
        case 0x84: case 0x94: case 0x8C: wb(ea, y); break;
        case 0xAA: x = a; nz(x); break;
        case 0xA8: y = a; nz(y); break;
        case 0x8A: a = x; nz(a); break;
        case 0x98: a = y; nz(a); break;
        case 0xBA: x = s; nz(x); break;
        case 0x9A: s = x; break;
        case 0x48: push(a); break;
        case 0x08: push(static_cast<uint8_t>(p | kB | kU)); break;
        case 0x68: a = pull(); nz(a); break;
        case 0x28: p = static_cast<uint8_t>((pull() & ~kB) | kU); break;

        // Арифметика и логика.
        case 0x09: case 0x05: case 0x15: case 0x0D: case 0x1D: case 0x19: case 0x01: case 0x11: a |= rb(ea); nz(a); break;
        case 0x29: case 0x25: case 0x35: case 0x2D: case 0x3D: case 0x39: case 0x21: case 0x31: a &= rb(ea); nz(a); break;
        case 0x49: case 0x45: case 0x55: case 0x4D: case 0x5D: case 0x59: case 0x41: case 0x51: a ^= rb(ea); nz(a); break;
        case 0x69: case 0x65: case 0x75: case 0x6D: case 0x7D: case 0x79: case 0x61: case 0x71: adc(rb(ea)); break;
        case 0xE9: case 0xEB: case 0xE5: case 0xF5: case 0xED: case 0xFD: case 0xF9: case 0xE1: case 0xF1: sbc(rb(ea)); break;
        case 0xC9: case 0xC5: case 0xD5: case 0xCD: case 0xDD: case 0xD9: case 0xC1: case 0xD1: cmp(a, rb(ea)); break;
        case 0xE0: case 0xE4: case 0xEC: cmp(x, rb(ea)); break;
        case 0xC0: case 0xC4: case 0xCC: cmp(y, rb(ea)); break;
        case 0x24: case 0x2C: {
            const uint8_t v = rb(ea);
            p = static_cast<uint8_t>((p & ~(kN | kV | kZ)) | (v & (kN | kV)) | ((a & v) == 0 ? kZ : 0));
            break;
        }

        // Сдвиги и счёт в памяти и в A.
        case 0x0A: a = asl(a); break;
        case 0x4A: a = lsr(a); break;
        case 0x2A: a = rol(a); break;
        case 0x6A: a = ror(a); break;
        case 0x06: case 0x16: case 0x0E: case 0x1E: wb(ea, asl(rb(ea))); break;
        case 0x46: case 0x56: case 0x4E: case 0x5E: wb(ea, lsr(rb(ea))); break;
        case 0x26: case 0x36: case 0x2E: case 0x3E: wb(ea, rol(rb(ea))); break;
        case 0x66: case 0x76: case 0x6E: case 0x7E: wb(ea, ror(rb(ea))); break;
        case 0xE6: case 0xF6: case 0xEE: case 0xFE: { const auto v = static_cast<uint8_t>(rb(ea) + 1u); wb(ea, v); nz(v); break; }
        case 0xC6: case 0xD6: case 0xCE: case 0xDE: { const auto v = static_cast<uint8_t>(rb(ea) - 1u); wb(ea, v); nz(v); break; }
        case 0xE8: ++x; nz(x); break;
        case 0xC8: ++y; nz(y); break;
        case 0xCA: --x; nz(x); break;
        case 0x88: --y; nz(y); break;

        // Переходы.
        case 0x10: branch((p & kN) == 0); break;
        case 0x30: branch((p & kN) != 0); break;
        case 0x50: branch((p & kV) == 0); break;
        case 0x70: branch((p & kV) != 0); break;
        case 0x90: branch((p & kC) == 0); break;
        case 0xB0: branch((p & kC) != 0); break;
        case 0xD0: branch((p & kZ) == 0); break;
        case 0xF0: branch((p & kZ) != 0); break;
        case 0x4C: case 0x6C: pc = ea; break;
        case 0x20: {
            const auto ret = static_cast<uint16_t>(pc - 1u);
            push(static_cast<uint8_t>(ret >> 8));
            push(static_cast<uint8_t>(ret));
            pc = ea;
            break;
        }
        case 0x60: { const uint8_t lo = pull(); pc = static_cast<uint16_t>((lo | pull() << 8) + 1u); break; }
        case 0x40: {
            p = static_cast<uint8_t>((pull() & ~kB) | kU);
            const uint8_t lo = pull();
            pc = static_cast<uint16_t>(lo | pull() << 8);
            break;
        }
        case 0x00:
            ++pc;   // за BRK - байт-заполнитель
            t -= 7; // interrupt считает такты сам
            interrupt(0xFFFE, true);
            break;

        // Флаги.
        case 0x18: p &= static_cast<uint8_t>(~kC); break;
        case 0x38: p |= kC; break;
        case 0x58: p &= static_cast<uint8_t>(~kI); break;
        case 0x78: p |= kI; break;
        case 0xB8: p &= static_cast<uint8_t>(~kV); break;
        case 0xD8: p &= static_cast<uint8_t>(~kD); break;
        case 0xF8: p |= kD; break;

        // Недокументированные: чтение-изменение-запись с действием над A.
        case 0x07: case 0x17: case 0x0F: case 0x1F: case 0x1B: case 0x03: case 0x13: { const uint8_t v = asl(rb(ea)); wb(ea, v); a |= v; nz(a); break; }
        case 0x27: case 0x37: case 0x2F: case 0x3F: case 0x3B: case 0x23: case 0x33: { const uint8_t v = rol(rb(ea)); wb(ea, v); a &= v; nz(a); break; }
        case 0x47: case 0x57: case 0x4F: case 0x5F: case 0x5B: case 0x43: case 0x53: { const uint8_t v = lsr(rb(ea)); wb(ea, v); a ^= v; nz(a); break; }
        case 0x67: case 0x77: case 0x6F: case 0x7F: case 0x7B: case 0x63: case 0x73: { const uint8_t v = ror(rb(ea)); wb(ea, v); adc(v); break; }
        case 0xC7: case 0xD7: case 0xCF: case 0xDF: case 0xDB: case 0xC3: case 0xD3: { const auto v = static_cast<uint8_t>(rb(ea) - 1u); wb(ea, v); cmp(a, v); break; }
        case 0xE7: case 0xF7: case 0xEF: case 0xFF: case 0xFB: case 0xE3: case 0xF3: { const auto v = static_cast<uint8_t>(rb(ea) + 1u); wb(ea, v); sbc(v); break; }
        case 0x87: case 0x97: case 0x8F: case 0x83: wb(ea, static_cast<uint8_t>(a & x)); break;
        case 0xA7: case 0xB7: case 0xAF: case 0xBF: case 0xA3: case 0xB3: a = x = rb(ea); nz(a); break;
        case 0xAB: a = x = static_cast<uint8_t>((a | 0xEE) & rb(ea)); nz(a); break;
        case 0x8B: a = static_cast<uint8_t>((a | 0xEE) & x & rb(ea)); nz(a); break;
        case 0x0B: case 0x2B: a &= rb(ea); nz(a); p = static_cast<uint8_t>((p & ~kC) | (a >> 7)); break;
        case 0x4B: a = lsr(static_cast<uint8_t>(a & rb(ea))); break;
        case 0x6B: {
            a = static_cast<uint8_t>((a & rb(ea)) >> 1 | (p & kC) << 7);
            nz(a);
            p = static_cast<uint8_t>((p & ~(kC | kV)) | ((a >> 6) & 1u) | ((((a >> 6) ^ (a >> 5)) & 1u) != 0 ? kV : 0));
            break;
        }
        case 0xCB: {
            const uint32_t d = static_cast<uint32_t>(a & x) - rb(ea);
            x = static_cast<uint8_t>(d);
            p = static_cast<uint8_t>((p & ~kC) | (d < 0x100 ? kC : 0));
            nz(x);
            break;
        }
        case 0xBB: a = x = s = static_cast<uint8_t>(rb(ea) & s); nz(a); break;
        case 0x9B: s = static_cast<uint8_t>(a & x); wb(ea, static_cast<uint8_t>(s & hi1)); break;
        case 0x93: case 0x9F: wb(ea, static_cast<uint8_t>(a & x & hi1)); break;
        case 0x9E: wb(ea, static_cast<uint8_t>(x & hi1)); break;
        case 0x9C: wb(ea, static_cast<uint8_t>(y & hi1)); break;

        // KIL: процессор встаёт до сброса.
        case 0x02: case 0x12: case 0x22: case 0x32: case 0x42: case 0x52:
        case 0x62: case 0x72: case 0x92: case 0xB2: case 0xD2: case 0xF2: jammed = true; --pc; break;

        // NOP всех длин: адрес уже взят, чтения нет.
        default: break;
    }
    // clang-format on
}

} // namespace soundsinth::cpu
