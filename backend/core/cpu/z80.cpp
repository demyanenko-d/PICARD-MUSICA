// SPDX-License-Identifier: MIT
#include "core/cpu/z80.h"

#include <utility>

#include "platform/compiler.h"
#include "platform/hot_path.h"

// Ядро исполняется из окна сменного кода: в SRAM оно лежит, только пока
// играет .ay или KSS.
namespace soundsinth::cpu {

namespace {

constexpr uint8_t kS = 0x80, kZ = 0x40, kY = 0x20, kH = 0x10, kX = 0x08, kP = 0x04, kN = 0x02, kC = 0x01;

// Флаги S, Z, Y, X по значению; szxyp - с чётностью в P.
struct Tables {
    uint8_t szxy[256]  = {};
    uint8_t szxyp[256] = {};
    constexpr Tables() {
        for (uint32_t v = 0; v < 256; ++v) {
            uint32_t ones = 0;
            for (uint32_t b = v; b != 0; b >>= 1) {
                ones += b & 1u;
            }
            szxy[v]  = static_cast<uint8_t>((v & (kS | kY | kX)) | (v == 0 ? kZ : 0));
            szxyp[v] = static_cast<uint8_t>(szxy[v] | ((ones & 1u) == 0 ? kP : 0));
        }
    }
};
SOUNDSINTH_HOT_SWAP("z80_tables")
constexpr Tables kT{};

// Такты команд без префикса; переходы по условию - без добавки за переход,
// CB, DD, ED, FD считаются отдельно.
SOUNDSINTH_HOT_SWAP("z80_tables")
constexpr uint8_t kCycles[256] = {
    4, 10, 7,  6,  4,  4,  7,  4,  4,  11, 7,  6,  4,  4,  7, 4,  // 00
    8, 10, 7,  6,  4,  4,  7,  4,  12, 11, 7,  6,  4,  4,  7, 4,  // 10
    7, 10, 16, 6,  4,  4,  7,  4,  7,  11, 16, 6,  4,  4,  7, 4,  // 20
    7, 10, 13, 6,  11, 11, 10, 4,  7,  11, 13, 6,  4,  4,  7, 4,  // 30
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // 40
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // 50
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // 60
    7, 7,  7,  7,  7,  7,  4,  7,  4,  4,  4,  4,  4,  4,  7, 4,  // 70
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // 80
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // 90
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // A0
    4, 4,  4,  4,  4,  4,  7,  4,  4,  4,  4,  4,  4,  4,  7, 4,  // B0
    5, 10, 10, 10, 10, 11, 7,  11, 5,  10, 10, 0,  10, 17, 7, 11, // C0
    5, 10, 10, 11, 10, 11, 7,  11, 5,  4,  10, 11, 10, 0,  7, 11, // D0
    5, 10, 10, 19, 10, 11, 7,  11, 5,  4,  10, 4,  10, 0,  7, 11, // E0
    5, 10, 10, 4,  10, 11, 7,  11, 5,  6,  10, 4,  10, 0,  7, 11, // F0
};

// Режим IM по разрядам 4-3 команды ED: 0 и 1 (недокументированная) - IM 0.
constexpr uint8_t kImMode[4] = {0, 0, 1, 2};

uint8_t hi(uint16_t v) {
    return static_cast<uint8_t>(v >> 8);
}
uint8_t lo(uint16_t v) {
    return static_cast<uint8_t>(v);
}

} // namespace

void Z80::reset() {
    const Z80Wiring wiring         = *this;
    *this                          = Z80();
    static_cast<Z80Wiring&>(*this) = wiring;
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::wb(uint16_t addr, uint8_t v) {
    const uint32_t p = addr >> kPageBits;
    if (wr[p] != nullptr) wr[p][addr & ((1u << kPageBits) - 1u)] = v;
    if ((hook >> p & 1u) != 0) bus.write(bus.self, addr, v);
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::ww(uint16_t addr, uint16_t v) {
    wb(addr, lo(v));
    wb(static_cast<uint16_t>(addr + 1), hi(v));
}

SOUNDSINTH_HOT_SWAP("z80")
uint16_t Z80::fetch16() {
    const uint16_t v = rw(pc);
    pc               = static_cast<uint16_t>(pc + 2);
    return v;
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::push(uint16_t v) {
    // Старший байт первым, как у Z80.
    sp = static_cast<uint16_t>(sp - 1);
    wb(sp, hi(v));
    sp = static_cast<uint16_t>(sp - 1);
    wb(sp, lo(v));
}

SOUNDSINTH_HOT_SWAP("z80")
uint16_t Z80::pop() {
    const uint16_t v = rw(sp);
    sp               = static_cast<uint16_t>(sp + 2);
    return v;
}

void Z80::take_interrupt() {
    halted    = false;
    iff1      = false;
    iff2      = false;
    int_until = 0;
    ++m1_;
    push(pc);
    if (im == 2) {
        pc  = rw(static_cast<uint16_t>(i << 8 | 0xff));
        t  += 19;
    } else {
        pc  = 0x38; // IM 0 исполняет 0xFF с шины - RST 38h
        t  += 13;
    }
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::run(uint32_t until) {
    while (t < until) {
        if (pc == stop_pc) {
            t = until;
            return;
        }
        if (t < int_until && iff1 && !ei_delay_) {
            take_interrupt();
            continue;
        }
        if (halted) {
            const uint32_t n  = (until - t + 3u) / 4u;
            t                += 4u * n;
            m1_              += n;
            continue;
        }
        ei_delay_ = false;
        step();
    }
}

SOUNDSINTH_HOT_SWAP("z80")
uint8_t& Z80::reg8(uint32_t n, uint32_t idx) {
    switch (n) {
        case 0:
            return b;
        case 1:
            return c;
        case 2:
            return d;
        case 3:
            return e;
        case 4:
            return idx == kHl ? h : reinterpret_cast<uint8_t*>(&index(idx))[1];
        case 5:
            return idx == kHl ? l : reinterpret_cast<uint8_t*>(&index(idx))[0];
        default:
            return a;
    }
}

SOUNDSINTH_HOT_SWAP("z80")
uint16_t Z80::pair(uint32_t n, uint32_t idx) const {
    switch (n) {
        case kBc:
            return static_cast<uint16_t>(b << 8 | c);
        case kDe:
            return static_cast<uint16_t>(d << 8 | e);
        case kHlPair:
            return idx == kHl ? hl() : idx == kIx ? ix : iy;
        default:
            return sp;
    }
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::set_pair(uint32_t n, uint32_t idx, uint16_t v) {
    switch (n) {
        case kBc:
            b = hi(v);
            c = lo(v);
            return;
        case kDe:
            d = hi(v);
            e = lo(v);
            return;
        case kHlPair:
            if (idx == kHl) {
                h = hi(v);
                l = lo(v);
            } else {
                index(idx) = v;
            }
            return;
        default:
            sp = v;
            return;
    }
}

SOUNDSINTH_HOT_SWAP("z80")
SOUNDSINTH_NOINLINE void Z80::alu(Alu op, uint8_t v) {
    uint32_t res = 0;
    switch (op) {
        case kAluAdd:
        case kAluAdc:
            res = a + v + (op == kAluAdc ? (f & kC) : 0u);
            f   = static_cast<uint8_t>(kT.szxy[res & 0xff] | ((a ^ v ^ res) & kH) | (((a ^ ~v) & (a ^ res) & 0x80) != 0 ? kP : 0) | (res >> 8 & kC));
            a   = static_cast<uint8_t>(res);
            return;
        case kAluSub:
        case kAluSbc:
        case kAluCp:
            res = a - v - (op == kAluSbc ? (f & kC) : 0u);
            f   = static_cast<uint8_t>((op == kAluCp ? (kT.szxy[res & 0xff] & (kS | kZ)) | (v & (kX | kY)) : kT.szxy[res & 0xff]) | kN | ((a ^ v ^ res) & kH) |
                                       (((a ^ v) & (a ^ res) & 0x80) != 0 ? kP : 0) | (res >> 8 & kC));
            if (op != kAluCp) a = static_cast<uint8_t>(res);
            return;
        case kAluAnd:
            a &= v;
            f  = static_cast<uint8_t>(kT.szxyp[a] | kH);
            return;
        case kAluXor:
            a ^= v;
            f  = kT.szxyp[a];
            return;
        case kAluOr:
        default: // op - 3 разряда команды, других значений нет
            a |= v;
            f  = kT.szxyp[a];
            return;
    }
}

SOUNDSINTH_HOT_SWAP("z80")
uint8_t Z80::inc8(uint8_t v) {
    const uint8_t res = static_cast<uint8_t>(v + 1);
    f                 = static_cast<uint8_t>((f & kC) | kT.szxy[res] | ((res & 0x0f) == 0 ? kH : 0) | (res == 0x80 ? kP : 0));
    return res;
}

SOUNDSINTH_HOT_SWAP("z80")
uint8_t Z80::dec8(uint8_t v) {
    const uint8_t res = static_cast<uint8_t>(v - 1);
    f                 = static_cast<uint8_t>((f & kC) | kN | kT.szxy[res] | ((res & 0x0f) == 0x0f ? kH : 0) | (res == 0x7f ? kP : 0));
    return res;
}

uint8_t Z80::rot(uint32_t op, uint8_t v) {
    uint32_t res = 0, cy = 0;
    switch (op) {
        case 0: // RLC
            cy  = v >> 7;
            res = v << 1 | cy;
            break;
        case 1: // RRC
            cy  = v & 1u;
            res = v >> 1 | cy << 7;
            break;
        case 2: // RL
            cy  = v >> 7;
            res = v << 1 | (f & kC);
            break;
        case 3: // RR
            cy  = v & 1u;
            res = v >> 1 | (f & kC) << 7;
            break;
        case 4: // SLA
            cy  = v >> 7;
            res = v << 1;
            break;
        case 5: // SRA
            cy  = v & 1u;
            res = v >> 1 | (v & 0x80);
            break;
        case 6: // SLL
            cy  = v >> 7;
            res = v << 1 | 1u;
            break;
        default: // SRL
            cy  = v & 1u;
            res = v >> 1;
            break;
    }
    const uint8_t out = static_cast<uint8_t>(res);
    f                 = static_cast<uint8_t>(kT.szxyp[out] | cy);
    return out;
}

SOUNDSINTH_HOT_SWAP("z80")
bool Z80::cond(uint32_t n) const {
    switch (n) {
        case 0:
            return (f & kZ) == 0;
        case 1:
            return (f & kZ) != 0;
        case 2:
            return (f & kC) == 0;
        case 3:
            return (f & kC) != 0;
        case 4:
            return (f & kP) == 0;
        case 5:
            return (f & kP) != 0;
        case 6:
            return (f & kS) == 0;
        default:
            return (f & kS) != 0;
    }
}

uint16_t Z80::add16(uint16_t x, uint16_t y) {
    const uint32_t res = static_cast<uint32_t>(x) + y;
    f                  = static_cast<uint8_t>((f & (kS | kZ | kP)) | (res >> 8 & (kX | kY)) | ((x ^ y ^ res) >> 8 & kH) | (res >> 16 & kC));
    return static_cast<uint16_t>(res);
}

void Z80::adc16(uint16_t v) {
    const uint32_t x = hl(), res = x + v + (f & kC);
    f = static_cast<uint8_t>((res >> 8 & (kS | kX | kY)) | ((res & 0xffff) == 0 ? kZ : 0) | ((x ^ v ^ res) >> 8 & kH) |
                             ((~(x ^ v) & (x ^ res) & 0x8000) != 0 ? kP : 0) | (res >> 16 & kC));
    h = static_cast<uint8_t>(res >> 8);
    l = static_cast<uint8_t>(res);
}

void Z80::sbc16(uint16_t v) {
    const uint32_t x = hl(), res = x - v - (f & kC);
    f = static_cast<uint8_t>(kN | (res >> 8 & (kS | kX | kY)) | ((res & 0xffff) == 0 ? kZ : 0) | ((x ^ v ^ res) >> 8 & kH) |
                             (((x ^ v) & (x ^ res) & 0x8000) != 0 ? kP : 0) | (res >> 16 & kC));
    h = static_cast<uint8_t>(res >> 8);
    l = static_cast<uint8_t>(res);
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::step() {
    uint8_t op = fetch();
    ++m1_;
    uint32_t idx = kHl;
    while (op == 0xdd || op == 0xfd) {
        idx  = op == 0xdd ? kIx : kIy;
        t   += 4;
        op   = fetch();
        ++m1_;
    }
    if (op == 0xcb) {
        if (idx != kHl) {
            const uint16_t addr = static_cast<uint16_t>(index(idx) + static_cast<int8_t>(fetch()));
            exec_cb(addr, true, fetch());
        } else {
            ++m1_;
            exec_cb(hl(), false, fetch());
        }
    } else if (op == 0xed) {
        ++m1_;
        exec_ed(fetch());
    } else if (idx == kHl) {
        exec0(op);
    } else {
        exec(op, idx);
    }
}

// Команды без префикса: частые - здесь, регистры по имени; прочие - в
// общий exec.
SOUNDSINTH_HOT_SWAP("z80")
void Z80::exec0(uint8_t op) {
    switch (op) {
        case 0x40:
            b  = b;
            t += 4;
            return;
        case 0x41:
            b  = c;
            t += 4;
            return;
        case 0x42:
            b  = d;
            t += 4;
            return;
        case 0x43:
            b  = e;
            t += 4;
            return;
        case 0x44:
            b  = h;
            t += 4;
            return;
        case 0x45:
            b  = l;
            t += 4;
            return;
        case 0x47:
            b  = a;
            t += 4;
            return;
        case 0x46:
            b  = rb(hl());
            t += 7;
            return;
        case 0x70:
            wb(hl(), b);
            t += 7;
            return;
        case 0x48:
            c  = b;
            t += 4;
            return;
        case 0x49:
            c  = c;
            t += 4;
            return;
        case 0x4a:
            c  = d;
            t += 4;
            return;
        case 0x4b:
            c  = e;
            t += 4;
            return;
        case 0x4c:
            c  = h;
            t += 4;
            return;
        case 0x4d:
            c  = l;
            t += 4;
            return;
        case 0x4f:
            c  = a;
            t += 4;
            return;
        case 0x4e:
            c  = rb(hl());
            t += 7;
            return;
        case 0x71:
            wb(hl(), c);
            t += 7;
            return;
        case 0x50:
            d  = b;
            t += 4;
            return;
        case 0x51:
            d  = c;
            t += 4;
            return;
        case 0x52:
            d  = d;
            t += 4;
            return;
        case 0x53:
            d  = e;
            t += 4;
            return;
        case 0x54:
            d  = h;
            t += 4;
            return;
        case 0x55:
            d  = l;
            t += 4;
            return;
        case 0x57:
            d  = a;
            t += 4;
            return;
        case 0x56:
            d  = rb(hl());
            t += 7;
            return;
        case 0x72:
            wb(hl(), d);
            t += 7;
            return;
        case 0x58:
            e  = b;
            t += 4;
            return;
        case 0x59:
            e  = c;
            t += 4;
            return;
        case 0x5a:
            e  = d;
            t += 4;
            return;
        case 0x5b:
            e  = e;
            t += 4;
            return;
        case 0x5c:
            e  = h;
            t += 4;
            return;
        case 0x5d:
            e  = l;
            t += 4;
            return;
        case 0x5f:
            e  = a;
            t += 4;
            return;
        case 0x5e:
            e  = rb(hl());
            t += 7;
            return;
        case 0x73:
            wb(hl(), e);
            t += 7;
            return;
        case 0x60:
            h  = b;
            t += 4;
            return;
        case 0x61:
            h  = c;
            t += 4;
            return;
        case 0x62:
            h  = d;
            t += 4;
            return;
        case 0x63:
            h  = e;
            t += 4;
            return;
        case 0x64:
            h  = h;
            t += 4;
            return;
        case 0x65:
            h  = l;
            t += 4;
            return;
        case 0x67:
            h  = a;
            t += 4;
            return;
        case 0x66:
            h  = rb(hl());
            t += 7;
            return;
        case 0x74:
            wb(hl(), h);
            t += 7;
            return;
        case 0x68:
            l  = b;
            t += 4;
            return;
        case 0x69:
            l  = c;
            t += 4;
            return;
        case 0x6a:
            l  = d;
            t += 4;
            return;
        case 0x6b:
            l  = e;
            t += 4;
            return;
        case 0x6c:
            l  = h;
            t += 4;
            return;
        case 0x6d:
            l  = l;
            t += 4;
            return;
        case 0x6f:
            l  = a;
            t += 4;
            return;
        case 0x6e:
            l  = rb(hl());
            t += 7;
            return;
        case 0x75:
            wb(hl(), l);
            t += 7;
            return;
        case 0x78:
            a  = b;
            t += 4;
            return;
        case 0x79:
            a  = c;
            t += 4;
            return;
        case 0x7a:
            a  = d;
            t += 4;
            return;
        case 0x7b:
            a  = e;
            t += 4;
            return;
        case 0x7c:
            a  = h;
            t += 4;
            return;
        case 0x7d:
            a  = l;
            t += 4;
            return;
        case 0x7f:
            a  = a;
            t += 4;
            return;
        case 0x7e:
            a  = rb(hl());
            t += 7;
            return;
        case 0x77:
            wb(hl(), a);
            t += 7;
            return;
        case 0x76:
            halted  = true;
            t      += 4;
            return;
        case 0x80:
            alu(kAluAdd, b);
            t += 4;
            return;
        case 0x81:
            alu(kAluAdd, c);
            t += 4;
            return;
        case 0x82:
            alu(kAluAdd, d);
            t += 4;
            return;
        case 0x83:
            alu(kAluAdd, e);
            t += 4;
            return;
        case 0x84:
            alu(kAluAdd, h);
            t += 4;
            return;
        case 0x85:
            alu(kAluAdd, l);
            t += 4;
            return;
        case 0x87:
            alu(kAluAdd, a);
            t += 4;
            return;
        case 0x86:
            alu(kAluAdd, rb(hl()));
            t += 7;
            return;
        case 0x88:
            alu(kAluAdc, b);
            t += 4;
            return;
        case 0x89:
            alu(kAluAdc, c);
            t += 4;
            return;
        case 0x8a:
            alu(kAluAdc, d);
            t += 4;
            return;
        case 0x8b:
            alu(kAluAdc, e);
            t += 4;
            return;
        case 0x8c:
            alu(kAluAdc, h);
            t += 4;
            return;
        case 0x8d:
            alu(kAluAdc, l);
            t += 4;
            return;
        case 0x8f:
            alu(kAluAdc, a);
            t += 4;
            return;
        case 0x8e:
            alu(kAluAdc, rb(hl()));
            t += 7;
            return;
        case 0x90:
            alu(kAluSub, b);
            t += 4;
            return;
        case 0x91:
            alu(kAluSub, c);
            t += 4;
            return;
        case 0x92:
            alu(kAluSub, d);
            t += 4;
            return;
        case 0x93:
            alu(kAluSub, e);
            t += 4;
            return;
        case 0x94:
            alu(kAluSub, h);
            t += 4;
            return;
        case 0x95:
            alu(kAluSub, l);
            t += 4;
            return;
        case 0x97:
            alu(kAluSub, a);
            t += 4;
            return;
        case 0x96:
            alu(kAluSub, rb(hl()));
            t += 7;
            return;
        case 0x98:
            alu(kAluSbc, b);
            t += 4;
            return;
        case 0x99:
            alu(kAluSbc, c);
            t += 4;
            return;
        case 0x9a:
            alu(kAluSbc, d);
            t += 4;
            return;
        case 0x9b:
            alu(kAluSbc, e);
            t += 4;
            return;
        case 0x9c:
            alu(kAluSbc, h);
            t += 4;
            return;
        case 0x9d:
            alu(kAluSbc, l);
            t += 4;
            return;
        case 0x9f:
            alu(kAluSbc, a);
            t += 4;
            return;
        case 0x9e:
            alu(kAluSbc, rb(hl()));
            t += 7;
            return;
        case 0xa0:
            alu(kAluAnd, b);
            t += 4;
            return;
        case 0xa1:
            alu(kAluAnd, c);
            t += 4;
            return;
        case 0xa2:
            alu(kAluAnd, d);
            t += 4;
            return;
        case 0xa3:
            alu(kAluAnd, e);
            t += 4;
            return;
        case 0xa4:
            alu(kAluAnd, h);
            t += 4;
            return;
        case 0xa5:
            alu(kAluAnd, l);
            t += 4;
            return;
        case 0xa7:
            alu(kAluAnd, a);
            t += 4;
            return;
        case 0xa6:
            alu(kAluAnd, rb(hl()));
            t += 7;
            return;
        case 0xa8:
            alu(kAluXor, b);
            t += 4;
            return;
        case 0xa9:
            alu(kAluXor, c);
            t += 4;
            return;
        case 0xaa:
            alu(kAluXor, d);
            t += 4;
            return;
        case 0xab:
            alu(kAluXor, e);
            t += 4;
            return;
        case 0xac:
            alu(kAluXor, h);
            t += 4;
            return;
        case 0xad:
            alu(kAluXor, l);
            t += 4;
            return;
        case 0xaf:
            alu(kAluXor, a);
            t += 4;
            return;
        case 0xae:
            alu(kAluXor, rb(hl()));
            t += 7;
            return;
        case 0xb0:
            alu(kAluOr, b);
            t += 4;
            return;
        case 0xb1:
            alu(kAluOr, c);
            t += 4;
            return;
        case 0xb2:
            alu(kAluOr, d);
            t += 4;
            return;
        case 0xb3:
            alu(kAluOr, e);
            t += 4;
            return;
        case 0xb4:
            alu(kAluOr, h);
            t += 4;
            return;
        case 0xb5:
            alu(kAluOr, l);
            t += 4;
            return;
        case 0xb7:
            alu(kAluOr, a);
            t += 4;
            return;
        case 0xb6:
            alu(kAluOr, rb(hl()));
            t += 7;
            return;
        case 0xb8:
            alu(kAluCp, b);
            t += 4;
            return;
        case 0xb9:
            alu(kAluCp, c);
            t += 4;
            return;
        case 0xba:
            alu(kAluCp, d);
            t += 4;
            return;
        case 0xbb:
            alu(kAluCp, e);
            t += 4;
            return;
        case 0xbc:
            alu(kAluCp, h);
            t += 4;
            return;
        case 0xbd:
            alu(kAluCp, l);
            t += 4;
            return;
        case 0xbf:
            alu(kAluCp, a);
            t += 4;
            return;
        case 0xbe:
            alu(kAluCp, rb(hl()));
            t += 7;
            return;
        case 0x04:
            b  = inc8(b);
            t += 4;
            return;
        case 0x05:
            b  = dec8(b);
            t += 4;
            return;
        case 0x06:
            b  = fetch();
            t += 7;
            return;
        case 0x0c:
            c  = inc8(c);
            t += 4;
            return;
        case 0x0d:
            c  = dec8(c);
            t += 4;
            return;
        case 0x0e:
            c  = fetch();
            t += 7;
            return;
        case 0x14:
            d  = inc8(d);
            t += 4;
            return;
        case 0x15:
            d  = dec8(d);
            t += 4;
            return;
        case 0x16:
            d  = fetch();
            t += 7;
            return;
        case 0x1c:
            e  = inc8(e);
            t += 4;
            return;
        case 0x1d:
            e  = dec8(e);
            t += 4;
            return;
        case 0x1e:
            e  = fetch();
            t += 7;
            return;
        case 0x24:
            h  = inc8(h);
            t += 4;
            return;
        case 0x25:
            h  = dec8(h);
            t += 4;
            return;
        case 0x26:
            h  = fetch();
            t += 7;
            return;
        case 0x2c:
            l  = inc8(l);
            t += 4;
            return;
        case 0x2d:
            l  = dec8(l);
            t += 4;
            return;
        case 0x2e:
            l  = fetch();
            t += 7;
            return;
        case 0x3c:
            a  = inc8(a);
            t += 4;
            return;
        case 0x3d:
            a  = dec8(a);
            t += 4;
            return;
        case 0x3e:
            a  = fetch();
            t += 7;
            return;
        default:
            exec(op, 0);
            return;
    }
}

SOUNDSINTH_HOT_SWAP("z80")
void Z80::exec(uint8_t op, uint32_t idx) {
    t += kCycles[op];
    // Адрес операнда в памяти: (HL) или (IX+d) - смещение d читается из
    // команды (PC сдвигается), extra - добавка тактов за него.
    auto operand_addr_fetch = [this, idx](uint32_t extra) {
        if (idx == kHl) return hl();
        t += extra;
        return static_cast<uint16_t>(index(idx) + static_cast<int8_t>(fetch()));
    };
    if (op >= 0x40 && op < 0x80) {
        if (op == 0x76) {
            halted = true;
            return;
        }
        const uint32_t dst = op >> 3 & 7u, src = op & 7u;
        if (src == 6) {
            const uint16_t at = operand_addr_fetch(8);
            reg8(dst, 0)      = rb(at);
        } else if (dst == 6) {
            const uint16_t at = operand_addr_fetch(8);
            wb(at, reg8(src, 0));
        } else {
            reg8(dst, idx) = reg8(src, idx);
        }
        return;
    }
    if (op >= 0x80 && op < 0xc0) {
        const uint32_t src = op & 7u;
        const uint8_t v    = src == 6 ? rb(operand_addr_fetch(8)) : reg8(src, idx);
        alu(static_cast<Alu>(op >> 3 & 7u), v);
        return;
    }
    const uint32_t y = op >> 3 & 7u, p = op >> 4 & 3u;
    switch (op) {
        case 0x00:
            return;
        case 0x01:
        case 0x11:
        case 0x21:
        case 0x31:
            set_pair(p, idx, fetch16());
            return;
        case 0x02:
            wb(pair(kBc, kHl), a);
            return;
        case 0x12:
            wb(pair(kDe, kHl), a);
            return;
        case 0x0a:
            a = rb(pair(kBc, kHl));
            return;
        case 0x1a:
            a = rb(pair(kDe, kHl));
            return;
        case 0x22:
            ww(fetch16(), pair(kHlPair, idx));
            return;
        case 0x2a:
            set_pair(kHlPair, idx, rw(fetch16()));
            return;
        case 0x32:
            wb(fetch16(), a);
            return;
        case 0x3a:
            a = rb(fetch16());
            return;
        case 0x03:
        case 0x13:
        case 0x23:
        case 0x33:
            set_pair(p, idx, static_cast<uint16_t>(pair(p, idx) + 1));
            return;
        case 0x0b:
        case 0x1b:
        case 0x2b:
        case 0x3b:
            set_pair(p, idx, static_cast<uint16_t>(pair(p, idx) - 1));
            return;
        case 0x04:
        case 0x0c:
        case 0x14:
        case 0x1c:
        case 0x24:
        case 0x2c:
        case 0x3c:
            reg8(y, idx) = inc8(reg8(y, idx));
            return;
        case 0x34: {
            const uint16_t at = operand_addr_fetch(8);
            wb(at, inc8(rb(at)));
            return;
        }
        case 0x05:
        case 0x0d:
        case 0x15:
        case 0x1d:
        case 0x25:
        case 0x2d:
        case 0x3d:
            reg8(y, idx) = dec8(reg8(y, idx));
            return;
        case 0x35: {
            const uint16_t at = operand_addr_fetch(8);
            wb(at, dec8(rb(at)));
            return;
        }
        case 0x06:
        case 0x0e:
        case 0x16:
        case 0x1e:
        case 0x26:
        case 0x2e:
        case 0x3e:
            reg8(y, idx) = fetch();
            return;
        case 0x36: {
            const uint16_t at = operand_addr_fetch(5);
            wb(at, fetch());
            return;
        }
        case 0x07:
            a = static_cast<uint8_t>(a << 1 | a >> 7);
            f = static_cast<uint8_t>((f & (kS | kZ | kP)) | (a & (kX | kY | kC)));
            return;
        case 0x0f:
            f = static_cast<uint8_t>((f & (kS | kZ | kP)) | (a & kC));
            a = static_cast<uint8_t>(a >> 1 | a << 7);
            f = static_cast<uint8_t>(f | (a & (kX | kY)));
            return;
        case 0x17: {
            const uint8_t cy = a >> 7;
            a                = static_cast<uint8_t>(a << 1 | (f & kC));
            f                = static_cast<uint8_t>((f & (kS | kZ | kP)) | (a & (kX | kY)) | cy);
            return;
        }
        case 0x1f: {
            const uint8_t cy = a & 1u;
            a                = static_cast<uint8_t>(a >> 1 | (f & kC) << 7);
            f                = static_cast<uint8_t>((f & (kS | kZ | kP)) | (a & (kX | kY)) | cy);
            return;
        }
        case 0x08: {
            std::swap(a, a2);
            std::swap(f, f2);
            return;
        }
        case 0x09:
        case 0x19:
        case 0x29:
        case 0x39:
            set_pair(kHlPair, idx, add16(pair(kHlPair, idx), pair(p, idx)));
            return;
        case 0x10: {
            const int8_t off = static_cast<int8_t>(fetch());
            if (--b != 0) {
                pc  = static_cast<uint16_t>(pc + off);
                t  += 5;
            }
            return;
        }
        case 0x18: {
            const int8_t off = static_cast<int8_t>(fetch());
            pc               = static_cast<uint16_t>(pc + off);
            return;
        }
        case 0x20:
        case 0x28:
        case 0x30:
        case 0x38: {
            const int8_t off = static_cast<int8_t>(fetch());
            if (cond(y - 4)) {
                pc  = static_cast<uint16_t>(pc + off);
                t  += 5;
            }
            return;
        }
        case 0x27: {
            uint8_t corr = 0;
            bool cy      = (f & kC) != 0;
            if ((f & kH) != 0 || (a & 0x0f) > 9) corr |= 0x06;
            if (cy || a > 0x99) {
                corr |= 0x60;
                cy    = true;
            }
            bool half = false;
            if ((f & kN) != 0) {
                half = (f & kH) != 0 && (a & 0x0f) < 6;
                a    = static_cast<uint8_t>(a - corr);
            } else {
                half = (a & 0x0f) > 9;
                a    = static_cast<uint8_t>(a + corr);
            }
            f = static_cast<uint8_t>(kT.szxyp[a] | (half ? kH : 0) | (f & kN) | (cy ? kC : 0));
            return;
        }
        case 0x2f:
            a = static_cast<uint8_t>(~a);
            f = static_cast<uint8_t>((f & (kS | kZ | kP | kC)) | kH | kN | (a & (kX | kY)));
            return;
        case 0x37:
            f = static_cast<uint8_t>((f & (kS | kZ | kP)) | kC | (a & (kX | kY)));
            return;
        case 0x3f:
            f = static_cast<uint8_t>(((f & (kS | kZ | kP | kC)) | ((f & kC) << 4) | (a & (kX | kY))) ^ kC);
            return;
        case 0xc0:
        case 0xc8:
        case 0xd0:
        case 0xd8:
        case 0xe0:
        case 0xe8:
        case 0xf0:
        case 0xf8:
            if (cond(y)) {
                pc  = pop();
                t  += 6;
            }
            return;
        case 0xc1:
        case 0xd1:
        case 0xe1:
            set_pair(p, idx, pop());
            return;
        case 0xf1: {
            const uint16_t v = pop();
            a                = hi(v);
            f                = lo(v);
            return;
        }
        case 0xc2:
        case 0xca:
        case 0xd2:
        case 0xda:
        case 0xe2:
        case 0xea:
        case 0xf2:
        case 0xfa: {
            const uint16_t to = fetch16();
            if (cond(y)) pc = to;
            return;
        }
        case 0xc3:
            pc = fetch16();
            return;
        case 0xc4:
        case 0xcc:
        case 0xd4:
        case 0xdc:
        case 0xe4:
        case 0xec:
        case 0xf4:
        case 0xfc: {
            const uint16_t to = fetch16();
            if (cond(y)) {
                push(pc);
                pc  = to;
                t  += 7;
            }
            return;
        }
        case 0xc5:
        case 0xd5:
        case 0xe5:
            push(pair(p, idx));
            return;
        case 0xf5:
            push(static_cast<uint16_t>(a << 8 | f));
            return;
        case 0xc6:
        case 0xce:
        case 0xd6:
        case 0xde:
        case 0xe6:
        case 0xee:
        case 0xf6:
        case 0xfe:
            alu(static_cast<Alu>(y), fetch());
            return;
        case 0xc7:
        case 0xcf:
        case 0xd7:
        case 0xdf:
        case 0xe7:
        case 0xef:
        case 0xf7:
        case 0xff:
            push(pc);
            pc = static_cast<uint16_t>(op & 0x38);
            return;
        case 0xc9:
            pc = pop();
            return;
        case 0xcd: {
            const uint16_t to = fetch16();
            push(pc);
            pc = to;
            return;
        }
        case 0xd3: {
            const uint8_t n = fetch();
            bus.out(bus.self, static_cast<uint16_t>(a << 8 | n), a);
            return;
        }
        case 0xdb: {
            const uint8_t n = fetch();
            a               = bus.in(bus.self, static_cast<uint16_t>(a << 8 | n));
            return;
        }
        case 0xd9: {
            std::swap(b, b2);
            std::swap(c, c2);
            std::swap(d, d2);
            std::swap(e, e2);
            std::swap(h, h2);
            std::swap(l, l2);
            return;
        }
        case 0xe3: {
            const uint16_t v = rw(sp);
            ww(sp, pair(kHlPair, idx));
            set_pair(kHlPair, idx, v);
            return;
        }
        case 0xe9:
            pc = pair(kHlPair, idx);
            return;
        case 0xeb: {
            std::swap(d, h);
            std::swap(e, l);
            return;
        }
        case 0xf3:
            iff1 = iff2 = false;
            return;
        case 0xf9:
            sp = pair(kHlPair, idx);
            return;
        case 0xfb:
            iff1 = iff2 = true;
            ei_delay_   = true;
            return;
        default:
            return;
    }
}

void Z80::exec_cb(uint16_t addr, bool indexed, uint8_t op) {
    const uint32_t x = op >> 6, y = op >> 3 & 7u, z = op & 7u;
    const bool in_mem = indexed || z == 6;
    const uint8_t v   = in_mem ? rb(addr) : reg8(z, 0);
    if (x == 1) {
        const uint8_t bit = v & (1u << y);
        f  = static_cast<uint8_t>((f & kC) | kH | (bit == 0 ? kZ | kP : 0) | (y == 7 && bit != 0 ? kS : 0) | ((in_mem ? hi(addr) : v) & (kX | kY)));
        t += indexed ? 16u : z == 6 ? 12u : 8u;
        return;
    }
    const uint8_t res = x == 0 ? rot(y, v) : x == 2 ? static_cast<uint8_t>(v & ~(1u << y)) : static_cast<uint8_t>(v | 1u << y);
    if (in_mem) wb(addr, res);
    if (z != 6) reg8(z, 0) = res; // DDCB: результат и в регистр
    t += indexed ? 19u : z == 6 ? 15u : 8u;
}

void Z80::block(uint8_t op) {
    const bool dec     = (op & 0x08) != 0;
    const bool repeat  = (op & 0x10) != 0;
    const uint16_t hl0 = hl(), step = dec ? 0xffff : 1;
    auto set_hl = [this](uint16_t v) {
        h = hi(v);
        l = lo(v);
    };
    t += 16;
    switch (op & 3u) {
        case 0: { // LDI LDD LDIR LDDR
            const uint8_t v   = rb(hl0);
            const uint16_t de = static_cast<uint16_t>(d << 8 | e), bc = static_cast<uint16_t>((b << 8 | c) - 1);
            wb(de, v);
            set_hl(static_cast<uint16_t>(hl0 + step));
            set_pair(kDe, kHl, static_cast<uint16_t>(de + step));
            set_pair(kBc, kHl, bc);
            const uint8_t n = static_cast<uint8_t>(v + a);
            f               = static_cast<uint8_t>((f & (kS | kZ | kC)) | (bc != 0 ? kP : 0) | (n & kX) | ((n << 4) & kY));
            if (repeat && bc != 0) {
                pc  = static_cast<uint16_t>(pc - 2);
                t  += 5;
            }
            return;
        }
        case 1: { // CPI CPD CPIR CPDR
            const uint8_t v   = rb(hl0);
            const uint8_t res = static_cast<uint8_t>(a - v);
            const uint16_t bc = static_cast<uint16_t>((b << 8 | c) - 1);
            set_hl(static_cast<uint16_t>(hl0 + step));
            set_pair(kBc, kHl, bc);
            const uint8_t half = (a ^ v ^ res) & kH;
            const uint8_t n    = static_cast<uint8_t>(res - (half != 0 ? 1 : 0));
            f                  = static_cast<uint8_t>((f & kC) | (kT.szxy[res] & (kS | kZ)) | half | (bc != 0 ? kP : 0) | kN | (n & kX) | ((n << 4) & kY));
            if (repeat && bc != 0 && res != 0) {
                pc  = static_cast<uint16_t>(pc - 2);
                t  += 5;
            }
            return;
        }
        case 2: { // INI IND INIR INDR
            const uint8_t v = bus.in(bus.self, static_cast<uint16_t>(b << 8 | c));
            wb(hl0, v);
            set_hl(static_cast<uint16_t>(hl0 + step));
            --b;
            const uint32_t k = v + static_cast<uint8_t>(c + (dec ? -1 : 1));
            f = static_cast<uint8_t>(kT.szxy[b] | ((v & 0x80) != 0 ? kN : 0) | (k > 0xff ? kH | kC : 0) | (kT.szxyp[static_cast<uint8_t>((k & 7u) ^ b)] & kP));
            if (repeat && b != 0) {
                pc  = static_cast<uint16_t>(pc - 2);
                t  += 5;
            }
            return;
        }
        default: { // OUTI OUTD OTIR OTDR
            const uint8_t v = rb(hl0);
            --b;
            bus.out(bus.self, static_cast<uint16_t>(b << 8 | c), v);
            set_hl(static_cast<uint16_t>(hl0 + step));
            const uint32_t k = v + l;
            f = static_cast<uint8_t>(kT.szxy[b] | ((v & 0x80) != 0 ? kN : 0) | (k > 0xff ? kH | kC : 0) | (kT.szxyp[static_cast<uint8_t>((k & 7u) ^ b)] & kP));
            if (repeat && b != 0) {
                pc  = static_cast<uint16_t>(pc - 2);
                t  += 5;
            }
            return;
        }
    }
}

void Z80::exec_ed(uint8_t op) {
    if (op >= 0xa0 && op < 0xc0 && (op & 7u) < 4) {
        block(op);
        return;
    }
    if (op < 0x40 || op >= 0x80) {
        t += 8; // NOP
        return;
    }
    const uint32_t y = op >> 3 & 7u, p = op >> 4 & 3u;
    switch (op & 7u) {
        case 0: { // IN r,(C)
            const uint8_t v = bus.in(bus.self, static_cast<uint16_t>(b << 8 | c));
            if (y != 6) reg8(y, 0) = v;
            f  = static_cast<uint8_t>((f & kC) | kT.szxyp[v]);
            t += 12;
            return;
        }
        case 1: // OUT (C),r
            bus.out(bus.self, static_cast<uint16_t>(b << 8 | c), y == 6 ? 0 : reg8(y, 0));
            t += 12;
            return;
        case 2:
            if ((op & 0x08) != 0) {
                adc16(pair(p, 0));
            } else {
                sbc16(pair(p, 0));
            }
            t += 15;
            return;
        case 3: {
            const uint16_t at = fetch16();
            if ((op & 0x08) != 0) {
                set_pair(p, 0, rw(at));
            } else {
                ww(at, pair(p, 0));
            }
            t += 20;
            return;
        }
        case 4: { // NEG
            const uint8_t v = a;
            a               = 0;
            alu(kAluSub, v);
            t += 8;
            return;
        }
        case 5: // RETN, RETI
            iff1  = iff2;
            pc    = pop();
            t    += 14;
            return;
        case 6:
            im  = kImMode[y & 3u];
            t  += 8;
            return;
        default:
            switch (y) {
                case 0:
                    i  = a;
                    t += 9;
                    return;
                case 1:
                    r    = a;
                    m1_  = 0;
                    t   += 9;
                    return;
                case 2:
                case 3:
                    a  = y == 2 ? i : static_cast<uint8_t>((r & 0x80) | ((r + m1_) & 0x7f));
                    f  = static_cast<uint8_t>((f & kC) | kT.szxy[a] | (iff2 ? kP : 0));
                    t += 9;
                    return;
                case 4: { // RRD
                    const uint8_t v = rb(hl());
                    wb(hl(), static_cast<uint8_t>(a << 4 | v >> 4));
                    a  = static_cast<uint8_t>((a & 0xf0) | (v & 0x0f));
                    f  = static_cast<uint8_t>((f & kC) | kT.szxyp[a]);
                    t += 18;
                    return;
                }
                case 5: { // RLD
                    const uint8_t v = rb(hl());
                    wb(hl(), static_cast<uint8_t>(v << 4 | (a & 0x0f)));
                    a  = static_cast<uint8_t>((a & 0xf0) | v >> 4);
                    f  = static_cast<uint8_t>((f & kC) | kT.szxyp[a]);
                    t += 18;
                    return;
                }
                default:
                    t += 8;
                    return;
            }
    }
}

} // namespace soundsinth::cpu
