// SPDX-License-Identifier: MIT
// Z80: быстрый путь exec0 (команды без префикса) против общего exec(op, kHl)
// на одних и тех же состояниях - регистры, флаги, такты, память.

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "testing.h"
#include "core/cpu/z80.h"

namespace soundsinth::cpu {

struct Z80Test {
    static void exec0(Z80& z, uint8_t op) { z.exec0(op); }
    static void exec(Z80& z, uint8_t op) { z.exec(op, Z80::kHl); }
    static bool hidden_same(const Z80& a, const Z80& b) { return a.ei_delay_ == b.ei_delay_ && a.m1_ == b.m1_; }
};

} // namespace soundsinth::cpu

namespace {

using soundsinth::cpu::Z80;
using soundsinth::cpu::Z80Test;

constexpr uint32_t kMem    = 0x10000;
constexpr uint32_t kStates = 64;

struct Machine {
    Z80 z;
    std::vector<uint8_t> mem = std::vector<uint8_t>(kMem);
    uint32_t outs            = 0; // сумма записей в порты: адрес и значение
};

uint8_t port_in(void*, uint16_t port) {
    return static_cast<uint8_t>(port * 7u + 3u);
}

void port_out(void* self, uint16_t port, uint8_t v) {
    auto& m  = *static_cast<Machine*>(self);
    m.outs  += port * 31u + v + 1u;
}

// Состояние номер n: регистры и память из простого генератора.
void setup(Machine& m, uint32_t n) {
    uint32_t x = 0x9e3779b9u * (n + 1u);
    auto next  = [&x]() {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        return x;
    };
    for (uint8_t& b : m.mem) {
        b = static_cast<uint8_t>(next());
    }
    for (uint32_t p = 0; p < Z80::kPages; ++p) {
        m.z.rd[p] = m.z.wr[p] = m.mem.data() + (p << Z80::kPageBits);
    }
    m.z.bus = Z80::Bus{&m, port_in, port_out, nullptr};
    Z80& z  = m.z;
    z.pc    = static_cast<uint16_t>(next());
    z.sp    = static_cast<uint16_t>(next());
    z.ix    = static_cast<uint16_t>(next());
    z.iy    = static_cast<uint16_t>(next());
    z.a     = static_cast<uint8_t>(next());
    z.f     = static_cast<uint8_t>(next());
    z.b     = static_cast<uint8_t>(next());
    z.c     = static_cast<uint8_t>(next());
    z.d     = static_cast<uint8_t>(next());
    z.e     = static_cast<uint8_t>(next());
    z.h     = static_cast<uint8_t>(next());
    z.l     = static_cast<uint8_t>(next());
    z.a2    = static_cast<uint8_t>(next());
    z.f2    = static_cast<uint8_t>(next());
    z.b2    = static_cast<uint8_t>(next());
    z.c2    = static_cast<uint8_t>(next());
    z.d2    = static_cast<uint8_t>(next());
    z.e2    = static_cast<uint8_t>(next());
    z.h2    = static_cast<uint8_t>(next());
    z.l2    = static_cast<uint8_t>(next());
    z.i     = static_cast<uint8_t>(next());
    z.r     = static_cast<uint8_t>(next());
    z.im    = static_cast<uint8_t>(next() % 3u);
    z.iff1  = (next() & 1u) != 0;
    z.iff2  = (next() & 1u) != 0;
    z.t     = 1000;
}

bool same(const Machine& x, const Machine& y) {
    const Z80 &a = x.z, &b = y.z;
    return a.t == b.t && a.pc == b.pc && a.sp == b.sp && a.ix == b.ix && a.iy == b.iy && a.a == b.a && a.f == b.f && a.b == b.b && a.c == b.c && a.d == b.d &&
           a.e == b.e && a.h == b.h && a.l == b.l && a.a2 == b.a2 && a.f2 == b.f2 && a.b2 == b.b2 && a.c2 == b.c2 && a.d2 == b.d2 && a.e2 == b.e2 &&
           a.h2 == b.h2 && a.l2 == b.l2 && a.i == b.i && a.r == b.r && a.im == b.im && a.iff1 == b.iff1 && a.iff2 == b.iff2 && a.halted == b.halted &&
           x.outs == y.outs && x.mem == y.mem && Z80Test::hidden_same(a, b);
}

void test_exec0_matches_exec() {
    static Machine fast, slow;
    uint32_t differ = 0;
    for (uint32_t op = 0; op < 256; ++op) {
        // Префиксы - не команды exec0: их разбирает step.
        if (op == 0xcb || op == 0xdd || op == 0xed || op == 0xfd) continue;
        for (uint32_t n = 0; n < kStates; ++n) {
            setup(fast, n);
            setup(slow, n);
            Z80Test::exec0(fast.z, static_cast<uint8_t>(op));
            Z80Test::exec(slow.z, static_cast<uint8_t>(op));
            if (!same(fast, slow)) {
                if (differ < 8) std::printf("z80: exec0 and exec differ on op %02X, state %u\n", op, n);
                ++differ;
            }
        }
    }
    CHECK_EQ(differ, 0u);
}

} // namespace

void run_z80_tests() {
    test_exec0_matches_exec();
}
