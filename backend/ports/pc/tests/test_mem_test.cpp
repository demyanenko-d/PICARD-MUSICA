// SPDX-License-Identifier: MIT
// Тест памяти (util/mem_test.h): чистая память проходит, каждая
// неисправность ловится своим шагом; итог не зависит от того, какими
// частями шёл тест.

#include "testing.h"

#include <cstdio>
#include <vector>

#include "util/mem_test.h"

namespace {

using util::MemStep;
using util::MemTest;

enum class Fault : uint8_t { None, StuckBit, AddrLine, ByteLane, CacheDrop };

// Память слов с одной неисправностью и кэшем без строк: sync ничего не
// делает, путь кэша - отдельные функции.
struct FakeMem {
    std::vector<uint32_t> w;
    Fault fault  = Fault::None;
    uint32_t arg = 0;

    explicit FakeMem(uint32_t words) : w(words, 0) {}
    uint32_t at(uint32_t i) const { return fault == Fault::AddrLine ? i & ~(1u << arg) : i; }
    uint32_t rd(uint32_t i) const { return fault == Fault::StuckBit ? w[at(i)] | (1u << arg) : w[at(i)]; }
    void wr(uint32_t i, uint32_t v) { w[at(i)] = v; }
    void wr8(uint32_t b, uint8_t v) {
        if (fault == Fault::ByteLane && b % 4u == arg) return;
        uint32_t& x = w[at(b / 4u)];
        x           = (x & ~(0xffu << (8u * (b % 4u)))) | (uint32_t{v} << (8u * (b % 4u)));
    }
    void wr16(uint32_t h, uint16_t v) {
        uint32_t& x = w[at(h / 2u)];
        x           = (x & ~(0xffffu << (16u * (h % 2u)))) | (uint32_t{v} << (16u * (h % 2u)));
    }
    uint32_t rd_cached(uint32_t i) const { return rd(i); }
    void wr_cached(uint32_t i, uint32_t v) {
        if (fault != Fault::CacheDrop) wr(i, v);
    }
    void sync() {}
};

constexpr uint32_t kWords = 1u << 14;

MemTest run(FakeMem& m, uint32_t budget, uint32_t words = kWords) {
    MemTest t;
    util::mem_test_start(t, words, words, 0x1234u);
    while (!util::mem_test_step(t, m, budget)) {
    }
    return t;
}

void test_mem_test_clean() {
    std::printf("test_mem_test_clean\n");
    FakeMem m(kWords);
    const MemTest t = run(m, 1000);
    CHECK_EQ(t.errors, 0u);
    CHECK(t.step == MemStep::Done);
    CHECK_EQ(util::mem_test_permille(t), 1000u);
}

// Окно не степень двойки, как у платы без хвоста чипа: за окном память не
// тронута, внутри ошибок нет.
void test_mem_test_odd_window() {
    std::printf("test_mem_test_odd_window\n");
    constexpr uint32_t kOdd  = kWords - 560u;
    constexpr uint32_t kMark = 0x5a5aa5a5u;
    FakeMem m(kWords);
    for (uint32_t i = kOdd; i < kWords; ++i) {
        m.w[i] = kMark;
    }
    CHECK_EQ(run(m, 1000, kOdd).errors, 0u);
    uint32_t touched = 0;
    for (uint32_t i = kOdd; i < kWords; ++i) {
        touched += m.w[i] != kMark ? 1u : 0u;
    }
    CHECK_EQ(touched, 0u);
}

void test_mem_test_faults() {
    std::printf("test_mem_test_faults\n");
    struct Case {
        Fault f;
        uint32_t arg;
        MemStep first;
        uint8_t dq; // линии DQ с ошибкой, 0 - не проверяется
    };
    const Case cases[] = {
        {Fault::StuckBit, 6, MemStep::DataBus, 1u << 2},
        {Fault::AddrLine, 9, MemStep::AddrBus, 0},
        {Fault::ByteLane, 2, MemStep::Bytes, 0},
        {Fault::CacheDrop, 0, MemStep::CachedWrite, 0},
    };
    for (const Case& c : cases) {
        FakeMem m(kWords);
        m.fault         = c.f;
        m.arg           = c.arg;
        const MemTest t = run(m, 777);
        CHECK(t.errors != 0);
        CHECK(t.first.step == c.first);
        if (c.dq != 0) CHECK_EQ(util::mem_test_dq(t.bad_bits), c.dq);
    }
}

// Одним куском и мелкими частями - одни и те же ошибки.
void test_mem_test_chunks() {
    std::printf("test_mem_test_chunks\n");
    FakeMem a(kWords), b(kWords);
    a.fault = b.fault = Fault::ByteLane;
    a.arg = b.arg    = 1;
    const MemTest ta = run(a, 1);
    const MemTest tb = run(b, 1u << 30);
    CHECK_EQ(ta.errors, tb.errors);
    CHECK_EQ(ta.bad_bits, tb.bad_bits);
    CHECK_EQ(ta.first.word, tb.first.word);
}

} // namespace

void run_mem_test_tests() {
    test_mem_test_clean();
    test_mem_test_odd_window();
    test_mem_test_faults();
    test_mem_test_chunks();
}
