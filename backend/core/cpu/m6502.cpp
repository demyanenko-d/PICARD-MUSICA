// SPDX-License-Identifier: MIT
#include "core/cpu/m6502.h"

#include <algorithm>

namespace soundsinth::cpu {

namespace {

constexpr uint32_t kInterruptCycles = 7; // NMI, IRQ; у BRK столько же - в kCycles

// Способ адресации команды и флаг добавки такта за переход страницы.
enum : uint8_t { kImp, kImm, kZp, kZpx, kZpy, kAbs, kAbx, kAby, kIzx, kIzy, kRel, kInd };
constexpr uint8_t kCross    = 0x80;
constexpr uint8_t kModeMask = 0x0f;
static_assert(kInd <= kModeMask, "the addressing mode fits under kCross");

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
            return op == 0x82 || op == 0xa2 || op == 0xc2 || op == 0xe2 ? kImm : kImp;
        case 4:
        case 5:
        case 6:
        case 7:
            if (!odd) return kZp;
            return op == 0x96 || op == 0x97 || op == 0xb6 || op == 0xb7 ? kZpy : kZpx;
        case 8:
        case 10:
            return kImp;
        case 9:
        case 11:
            return odd ? kAby : kImm;
        default:
            if (!odd) return op == 0x6c ? kInd : kAbs;
            return op == 0x9e || op == 0x9f || op == 0xbe || op == 0xbf ? kAby : kAbx;
    }
}

constexpr bool cross_of(uint32_t op) {
    if (((op >> 4) & 1u) == 0) return false;
    switch (op & 15u) {
        case 1:
            return op != 0x91;
        case 3:
            return op == 0xb3;
        case 9:
            return op != 0x99;
        case 11:
            return op == 0xbb;
        case 12:
            return op != 0x9c;
        case 13:
            return op != 0x9d;
        case 14:
            return op == 0xbe;
        case 15:
            return op == 0xbf;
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
    s         = 0xff;
    p         = kI | kU;
    jammed    = false;
}

uint16_t M6502::fetch16() {
    const uint16_t lo = fetch();
    return static_cast<uint16_t>(lo | fetch() << 8);
}

void M6502::wb(uint16_t addr, uint8_t v) {
    if (io(addr) || (addr >> 8) >= rom_first) {
        bus.write(bus.self, addr, v);
    } else {
        mem[addr] = v;
        if (port && addr < 2) bus.write(bus.self, addr, v);
    }
}

void M6502::call(uint16_t addr) {
    push16(static_cast<uint16_t>(stop_pc - 1u));
    pc = addr;
}

// Такты не считает: у BRK они в таблице команд, у NMI и IRQ - снаружи.
void M6502::interrupt(uint16_t vector, bool brk) {
    push16(pc);
    push(static_cast<uint8_t>(p | kU | (brk ? kB : 0)));
    p  = static_cast<uint8_t>(p | kI);
    pc = static_cast<uint16_t>(rb(vector) | rb(static_cast<uint16_t>(vector + 1)) << 8);
}

void M6502::nmi() {
    interrupt(0xfffa, false);
    t += kInterruptCycles;
}

void M6502::irq() {
    if ((p & kI) != 0) return;
    interrupt(0xfffe, false);
    t += kInterruptCycles;
}

void M6502::run(uint32_t until) {
    end_ = until;
    while (t < end_) {
        if (irq_line && !jammed) irq();
        if (jammed || (pc == stop_pc && stop_idles)) {
            t = end_;
            return;
        }
        if (pc == stop_pc) return;
        step();
    }
}

void M6502::adc(uint8_t v) {
    const uint32_t c = p & kC;
    if ((p & kD) == 0 || !decimal) {
        const uint32_t r = a + v + c;
        p                = static_cast<uint8_t>((p & ~(kC | kV)) | (r > 0xff ? kC : 0) | ((~(a ^ v) & (a ^ r) & 0x80) != 0 ? kV : 0));
        a                = static_cast<uint8_t>(r);
        nz(a);
        return;
    }
    // NMOS: Z по двоичной сумме, N и V - по сумме после поправки младшей
    // тетрады, C - после старшей.
    uint32_t r = (a & 0x0fu) + (v & 0x0fu) + c;
    if (r > 9) r += 6;
    r                     = (r <= 0x0f ? r & 0x0fu : (r & 0x0fu) + 0x10u) + (a & 0xf0u) + (v & 0xf0u);
    const bool z          = ((a + v + c) & 0xffu) == 0;
    const bool n          = (r & 0x80u) != 0;
    const bool overflowed = ((a ^ r) & 0x80u) != 0 && ((a ^ v) & 0x80u) == 0;
    if ((r & 0x1f0u) > 0x90u) r += 0x60;
    p = static_cast<uint8_t>((p & ~(kC | kV | kN | kZ)) | ((r & 0xff0u) > 0xf0u ? kC : 0) | (overflowed ? kV : 0) | (n ? kN : 0) | (z ? kZ : 0));
    a = static_cast<uint8_t>(r);
}

void M6502::sbc(uint8_t v) {
    const uint32_t borrow = (p & kC) != 0 ? 0u : 1u;
    const uint32_t r      = static_cast<uint32_t>(a) - v - borrow;
    const uint8_t flags   = static_cast<uint8_t>((r < 0x100 ? kC : 0) | (((a ^ v) & (a ^ r) & 0x80) != 0 ? kV : 0));
    uint8_t out           = static_cast<uint8_t>(r);
    if ((p & kD) != 0 && decimal) {
        // NMOS: флаги - по двоичной разности, результат - с поправкой тетрад.
        int32_t lo = static_cast<int32_t>(a & 0x0fu) - static_cast<int32_t>(v & 0x0fu) - static_cast<int32_t>(borrow);
        int32_t hi = static_cast<int32_t>(a >> 4) - static_cast<int32_t>(v >> 4);
        if (lo < 0) {
            lo -= 6;
            --hi;
        }
        if (hi < 0) hi -= 6;
        out = static_cast<uint8_t>((hi << 4) | (lo & 0x0f));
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

// JMP на себя - ждать прерывания: целые витки до конца run разом.
void M6502::jump(uint16_t to) {
    if (to == static_cast<uint16_t>(pc - 3u) && t < end_ && !(irq_line && (p & kI) == 0)) t += (end_ - t + 2u) / 3u * 3u;
    pc = to;
}

void M6502::branch(bool take) {
    const auto off = static_cast<int8_t>(fetch());
    if (!take) return;
    const auto to    = static_cast<uint16_t>(pc + off);
    const bool near  = ((to ^ pc) & 0xff00u) == 0;
    t               += near ? 1u : 2u;
    pc               = to;
    if (off == -3 && near) delay();
}

// Пауза DEX или DEY с BNE или BPL на себя, pc - на её начале: целые витки по
// 5 тактов до выхода или конца run разом.
void M6502::delay() {
    if (t >= end_ || io(pc) || (irq_line && (p & kI) == 0)) return;
    const uint8_t* const code = window[pc / kWindow] + pc % kWindow;
    if (code[0] != 0xca && code[0] != 0x88) return;
    uint8_t& r    = code[0] == 0xca ? x : y;
    uint32_t left = 0; // витков, после которых переход ещё сработает
    if (code[1] == 0xd0) left = static_cast<uint8_t>(r - 1u);
    if (code[1] == 0x10 && r < 0x80) left = r;
    const uint32_t n = std::min(left, (end_ - t) / 5u);
    if (n == 0) return;
    r  = static_cast<uint8_t>(r - n);
    t += 5u * n;
    nz(r);
}

// Команда в регистрах: её байты читаются через bus, каждый в свой такт.
// Второй читает и однобайтная команда.
void M6502::fetch_io() {
    const uint32_t from = t;
    uint32_t n          = 2;
    for (uint32_t i = 0; i < n; ++i) {
        const auto at         = static_cast<uint16_t>(pc + i);
        t                     = from + i + 1u;
        io_code[at % kWindow] = io(at) ? bus.read(bus.self, at) : window[at / kWindow][at % kWindow];
        const uint8_t am      = kModes.m[io_code[pc % kWindow]] & kModeMask;
        if (am == kAbs || am == kAbx || am == kAby || am == kInd) n = 3;
    }
    t = from;
}

// Чтение команды "прочитать, изменить, записать": в регистры прежнее значение
// пишется обратно тактом раньше нового.
uint8_t M6502::rmw(uint16_t addr) {
    if (io_code == nullptr || !io(addr)) return rb(addr);
    t               -= 2;
    const uint8_t v  = bus.read(bus.self, addr);
    ++t;
    bus.write(bus.self, addr, v);
    ++t;
    return v;
}

void M6502::step() {
    if (io_code != nullptr && io(pc)) fetch_io();
    const uint8_t op   = fetch();
    const uint8_t mode = kModes.m[op];
    const uint8_t am   = mode & kModeMask;
    uint16_t ea        = 0;
    bool crossed       = false;
    switch (am) {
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
            ea                  = static_cast<uint16_t>(base + (am == kAbx ? x : y));
            crossed             = ((base ^ ea) & 0xff00u) != 0;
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
            crossed         = ((base ^ ea) & 0xff00u) != 0;
            break;
        }
        case kInd: {
            // Ошибка NMOS: старший байт берётся из той же страницы.
            const uint16_t ptr = fetch16();
            ea                 = static_cast<uint16_t>(rb(ptr) | rb(static_cast<uint16_t>((ptr & 0xff00u) | ((ptr + 1u) & 0xffu))) << 8);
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
        case 0xa9: case 0xa5: case 0xb5: case 0xad: case 0xbd: case 0xb9: case 0xa1: case 0xb1: a = rb(ea); nz(a); break;
        case 0xa2: case 0xa6: case 0xb6: case 0xae: case 0xbe: x = rb(ea); nz(x); break;
        case 0xa0: case 0xa4: case 0xb4: case 0xac: case 0xbc: y = rb(ea); nz(y); break;
        case 0x85: case 0x95: case 0x8d: case 0x9d: case 0x99: case 0x81: case 0x91: wb(ea, a); break;
        case 0x86: case 0x96: case 0x8e: wb(ea, x); break;
        case 0x84: case 0x94: case 0x8c: wb(ea, y); break;
        case 0xaa: x = a; nz(x); break;
        case 0xa8: y = a; nz(y); break;
        case 0x8a: a = x; nz(a); break;
        case 0x98: a = y; nz(a); break;
        case 0xba: x = s; nz(x); break;
        case 0x9a: s = x; break;
        case 0x48: push(a); break;
        case 0x08: push(static_cast<uint8_t>(p | kB | kU)); break;
        case 0x68: a = pull(); nz(a); break;
        case 0x28: p = static_cast<uint8_t>((pull() & ~kB) | kU); break;

        // Арифметика и логика.
        case 0x09: case 0x05: case 0x15: case 0x0d: case 0x1d: case 0x19: case 0x01: case 0x11: a |= rb(ea); nz(a); break;
        case 0x29: case 0x25: case 0x35: case 0x2d: case 0x3d: case 0x39: case 0x21: case 0x31: a &= rb(ea); nz(a); break;
        case 0x49: case 0x45: case 0x55: case 0x4d: case 0x5d: case 0x59: case 0x41: case 0x51: a ^= rb(ea); nz(a); break;
        case 0x69: case 0x65: case 0x75: case 0x6d: case 0x7d: case 0x79: case 0x61: case 0x71: adc(rb(ea)); break;
        case 0xe9: case 0xeb: case 0xe5: case 0xf5: case 0xed: case 0xfd: case 0xf9: case 0xe1: case 0xf1: sbc(rb(ea)); break;
        case 0xc9: case 0xc5: case 0xd5: case 0xcd: case 0xdd: case 0xd9: case 0xc1: case 0xd1: cmp(a, rb(ea)); break;
        case 0xe0: case 0xe4: case 0xec: cmp(x, rb(ea)); break;
        case 0xc0: case 0xc4: case 0xcc: cmp(y, rb(ea)); break;
        case 0x24: case 0x2c: {
            const uint8_t v = rb(ea);
            p = static_cast<uint8_t>((p & ~(kN | kV | kZ)) | (v & (kN | kV)) | ((a & v) == 0 ? kZ : 0));
            break;
        }

        // Сдвиги и счёт в памяти и в A.
        case 0x0a: a = asl(a); break;
        case 0x4a: a = lsr(a); break;
        case 0x2a: a = rol(a); break;
        case 0x6a: a = ror(a); break;
        case 0x06: case 0x16: case 0x0e: case 0x1e: wb(ea, asl(rmw(ea))); break;
        case 0x46: case 0x56: case 0x4e: case 0x5e: wb(ea, lsr(rmw(ea))); break;
        case 0x26: case 0x36: case 0x2e: case 0x3e: wb(ea, rol(rmw(ea))); break;
        case 0x66: case 0x76: case 0x6e: case 0x7e: wb(ea, ror(rmw(ea))); break;
        case 0xe6: case 0xf6: case 0xee: case 0xfe: { const auto v = static_cast<uint8_t>(rmw(ea) + 1u); wb(ea, v); nz(v); break; }
        case 0xc6: case 0xd6: case 0xce: case 0xde: { const auto v = static_cast<uint8_t>(rmw(ea) - 1u); wb(ea, v); nz(v); break; }
        case 0xe8: ++x; nz(x); break;
        case 0xc8: ++y; nz(y); break;
        case 0xca: --x; nz(x); break;
        case 0x88: --y; nz(y); break;

        // Переходы.
        case 0x10: branch((p & kN) == 0); break;
        case 0x30: branch((p & kN) != 0); break;
        case 0x50: branch((p & kV) == 0); break;
        case 0x70: branch((p & kV) != 0); break;
        case 0x90: branch((p & kC) == 0); break;
        case 0xb0: branch((p & kC) != 0); break;
        case 0xd0: branch((p & kZ) == 0); break;
        case 0xf0: branch((p & kZ) != 0); break;
        case 0x4c: jump(ea); break;
        case 0x6c: pc = ea; break;
        case 0x20: push16(static_cast<uint16_t>(pc - 1u)); pc = ea; break;
        case 0x60: pc = static_cast<uint16_t>(pull16() + 1u); break;
        case 0x40: p = static_cast<uint8_t>((pull() & ~kB) | kU); pc = pull16(); break;
        case 0x00:
            ++pc; // за BRK - байт-заполнитель
            interrupt(0xfffe, true);
            break;

        // Флаги.
        case 0x18: p &= static_cast<uint8_t>(~kC); break;
        case 0x38: p |= kC; break;
        case 0x58: p &= static_cast<uint8_t>(~kI); break;
        case 0x78: p |= kI; break;
        case 0xb8: p &= static_cast<uint8_t>(~kV); break;
        case 0xd8: p &= static_cast<uint8_t>(~kD); break;
        case 0xf8: p |= kD; break;

        // Недокументированные: чтение-изменение-запись с действием над A.
        case 0x07: case 0x17: case 0x0f: case 0x1f: case 0x1b: case 0x03: case 0x13: { const uint8_t v = asl(rmw(ea)); wb(ea, v); a |= v; nz(a); break; }
        case 0x27: case 0x37: case 0x2f: case 0x3f: case 0x3b: case 0x23: case 0x33: { const uint8_t v = rol(rmw(ea)); wb(ea, v); a &= v; nz(a); break; }
        case 0x47: case 0x57: case 0x4f: case 0x5f: case 0x5b: case 0x43: case 0x53: { const uint8_t v = lsr(rmw(ea)); wb(ea, v); a ^= v; nz(a); break; }
        case 0x67: case 0x77: case 0x6f: case 0x7f: case 0x7b: case 0x63: case 0x73: { const uint8_t v = ror(rmw(ea)); wb(ea, v); adc(v); break; }
        case 0xc7: case 0xd7: case 0xcf: case 0xdf: case 0xdb: case 0xc3: case 0xd3: { const auto v = static_cast<uint8_t>(rmw(ea) - 1u); wb(ea, v); cmp(a, v); break; }
        case 0xe7: case 0xf7: case 0xef: case 0xff: case 0xfb: case 0xe3: case 0xf3: { const auto v = static_cast<uint8_t>(rmw(ea) + 1u); wb(ea, v); sbc(v); break; }
        case 0x87: case 0x97: case 0x8f: case 0x83: wb(ea, static_cast<uint8_t>(a & x)); break;
        case 0xa7: case 0xb7: case 0xaf: case 0xbf: case 0xa3: case 0xb3: a = x = rb(ea); nz(a); break;
        case 0xab: a = x = static_cast<uint8_t>((a | 0xee) & rb(ea)); nz(a); break;
        case 0x8b: a = static_cast<uint8_t>((a | 0xee) & x & rb(ea)); nz(a); break;
        case 0x0b: case 0x2b: a &= rb(ea); nz(a); p = static_cast<uint8_t>((p & ~kC) | (a >> 7)); break;
        case 0x4b: a = lsr(static_cast<uint8_t>(a & rb(ea))); break;
        case 0x6b: {
            a = static_cast<uint8_t>((a & rb(ea)) >> 1 | (p & kC) << 7);
            nz(a);
            p = static_cast<uint8_t>((p & ~(kC | kV)) | ((a >> 6) & 1u) | ((((a >> 6) ^ (a >> 5)) & 1u) != 0 ? kV : 0));
            break;
        }
        case 0xcb: {
            const uint32_t d = static_cast<uint32_t>(a & x) - rb(ea);
            x = static_cast<uint8_t>(d);
            p = static_cast<uint8_t>((p & ~kC) | (d < 0x100 ? kC : 0));
            nz(x);
            break;
        }
        case 0xbb: a = x = s = static_cast<uint8_t>(rb(ea) & s); nz(a); break;
        case 0x9b: s = static_cast<uint8_t>(a & x); wb(ea, static_cast<uint8_t>(s & hi1)); break;
        case 0x93: case 0x9f: wb(ea, static_cast<uint8_t>(a & x & hi1)); break;
        case 0x9e: wb(ea, static_cast<uint8_t>(x & hi1)); break;
        case 0x9c: wb(ea, static_cast<uint8_t>(y & hi1)); break;

        // KIL: процессор встаёт до сброса.
        case 0x02: case 0x12: case 0x22: case 0x32: case 0x42: case 0x52:
        case 0x62: case 0x72: case 0x92: case 0xb2: case 0xd2: case 0xf2: jammed = true; --pc; break;

        // NOP всех длин: адрес уже взят, чтения нет.
        default: break;
    }
    // clang-format on
}

} // namespace soundsinth::cpu
