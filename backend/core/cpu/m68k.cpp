// SPDX-License-Identifier: MIT
#include "core/cpu/m68k.h"

#include <iterator>
#include <utility>

#include "platform/compiler.h"
#include "platform/hot_path.h"

namespace soundsinth::cpu {

namespace {

constexpr uint32_t mask_of(uint32_t size) {
    return size == 1 ? 0xffu : size == 2 ? 0xffffu : 0xffffffffu;
}
constexpr uint32_t msb_of(uint32_t size) {
    return size == 1 ? 0x80u : size == 2 ? 0x8000u : 0x80000000u;
}
// Такты вычисления адреса (байт и слово / длинное слово) по таблице 68000.
SOUNDSINTH_HOT_SWAP("m68k_tables")
constexpr uint8_t kEaCycles[12][2] = {
    {0, 0},  {0, 0},   {4, 8},  {4, 8},   {6, 10}, {8, 12}, {10, 14}, // Dn An (An) (An)+ -(An) d16 d8+Xn
    {8, 12}, {12, 16}, {8, 12}, {10, 14}, {4, 8},                     // abs.W abs.L d16(PC) d8(PC,Xn) #imm
};

// Векторы исключений.
constexpr uint32_t kVecIllegal = 4;
constexpr uint32_t kVecDivZero = 5;
constexpr uint32_t kVecChk     = 6;
constexpr uint32_t kVecTrapv   = 7;
constexpr uint32_t kVecLineA   = 10;
constexpr uint32_t kVecLineF   = 11;
constexpr uint32_t kVecUninit  = 15; // неинициализированное прерывание
constexpr uint32_t kVecAuto    = 24; // автовектор: 24 + уровень
constexpr uint32_t kVecTrap    = 32; // TRAP #n: 32 + n

// Шаг (An)+ и -(An): байт через A7 - на 2, чтобы стек оставался чётным.
constexpr uint32_t ea_step(uint32_t reg, uint32_t size) {
    return size == 1 && reg == 7 ? 2u : size;
}

// Строка kEaCycles по режиму и регистру: режимы 0-6, затем 7 по регистру
// (abs.W, abs.L, d16(PC), d8(PC,Xn), #imm).
constexpr uint32_t ea_cycles_row(uint32_t mode, uint32_t reg) {
    return mode < 7 ? mode : 7u + (reg < 5 ? reg : 4u);
}
static_assert(std::size(kEaCycles) == 12 && ea_cycles_row(7, 4) == 11, "kEaCycles rows");

// Вид сдвига - поле команды: AS, LS, ROX, RO.
enum ShiftKind : uint32_t { kAs, kLs, kRox, kRo };

} // namespace

SOUNDSINTH_HOT_SWAP("m68k")
uint8_t M68k::r8(uint32_t addr) {
    addr &= kAddrMask;
    return addr < ram_bytes ? ram[addr] : bus.read8(bus.self, addr);
}

SOUNDSINTH_HOT_SWAP("m68k")
uint16_t M68k::r16(uint32_t addr) {
    addr &= 0xfffffeu;
    if (addr + 1u < ram_bytes) return static_cast<uint16_t>(ram[addr] << 8 | ram[addr + 1u]);
    return static_cast<uint16_t>(r8(addr) << 8 | r8(addr + 1u));
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::w8(uint32_t addr, uint8_t v) {
    addr &= kAddrMask;
    if (addr < ram_bytes) {
        if (addr - watch_from < watch_span) watch(bus.self);
        ram[addr] = v;
    } else {
        bus.write8(bus.self, addr, v);
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::w16(uint32_t addr, uint16_t v) {
    addr &= 0xfffffeu;
    if (addr + 1u < ram_bytes) {
        if (addr + 1u - watch_from < watch_span + 1u) watch(bus.self);
        ram[addr]      = static_cast<uint8_t>(v >> 8);
        ram[addr + 1u] = static_cast<uint8_t>(v);
        return;
    }
    if (addr >= ram_bytes) {
        bus.write16(bus.self, addr, v);
        return;
    }
    w8(addr, static_cast<uint8_t>(v >> 8));
    w8(addr + 1u, static_cast<uint8_t>(v));
}

SOUNDSINTH_HOT_SWAP("m68k")
uint32_t M68k::rd(uint32_t addr, uint32_t size) {
    return size == 1 ? r8(addr) : size == 2 ? r16(addr) : r32(addr);
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::wr(uint32_t addr, uint32_t size, uint32_t v) {
    if (size == 1) {
        w8(addr, static_cast<uint8_t>(v));
    } else if (size == 2) {
        w16(addr, static_cast<uint16_t>(v));
    } else {
        w32(addr, v);
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::reset() {
    for (uint32_t i = 0; i < 8; ++i) {
        d[i] = a[i] = 0;
    }
    sr      = kS | kIplMask;
    osp     = 0;
    ipl     = 0;
    stopped = false;
    dead    = false;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::set_sr(uint16_t v) {
    v = static_cast<uint16_t>(v & kSrValid);
    // Смена режима супервизор/пользователь - смена стека: a[7] и osp местами.
    if (((v ^ sr) & kS) != 0) std::swap(a[7], osp);
    sr = v;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::call(uint32_t addr) {
    push32(stop_pc);
    pc = addr;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::exception(uint32_t n) {
    const uint16_t old = sr;
    set_sr(static_cast<uint16_t>((sr | kS) & ~kT));
    push32(pc);
    a[7] -= 2;
    w16(a[7], old);
    pc  = r32(n * 4u);
    t  += 34;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::interrupt() {
    const uint32_t level = ipl;
    const uint32_t mask  = (sr & kIplMask) >> kIplShift;
    if (level == 0 || (level <= mask && level != 7)) return;
    uint32_t vec = bus.ack(bus.self, level);
    if (vec == 0) vec = kVecAuto + level;
    stopped = false;
    exception(vec);
    // Нулевой вектор прерывания - вектор 15, как у Musashi (psgplay): иначе
    // переход на адрес 0.
    if (pc == 0) pc = r32(kVecUninit * 4u);
    sr  = static_cast<uint16_t>((sr & ~kIplMask) | level << kIplShift);
    t  += 10;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::run(uint32_t until) {
    // executed - за вызов: t меняют только команды, прерывания и hook, сумма
    // по командам равна t на выходе минус t на входе.
    const uint32_t start = t;
    while (t < until && !dead) {
        if (ipl != 0) interrupt();
        if (stopped || pc == stop_pc) {
            executed += t - start;
            t         = until;
            return;
        }
        if (pc - hook_from < hook_span) {
            hook(bus.self, pc);
        } else {
            step();
        }
        if (yield) {
            yield = false;
            break;
        }
    }
    executed += t - start;
}

SOUNDSINTH_HOT_SWAP("m68k")
uint32_t M68k::index(uint32_t base) {
    const uint16_t ext = fetch16();
    const uint32_t n   = (ext >> 12) & 7u;
    uint32_t x         = (ext & 0x8000u) != 0 ? a[n] : d[n];
    if ((ext & 0x0800u) == 0) x = static_cast<uint32_t>(static_cast<int16_t>(x));
    return base + static_cast<uint32_t>(static_cast<int8_t>(ext)) + x;
}

SOUNDSINTH_HOT_SWAP("m68k")
M68k::Ea M68k::ea(uint32_t mode, uint32_t reg, uint32_t size) {
    const uint32_t row  = ea_cycles_row(mode, reg);
    t                  += kEaCycles[row][size == 4 ? 1 : 0];
    switch (mode) {
        case 0:
            return {EaKind::Dn, static_cast<uint8_t>(reg), 0};
        case 1:
            return {EaKind::An, static_cast<uint8_t>(reg), 0};
        case 2:
            return Ea::mem(a[reg]);
        case 3: {
            const uint32_t at  = a[reg];
            a[reg]            += ea_step(reg, size);
            return Ea::mem(at);
        }
        case 4:
            a[reg] -= ea_step(reg, size);
            return Ea::mem(a[reg]);
        case 5: {
            const auto disp = static_cast<int16_t>(fetch16());
            return Ea::mem(a[reg] + static_cast<uint32_t>(disp));
        }
        case 6:
            return Ea::mem(index(a[reg]));
        default:
            break;
    }
    switch (reg) {
        case 0:
            return Ea::mem(static_cast<uint32_t>(static_cast<int16_t>(fetch16())));
        case 1:
            return Ea::mem(fetch32());
        case 2: {
            const uint32_t base = pc;
            return Ea::mem(base + static_cast<uint32_t>(static_cast<int16_t>(fetch16())));
        }
        case 3:
            return Ea::mem(index(pc));
        default:
            return Ea::imm(size == 4 ? fetch32() : fetch16() & mask_of(size));
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
uint32_t M68k::get(const Ea& e, uint32_t size) {
    switch (e.kind) {
        case EaKind::Dn:
            return d[e.reg] & mask_of(size);
        case EaKind::An:
            return a[e.reg] & mask_of(size);
        case EaKind::Mem:
            return rd(e.addr, size);
        case EaKind::Imm:
            break;
    }
    return e.addr;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::put(const Ea& e, uint32_t size, uint32_t v) {
    const uint32_t m = mask_of(size);
    switch (e.kind) {
        case EaKind::Dn:
            d[e.reg] = (d[e.reg] & ~m) | (v & m);
            return;
        case EaKind::An:
            a[e.reg] = v;
            return;
        case EaKind::Mem:
            wr(e.addr, size, v);
            return;
        case EaKind::Imm: // запись в непосредственное не бывает
            return;
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
bool M68k::cond(uint32_t c) const {
    const bool n = (sr & kN) != 0, z = (sr & kZ) != 0, v = (sr & kV) != 0, cy = (sr & kC) != 0;
    switch (c & 15u) {
        case 0:
            return true;
        case 1:
            return false;
        case 2:
            return !cy && !z;
        case 3:
            return cy || z;
        case 4:
            return !cy;
        case 5:
            return cy;
        case 6:
            return !z;
        case 7:
            return z;
        case 8:
            return !v;
        case 9:
            return v;
        case 10:
            return !n;
        case 11:
            return n;
        case 12:
            return n == v;
        case 13:
            return n != v;
        case 14:
            return !z && n == v;
        default:
            return z || n != v;
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::flags_logic(uint32_t v, uint32_t size) {
    v  &= mask_of(size);
    sr  = static_cast<uint16_t>((sr & ~(kN | kZ | kV | kC)) | ((v & msb_of(size)) != 0 ? kN : 0) | (v == 0 ? kZ : 0));
}

SOUNDSINTH_HOT_SWAP("m68k")
uint32_t M68k::add(uint32_t dv, uint32_t s, uint32_t size, bool x, bool keep_z) {
    const uint32_t m = mask_of(size), sb = msb_of(size);
    dv               &= m;
    s                &= m;
    const uint64_t r  = static_cast<uint64_t>(dv) + s + (x && (sr & kX) != 0 ? 1u : 0u);
    const auto res    = static_cast<uint32_t>(r) & m;
    const bool c      = r > m;
    const bool v      = ((~(dv ^ s)) & (dv ^ res) & sb) != 0;
    const bool z      = keep_z ? (sr & kZ) != 0 && res == 0 : res == 0;
    sr                = static_cast<uint16_t>((sr & ~(kX | kN | kZ | kV | kC)) | (c ? kX | kC : 0) | (v ? kV : 0) | ((res & sb) != 0 ? kN : 0) | (z ? kZ : 0));
    return res;
}

SOUNDSINTH_HOT_SWAP("m68k")
uint32_t M68k::sub(uint32_t dv, uint32_t s, uint32_t size, bool x, bool keep_z, bool store_x) {
    const uint32_t m = mask_of(size), sb = msb_of(size);
    dv                 &= m;
    s                  &= m;
    const uint32_t xb   = x && (sr & kX) != 0 ? 1u : 0u;
    const uint32_t res  = (dv - s - xb) & m;
    const bool c        = static_cast<uint64_t>(s) + xb > dv;
    const bool v        = ((dv ^ s) & (dv ^ res) & sb) != 0;
    const bool z        = keep_z ? (sr & kZ) != 0 && res == 0 : res == 0;
    uint16_t keep       = static_cast<uint16_t>(sr & ~(kN | kZ | kV | kC));
    if (store_x) keep = static_cast<uint16_t>((keep & ~kX) | (c ? kX : 0));
    sr = static_cast<uint16_t>(keep | (c ? kC : 0) | (v ? kV : 0) | ((res & sb) != 0 ? kN : 0) | (z ? kZ : 0));
    return res;
}

// type - ShiftKind.
SOUNDSINTH_HOT_SWAP("m68k")
uint32_t M68k::shift(uint32_t type, bool left, uint32_t v, uint32_t count, uint32_t size) {
    const uint32_t m = mask_of(size), sb = msb_of(size);
    v      &= m;
    bool c = false, overflow = false;
    bool x = (sr & kX) != 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (left) {
            c                   = (v & sb) != 0;
            const uint32_t prev = v;
            v                   = (v << 1) & m;
            if (type == kRox) v |= x ? 1u : 0u;
            if (type == kRo) v |= c ? 1u : 0u;
            if (type == kAs && ((prev ^ v) & sb) != 0) overflow = true;
        } else {
            c = (v & 1u) != 0;
            if (type == kAs) {
                v = (v >> 1) | (v & sb);
            } else if (type == kRox) {
                v = (v >> 1) | (x ? sb : 0u);
            } else if (type == kRo) {
                v = (v >> 1) | (c ? sb : 0u);
            } else {
                v >>= 1;
            }
        }
        if (type != kRo) x = c;
    }
    if (count == 0) c = type == kRox ? x : false;
    uint16_t f = static_cast<uint16_t>(sr & ~(kN | kZ | kV | kC));
    if (count != 0 && type != kRo) f = static_cast<uint16_t>((f & ~kX) | (x ? kX : 0));
    sr  = static_cast<uint16_t>(f | (c ? kC : 0) | (overflow ? kV : 0) | ((v & sb) != 0 ? kN : 0) | (v == 0 ? kZ : 0));
    t  += 2u * count;
    return v;
}

SOUNDSINTH_HOT_SWAP("m68k")
uint8_t M68k::bcd_add(uint8_t dv, uint8_t s) {
    uint32_t r = (s & 0x0fu) + (dv & 0x0fu) + ((sr & kX) != 0 ? 1u : 0u);
    if (r > 9) r += 6;
    r            += (s & 0xf0u) + (dv & 0xf0u);
    const bool c  = r > 0x99;
    if (c) r -= 0xa0;
    r  &= 0xff;
    sr  = static_cast<uint16_t>((sr & ~(kX | kC | kN | kZ)) | (c ? kX | kC : 0) | ((r & 0x80u) != 0 ? kN : 0) | (r == 0 ? sr & kZ : 0));
    return static_cast<uint8_t>(r);
}

SOUNDSINTH_HOT_SWAP("m68k")
uint8_t M68k::bcd_sub(uint8_t dv, uint8_t s) {
    uint32_t r = (dv & 0x0fu) - (s & 0x0fu) - ((sr & kX) != 0 ? 1u : 0u);
    if (r > 9) r -= 6;
    r            += (dv & 0xf0u) - (s & 0xf0u);
    const bool c  = r > 0x99;
    if (c) r += 0xa0;
    r  &= 0xff;
    sr  = static_cast<uint16_t>((sr & ~(kX | kC | kN | kZ)) | (c ? kX | kC : 0) | ((r & 0x80u) != 0 ? kN : 0) | (r == 0 ? sr & kZ : 0));
    return static_cast<uint8_t>(r);
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::step() {
    const uint16_t op  = fetch16();
    t                 += 4;
    switch (op >> 12) {
        case 0x0:
            line0(op);
            break;
        case 0x1:
        case 0x2:
        case 0x3:
            move(op);
            break;
        case 0x4:
            line4(op);
            break;
        case 0x5:
            line5(op);
            break;
        case 0x6:
            line6(op);
            break;
        case 0x7:
            if ((op & 0x0100u) != 0) {
                pc -= 2;
                exception(kVecIllegal);
                break;
            }
            d[(op >> 9) & 7u] = static_cast<uint32_t>(static_cast<int8_t>(op));
            flags_logic(d[(op >> 9) & 7u], 4);
            break;
        case 0x8:
        case 0xc:
            line8c(op);
            break;
        case 0x9:
        case 0xd:
            line9d(op);
            break;
        case 0xb:
            lineb(op);
            break;
        case 0xe:
            linee(op);
            break;
        default: // линии A и F
            pc -= 2;
            exception((op >> 12) == 0xa ? kVecLineA : kVecLineF);
            break;
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::line0(uint16_t op) {
    const uint32_t mode = (op >> 3) & 7u, reg = op & 7u;
    if ((op & 0x0100u) != 0 && mode == 1) {
        // MOVEP: байты через один, старший первым.
        const uint32_t dx = (op >> 9) & 7u, mm = (op >> 6) & 3u;
        const uint32_t at = a[reg] + static_cast<uint32_t>(static_cast<int16_t>(fetch16()));
        const uint32_t n  = (mm & 1u) != 0 ? 4u : 2u;
        if (mm < 2) {
            uint32_t v = 0;
            for (uint32_t i = 0; i < n; ++i) {
                v = v << 8 | r8(at + 2u * i);
            }
            d[dx] = n == 4 ? v : (d[dx] & 0xffff0000u) | v;
        } else {
            for (uint32_t i = 0; i < n; ++i) {
                w8(at + 2u * i, static_cast<uint8_t>(d[dx] >> (8u * (n - 1u - i))));
            }
        }
        t += 4u * n + 8u;
        return;
    }
    if ((op & 0x0100u) != 0 || (op & 0x0f00u) == 0x0800u) {
        // BTST, BCHG, BCLR, BSET: номер из Dn или непосредственный.
        const uint32_t bitnum = (op & 0x0100u) != 0 ? d[(op >> 9) & 7u] : fetch16() & 0xffu;
        const uint32_t type   = (op >> 6) & 3u;
        if (mode == 0) {
            const uint32_t bit = 1u << (bitnum & 31u);
            sr                 = static_cast<uint16_t>((sr & ~kZ) | ((d[reg] & bit) == 0 ? kZ : 0));
            if (type == 1) d[reg] ^= bit;
            if (type == 2) d[reg] &= ~bit;
            if (type == 3) d[reg] |= bit;
            t += type == 0 ? 2u : 4u;
            return;
        }
        const Ea e         = ea(mode, reg, 1);
        const uint32_t v   = get(e, 1);
        const uint32_t bit = 1u << (bitnum & 7u);
        sr                 = static_cast<uint16_t>((sr & ~kZ) | ((v & bit) == 0 ? kZ : 0));
        if (type == 1) put(e, 1, v ^ bit);
        if (type == 2) put(e, 1, v & ~bit);
        if (type == 3) put(e, 1, v | bit);
        t += 4;
        return;
    }
    const uint32_t kind = (op >> 9) & 7u, sizef = (op >> 6) & 3u;
    if ((op & 0x3fu) == 0x3c && (kind == 0 || kind == 1 || kind == 5) && sizef < 2) {
        // ORI, ANDI, EORI к CCR (байт) и SR (слово).
        const uint16_t imm  = fetch16();
        const uint16_t keep = sizef == 0 ? static_cast<uint16_t>(0xff00u) : static_cast<uint16_t>(0);
        const uint16_t src  = sizef == 0 ? static_cast<uint16_t>(imm & 0xffu) : imm;
        uint16_t v          = sr;
        if (kind == 0) v = static_cast<uint16_t>(v | src);
        if (kind == 1) v = static_cast<uint16_t>(v & (src | keep));
        if (kind == 5) v = static_cast<uint16_t>(v ^ src);
        set_sr(v);
        t += 16;
        return;
    }
    if (sizef == 3 || kind == 4 || kind == 7) {
        pc -= 2;
        exception(kVecIllegal);
        return;
    }
    const uint32_t size = 1u << sizef;
    const uint32_t imm  = size == 4 ? fetch32() : fetch16() & mask_of(size);
    const Ea e          = ea(mode, reg, size);
    const uint32_t v    = get(e, size);
    switch (kind) {
        case 0:
            put(e, size, v | imm);
            flags_logic(v | imm, size);
            break;
        case 1:
            put(e, size, v & imm);
            flags_logic(v & imm, size);
            break;
        case 2:
            put(e, size, sub_op(v, imm, size));
            break;
        case 3:
            put(e, size, add_op(v, imm, size));
            break;
        case 5:
            put(e, size, v ^ imm);
            flags_logic(v ^ imm, size);
            break;
        default:
            cmp_op(v, imm, size);
            break;
    }
    t += size == 4 ? 12u : 4u;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::move(uint16_t op) {
    const uint32_t code = op >> 12;
    const uint32_t size = code == 1 ? 1u : code == 3 ? 2u : 4u;
    const Ea src        = ea((op >> 3) & 7u, op & 7u, size);
    uint32_t v          = get(src, size);
    const uint32_t dm = (op >> 6) & 7u, dr = (op >> 9) & 7u;
    if (dm == 1) {
        a[dr] = size == 2 ? static_cast<uint32_t>(static_cast<int16_t>(v)) : v;
        return;
    }
    const Ea dst = ea(dm, dr, size);
    put(dst, size, v);
    flags_logic(v, size);
}

// Вынесены из line4 ради чтения; встраиваются - окно сменного кода тесное.
SOUNDSINTH_ALWAYS_INLINE void M68k::chk(uint32_t mode, uint32_t reg, uint32_t rx) {
    const auto bound = static_cast<int16_t>(get(ea(mode, reg, 2), 2));
    const auto v     = static_cast<int16_t>(d[rx]);
    if (v < 0 || v > bound) {
        sr = static_cast<uint16_t>((sr & ~kN) | (v < 0 ? kN : 0));
        exception(kVecChk);
    }
    t += 6;
}

SOUNDSINTH_ALWAYS_INLINE void M68k::rte() {
    const uint16_t v   = r16(a[7]);
    a[7]              += 2;
    const uint32_t to  = pop32();
    set_sr(v);
    pc  = to;
    t  += 16;
}

SOUNDSINTH_ALWAYS_INLINE void M68k::rtr() {
    const uint16_t v  = r16(a[7]);
    a[7]             += 2;
    sr                = static_cast<uint16_t>((sr & 0xff00u) | (v & kCcrMask));
    pc                = pop32();
    t                += 16;
}

// EXT.W (size 2) - байт со знаком в слово, EXT.L (4) - слово в длинное.
SOUNDSINTH_ALWAYS_INLINE void M68k::ext(uint32_t reg, uint32_t size) {
    if (size == 2) {
        d[reg] = (d[reg] & 0xffff0000u) | static_cast<uint16_t>(static_cast<int8_t>(d[reg]));
    } else {
        d[reg] = static_cast<uint32_t>(static_cast<int16_t>(d[reg]));
    }
    flags_logic(d[reg], size);
}

SOUNDSINTH_ALWAYS_INLINE void M68k::movem(uint16_t op, uint32_t mode, uint32_t reg) {
    const uint32_t size = (op & 0x40u) != 0 ? 4u : 2u;
    const uint16_t list = fetch16();
    uint32_t n          = 0;
    if ((op & 0x0400u) == 0) { // регистры в память
        if (mode == 4) {
            // -(An): от A7 к D0; An из списка пишется исходным.
            uint32_t at = a[reg];
            for (uint32_t i = 0; i < 16; ++i) {
                if ((list >> i & 1u) == 0) continue;
                const uint32_t r  = 15u - i;
                at               -= size;
                wr(at, size, r < 8 ? d[r] : a[r - 8u]);
                ++n;
            }
            a[reg] = at;
        } else {
            uint32_t at = ea(mode, reg, size).addr;
            for (uint32_t i = 0; i < 16; ++i) {
                if ((list >> i & 1u) == 0) continue;
                wr(at, size, i < 8 ? d[i] : a[i - 8u]);
                at += size;
                ++n;
            }
        }
    } else { // память в регистры; слова - со знаком
        uint32_t at = mode == 3 ? a[reg] : ea(mode, reg, size).addr;
        for (uint32_t i = 0; i < 16; ++i) {
            if ((list >> i & 1u) == 0) continue;
            uint32_t v = rd(at, size);
            if (size == 2) v = static_cast<uint32_t>(static_cast<int16_t>(v));
            if (i < 8) {
                d[i] = v;
            } else {
                a[i - 8u] = v;
            }
            at += size;
            ++n;
        }
        if (mode == 3) a[reg] = at;
    }
    t += 4u + n * (size == 4 ? 8u : 4u);
}

// Линия 4 - разнородные команды, разбор по маскам в порядке проверок. По
// строке на команду, мнемоника - в колонке справа.
SOUNDSINTH_HOT_SWAP("m68k")
void M68k::line4(uint16_t op) {
    const uint32_t mode = (op >> 3) & 7u, reg = op & 7u, rx = (op >> 9) & 7u;
    // clang-format off
    if ((op & 0xf1c0u) == 0x41c0u) { a[rx] = ea(mode, reg, 4).addr; return; }                                           // LEA
    if ((op & 0xf1c0u) == 0x4180u) { chk(mode, reg, rx); return; }                                                      // CHK.W
    switch (op) {
        case 0x4afc: pc -= 2; exception(kVecIllegal); return;                                                           // ILLEGAL
        case 0x4e70: t += 128; return;                                                                                  // RESET
        case 0x4e71: return;                                                                                            // NOP
        case 0x4e72: set_sr(fetch16()); stopped = true; return;                                                         // STOP
        case 0x4e73: rte(); return;                                                                                     // RTE
        case 0x4e75: pc = pop32(); t += 12; return;                                                                     // RTS
        case 0x4e76: if ((sr & kV) != 0) exception(kVecTrapv); return;                                                  // TRAPV
        case 0x4e77: rtr(); return;                                                                                     // RTR
        default: break;
    }
    if ((op & 0xfff0u) == 0x4e40u) { exception(kVecTrap + (op & 15u)); return; }                                       // TRAP
    if ((op & 0xfff8u) == 0x4e50u) { push32(a[reg]); a[reg] = a[7]; a[7] += static_cast<uint32_t>(static_cast<int16_t>(fetch16())); t += 12; return; } // LINK
    if ((op & 0xfff8u) == 0x4e58u) { a[7] = a[reg]; a[reg] = pop32(); t += 8; return; }                                 // UNLK
    if ((op & 0xfff0u) == 0x4e60u) { if ((op & 8u) != 0) { a[reg] = osp; } else { osp = a[reg]; } return; }             // MOVE USP
    if ((op & 0xffc0u) == 0x4e80u) { const uint32_t to = ea(mode, reg, 4).addr; push32(pc); pc = to; t += 12; return; } // JSR
    if ((op & 0xffc0u) == 0x4ec0u) { pc = ea(mode, reg, 4).addr; t += 4; return; }                                      // JMP
    if ((op & 0xfff8u) == 0x4840u) { d[reg] = d[reg] << 16 | d[reg] >> 16; flags_logic(d[reg], 4); return; }            // SWAP
    if ((op & 0xffc0u) == 0x4840u) { const uint32_t at = ea(mode, reg, 4).addr; push32(at); t += 8; return; }           // PEA
    if ((op & 0xfff8u) == 0x4880u) { ext(reg, 2); return; }                                                             // EXT.W
    if ((op & 0xfff8u) == 0x48c0u) { ext(reg, 4); return; }                                                             // EXT.L
    if ((op & 0xfb80u) == 0x4880u) { movem(op, mode, reg); return; }                                                    // MOVEM
    if ((op & 0xffc0u) == 0x40c0u) { put(ea(mode, reg, 2), 2, sr); return; }                                            // MOVE from SR
    if ((op & 0xffc0u) == 0x44c0u) { sr = static_cast<uint16_t>((sr & 0xff00u) | (get(ea(mode, reg, 2), 2) & kCcrMask)); t += 8; return; } // MOVE to CCR
    if ((op & 0xffc0u) == 0x46c0u) { set_sr(static_cast<uint16_t>(get(ea(mode, reg, 2), 2))); t += 8; return; }         // MOVE to SR
    if ((op & 0xffc0u) == 0x4800u) { const Ea e = ea(mode, reg, 1); put(e, 1, bcd_sub(0, static_cast<uint8_t>(get(e, 1)))); return; } // NBCD
    if ((op & 0xffc0u) == 0x4ac0u) { const Ea e = ea(mode, reg, 1); const uint32_t v = get(e, 1); flags_logic(v, 1); put(e, 1, v | 0x80u); return; } // TAS
    // NEGX, CLR, NEG, NOT, TST: размер в разрядах 7-6, 3 - недопустим.
    const uint32_t sizef = (op >> 6) & 3u;
    if (sizef == 3) { pc -= 2; exception(kVecIllegal); return; }
    const uint32_t size = 1u << sizef;
    const Ea e          = ea(mode, reg, size);
    switch (op & 0xff00u) {
        case 0x4000: put(e, size, subx_op(0, get(e, size), size)); break;                                               // NEGX
        case 0x4200: put(e, size, 0); flags_logic(0, size); break;                                                      // CLR
        case 0x4400: put(e, size, sub_op(0, get(e, size), size)); break;                                                // NEG
        case 0x4600: { const uint32_t v = ~get(e, size); put(e, size, v); flags_logic(v, size); break; }                // NOT
        case 0x4a00: flags_logic(get(e, size), size); break;                                                            // TST
        default: pc -= 2; exception(kVecIllegal); return;
    }
    // clang-format on
    if (size == 4) t += 2;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::line5(uint16_t op) {
    const uint32_t mode = (op >> 3) & 7u, reg = op & 7u;
    if ((op & 0xc0u) == 0xc0u) {
        const uint32_t c = (op >> 8) & 15u;
        if (mode == 1) { // DBcc
            const uint32_t base  = pc;
            const auto disp      = static_cast<int16_t>(fetch16());
            t                   += 6;
            if (cond(c)) return;
            const auto w = static_cast<uint16_t>(d[reg] - 1u);
            d[reg]       = (d[reg] & 0xffff0000u) | w;
            if (w != 0xffff) pc = base + static_cast<uint32_t>(disp);
            return;
        }
        put(ea(mode, reg, 1), 1, cond(c) ? 0xffu : 0u); // Scc
        return;
    }
    uint32_t data = (op >> 9) & 7u;
    if (data == 0) data = 8;
    const uint32_t size = 1u << ((op >> 6) & 3u);
    if (mode == 1) { // ADDQ/SUBQ к An: всё слово, без флагов
        a[reg]  = (op & 0x100u) != 0 ? a[reg] - data : a[reg] + data;
        t      += 4;
        return;
    }
    const Ea e       = ea(mode, reg, size);
    const uint32_t v = get(e, size);
    put(e, size, (op & 0x100u) != 0 ? sub_op(v, data, size) : add_op(v, data, size));
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::line6(uint16_t op) {
    const uint32_t c    = (op >> 8) & 15u;
    const uint32_t base = pc;
    uint32_t disp       = static_cast<uint32_t>(static_cast<int8_t>(op));
    if ((op & 0xffu) == 0) disp = static_cast<uint32_t>(static_cast<int16_t>(fetch16()));
    t += 6;
    if (c == 1) { // BSR
        push32(pc);
        pc  = base + disp;
        t  += 8;
        return;
    }
    if (c == 0 || cond(c)) pc = base + disp;
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::line8c(uint16_t op) {
    const bool is_and = (op >> 12) == 0xc;
    const uint32_t rx = (op >> 9) & 7u, opm = (op >> 6) & 7u, mode = (op >> 3) & 7u, reg = op & 7u;
    if (opm == 3 || opm == 7) {
        const bool sign  = opm == 7;
        const uint32_t s = get(ea(mode, reg, 2), 2);
        if (is_and) { // MULU, MULS
            d[rx] = sign ? static_cast<uint32_t>(static_cast<int16_t>(d[rx]) * static_cast<int32_t>(static_cast<int16_t>(s))) : (d[rx] & 0xffffu) * s;
            flags_logic(d[rx], 4);
            t += 66;
            return;
        }
        if (s == 0) { // DIVU, DIVS
            exception(kVecDivZero);
            return;
        }
        t += sign ? 154u : 136u;
        if (sign) {
            const auto dv   = static_cast<int32_t>(d[rx]);
            const auto ds   = static_cast<int32_t>(static_cast<int16_t>(s));
            const int64_t q = static_cast<int64_t>(dv) / ds;
            if (q > 32767 || q < -32768) {
                sr = static_cast<uint16_t>((sr & ~kC) | kV);
                return;
            }
            const int32_t r = dv % ds;
            d[rx]           = static_cast<uint32_t>(static_cast<uint16_t>(r)) << 16 | static_cast<uint16_t>(q);
        } else {
            const uint32_t q = d[rx] / s;
            if (q > 0xffff) {
                sr = static_cast<uint16_t>((sr & ~kC) | kV);
                return;
            }
            d[rx] = (d[rx] % s) << 16 | q;
        }
        flags_logic(d[rx], 2);
        return;
    }
    if ((op & 0x1f0u) == 0x100u) { // ABCD, SBCD
        uint8_t s = 0, dv = 0;
        if ((op & 8u) != 0) {
            a[reg] -= ea_step(reg, 1);
            s       = r8(a[reg]);
            a[rx]  -= ea_step(rx, 1);
            dv      = r8(a[rx]);
        } else {
            s  = static_cast<uint8_t>(d[reg]);
            dv = static_cast<uint8_t>(d[rx]);
        }
        const uint8_t r = is_and ? bcd_add(dv, s) : bcd_sub(dv, s);
        if ((op & 8u) != 0) {
            w8(a[rx], r);
        } else {
            d[rx] = (d[rx] & 0xffffff00u) | r;
        }
        t += 2;
        return;
    }
    if (is_and && ((op & 0x1f8u) == 0x140u || (op & 0x1f8u) == 0x148u || (op & 0x1f8u) == 0x188u)) { // EXG
        uint32_t& x         = (op & 0x1f8u) == 0x148u ? a[rx] : d[rx];
        uint32_t& y         = (op & 0x1f8u) == 0x140u ? d[reg] : a[reg];
        const uint32_t tmp  = x;
        x                   = y;
        y                   = tmp;
        t                  += 2;
        return;
    }
    const uint32_t size = 1u << (opm & 3u);
    const Ea e          = ea(mode, reg, size);
    const uint32_t v    = get(e, size);
    const uint32_t r    = is_and ? (d[rx] & v) : (d[rx] | v);
    if ((opm & 4u) != 0) {
        put(e, size, r);
    } else {
        d[rx] = (d[rx] & ~mask_of(size)) | (r & mask_of(size));
    }
    flags_logic(r, size);
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::line9d(uint16_t op) {
    const bool is_add = (op >> 12) == 0xd;
    const uint32_t rx = (op >> 9) & 7u, opm = (op >> 6) & 7u, mode = (op >> 3) & 7u, reg = op & 7u;
    if (opm == 3 || opm == 7) { // ADDA, SUBA
        const uint32_t size = opm == 3 ? 2u : 4u;
        uint32_t v          = get(ea(mode, reg, size), size);
        if (size == 2) v = static_cast<uint32_t>(static_cast<int16_t>(v));
        a[rx]  = is_add ? a[rx] + v : a[rx] - v;
        t     += 4;
        return;
    }
    const uint32_t size = 1u << (opm & 3u);
    if ((op & 0x130u) == 0x100u) { // ADDX, SUBX
        uint32_t s = 0, dv = 0;
        if ((op & 8u) != 0) {
            a[reg] -= size == 1 && reg == 7 ? 2u : size;
            s       = rd(a[reg], size);
            a[rx]  -= size == 1 && rx == 7 ? 2u : size;
            dv      = rd(a[rx], size);
        } else {
            s  = d[reg];
            dv = d[rx];
        }
        const uint32_t r = is_add ? addx_op(dv, s, size) : subx_op(dv, s, size);
        if ((op & 8u) != 0) {
            wr(a[rx], size, r);
        } else {
            d[rx] = (d[rx] & ~mask_of(size)) | r;
        }
        return;
    }
    const Ea e       = ea(mode, reg, size);
    const uint32_t v = get(e, size);
    if ((opm & 4u) != 0) {
        put(e, size, is_add ? add_op(v, d[rx], size) : sub_op(v, d[rx], size));
    } else {
        const uint32_t r = is_add ? add_op(d[rx], v, size) : sub_op(d[rx], v, size);
        d[rx]            = (d[rx] & ~mask_of(size)) | r;
    }
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::lineb(uint16_t op) {
    const uint32_t rx = (op >> 9) & 7u, opm = (op >> 6) & 7u, mode = (op >> 3) & 7u, reg = op & 7u;
    if (opm == 3 || opm == 7) { // CMPA
        const uint32_t size = opm == 3 ? 2u : 4u;
        uint32_t v          = get(ea(mode, reg, size), size);
        if (size == 2) v = static_cast<uint32_t>(static_cast<int16_t>(v));
        cmp_op(a[rx], v, 4);
        return;
    }
    const uint32_t size = 1u << (opm & 3u);
    if (opm < 3) { // CMP
        cmp_op(d[rx], get(ea(mode, reg, size), size), size);
        return;
    }
    if (mode == 1) { // CMPM (Ay)+, (Ax)+
        const uint32_t s   = rd(a[reg], size);
        a[reg]            += size == 1 && reg == 7 ? 2u : size;
        const uint32_t dv  = rd(a[rx], size);
        a[rx]             += size == 1 && rx == 7 ? 2u : size;
        cmp_op(dv, s, size);
        return;
    }
    const Ea e       = ea(mode, reg, size); // EOR
    const uint32_t r = get(e, size) ^ d[rx];
    put(e, size, r);
    flags_logic(r, size);
}

SOUNDSINTH_HOT_SWAP("m68k")
void M68k::linee(uint16_t op) {
    const bool left = (op & 0x100u) != 0;
    if ((op & 0xc0u) == 0xc0u) { // в памяти, на один разряд
        const Ea e = ea((op >> 3) & 7u, op & 7u, 2);
        put(e, 2, shift((op >> 9) & 3u, left, get(e, 2), 1, 2));
        return;
    }
    const uint32_t size = 1u << ((op >> 6) & 3u), reg = op & 7u;
    uint32_t count = (op >> 9) & 7u;
    if ((op & 0x20u) != 0) {
        count = d[count] & 63u;
    } else if (count == 0) {
        count = 8;
    }
    const uint32_t r  = shift((op >> 3) & 3u, left, d[reg], count, size);
    d[reg]            = (d[reg] & ~mask_of(size)) | r;
    t                += size == 4 ? 4u : 2u;
}

} // namespace soundsinth::cpu
