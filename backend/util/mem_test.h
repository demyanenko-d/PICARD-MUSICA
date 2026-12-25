// SPDX-License-Identifier: MIT
#pragma once

// Тест памяти по частям: mem_test_step() проходит не больше budget
// элементов (бит шины, слов, байтов - по шагу) и возвращает, кончился ли
// тест. Память - политика M:
//
//   uint32_t rd(uint32_t w)              слово w мимо кэша
//   void wr(uint32_t w, uint32_t v)
//   void wr8(uint32_t byte, uint8_t v)   байт и полуслово мимо кэша
//   void wr16(uint32_t half, uint16_t v)
//   uint32_t rd_cached(uint32_t w)       то же через кэш: строки целиком
//   void wr_cached(uint32_t w, uint32_t v)
//   void sync()                          кэш - в память и сброшен
//
// Шаги ловят разное: линии данных и адреса, свои адреса, шахматный узор,
// случайные слова, запись байтами и полусловами, пакеты кэша в обе
// стороны, разброс адресов и чтение сразу за записью. Сплошные шаги идут по
// span слов от начала окна; линии адреса - по всему окну.

#include <cstdint>

namespace util {

enum class MemStep : uint8_t {
    DataBus,
    AddrBus,
    Own,
    OwnInv,
    Checker,
    CheckerInv,
    Random,
    Bytes,
    Halves,
    CachedWrite,
    CachedRead,
    Scatter,
    Turnaround,
    Done,
};
inline constexpr uint32_t kMemSteps = static_cast<uint32_t>(MemStep::Done);

inline constexpr const char* kMemStepNames[kMemSteps + 1u] = {
    "DATA LINES",  "ADDRESS LINES", "OWN ADDRESS",   "INVERTED",     "CHECKERBOARD", "CHECKER INVERTED", "RANDOM",
    "BYTE WRITES", "HALF WRITES",   "CACHED WRITES", "CACHED READS", "SCATTERED",    "WRITE AND READ",   "DONE",
};

struct MemFault {
    uint32_t word;
    uint32_t wrote;
    uint32_t read;
    MemStep step;
};

struct MemTest {
    uint32_t words    = 0; // окно
    uint32_t span     = 0; // сплошные шаги, не больше words
    uint32_t seed     = 0;
    MemStep step      = MemStep::Done;
    bool verify       = false; // второй проход шага - сверка
    uint32_t i        = 0;
    uint32_t errors   = 0;
    uint32_t bad_bits = 0; // ИЛИ разностей
    MemFault first{};
};

namespace mem_test_detail {

inline uint32_t mix32(uint32_t x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

// Места проверки линий данных: начало, середина и конец окна.
inline constexpr uint32_t kDataSpots = 3;
inline uint32_t data_spot(const MemTest& t, uint32_t n) {
    return n == 0 ? 0u : (n == 1 ? t.words / 2u + 1u : t.words - 1u);
}

inline uint32_t log2_of(uint32_t v) {
    uint32_t n = 0;
    while ((1u << n) < v) {
        ++n;
    }
    return n;
}

// Линии адреса: слово 0 и слова с одним разрядом номера.
inline uint32_t addr_spot(uint32_t e) {
    return e == 0 ? 0u : 1u << (e - 1u);
}

// Нечётный множитель (золотое сечение) - перестановка номеров по модулю
// степени двойки: номеров scatter_items, лишние за span пропускаются.
inline constexpr uint32_t kScatterMul = 0x9e3779b1u;
inline uint32_t scatter_items(const MemTest& t) {
    return 1u << log2_of(t.span);
}
inline uint32_t scatter(const MemTest& t, uint32_t i) {
    return (i * kScatterMul) & (scatter_items(t) - 1u);
}

// Слово со своим номером: номер в разрядах 2-24, его инверсия в старших 7 -
// чужое слово при ошибке адреса видно и по номеру, и по инверсии.
inline uint32_t own_value(uint32_t w) {
    return (w << 2) | ((~w & 0x7fu) << 25);
}

// Метка значения шага AddrBus: старшая половина, номер разряда - в младшей.
inline constexpr uint32_t kAddrMark = 0xa5c30000u;
// Разведение значений случайных шагов: у каждого шага своя последовательность.
inline constexpr uint32_t kStepSalt = 0x632be5abu;

// Единиц записи в слове у шагов Bytes и Halves.
inline uint32_t units_per_word(MemStep step) {
    return step == MemStep::Bytes ? 4u : (step == MemStep::Halves ? 2u : 1u);
}

inline uint32_t value(const MemTest& t, uint32_t w) {
    switch (t.step) {
        case MemStep::Own:
            return own_value(w);
        case MemStep::OwnInv:
            return ~own_value(w);
        case MemStep::Checker:
            return (w & 1u) != 0 ? 0xaaaaaaaau : 0x55555555u;
        case MemStep::CheckerInv:
            return (w & 1u) != 0 ? 0x55555555u : 0xaaaaaaaau;
        case MemStep::Bytes: {
            uint32_t v = 0;
            for (uint32_t b = 0; b < 4u; ++b) {
                v |= (mix32(w * 4u + b + t.seed) & 0xffu) << (8u * b);
            }
            return v;
        }
        case MemStep::Halves:
            return (mix32(w * 2u + t.seed) & 0xffffu) | (mix32(w * 2u + 1u + t.seed) << 16);
        default:
            return mix32(w + t.seed + static_cast<uint32_t>(t.step) * kStepSalt);
    }
}

inline void check(MemTest& t, uint32_t w, uint32_t wrote, uint32_t read) {
    if (wrote == read) return;
    if (t.errors == 0) t.first = {w, wrote, read, t.step};
    if (t.errors != UINT32_MAX) ++t.errors;
    t.bad_bits |= wrote ^ read;
}

inline bool two_pass(MemStep s) {
    return s != MemStep::DataBus && s != MemStep::Turnaround;
}

// Элементов в проходе шага.
inline uint32_t items(const MemTest& t) {
    switch (t.step) {
        case MemStep::DataBus:
            return kDataSpots * 32u;
        case MemStep::AddrBus:
            return log2_of(t.words) + 1u;
        case MemStep::Bytes:
        case MemStep::Halves:
            return t.verify ? t.span : t.span * units_per_word(t.step);
        case MemStep::Scatter:
            return t.verify ? t.span : scatter_items(t);
        default:
            return t.span;
    }
}

template <class M>
void item(MemTest& t, M& m, uint32_t i) {
    switch (t.step) {
        case MemStep::DataBus: {
            const uint32_t w   = data_spot(t, i / 32u);
            const uint32_t bit = 1u << (i % 32u);
            m.wr(w, bit);
            check(t, w, bit, m.rd(w));
            m.wr(w, ~bit);
            check(t, w, ~bit, m.rd(w));
            return;
        }
        case MemStep::AddrBus: {
            const uint32_t w = addr_spot(i);
            const uint32_t v = kAddrMark | i;
            if (t.verify) {
                check(t, w, v, m.rd(w));
            } else {
                m.wr(w, v);
            }
            return;
        }
        case MemStep::Bytes:
            if (t.verify) {
                check(t, i, value(t, i), m.rd(i));
            } else {
                m.wr8(i, static_cast<uint8_t>(mix32(i + t.seed))); // байт i слова value(t, i / 4)
            }
            return;
        case MemStep::Halves:
            if (t.verify) {
                check(t, i, value(t, i), m.rd(i));
            } else {
                m.wr16(i, static_cast<uint16_t>(mix32(i + t.seed))); // полуслово i слова value(t, i / 2)
            }
            return;
        case MemStep::CachedWrite:
            if (t.verify) {
                check(t, i, value(t, i), m.rd(i));
            } else {
                m.wr_cached(i, value(t, i));
            }
            return;
        case MemStep::CachedRead:
            if (t.verify) {
                check(t, i, value(t, i), m.rd_cached(i));
            } else {
                m.wr(i, value(t, i));
            }
            return;
        case MemStep::Scatter:
            if (t.verify) {
                check(t, i, value(t, i), m.rd(i));
            } else {
                const uint32_t w = scatter(t, i);
                if (w < t.span) m.wr(w, value(t, w));
            }
            return;
        case MemStep::Turnaround: {
            const uint32_t v = value(t, i);
            m.wr(i, v);
            check(t, i, v, m.rd(i));
            return;
        }
        default:
            if (t.verify) {
                check(t, i, value(t, i), m.rd(i));
            } else {
                m.wr(i, value(t, i));
            }
            return;
    }
}

template <class M>
void advance(MemTest& t, M& m) {
    t.i = 0;
    if (!t.verify && two_pass(t.step)) {
        t.verify = true;
        // Записанное через кэш - в память; записанное мимо него - не из
        // старых строк.
        if (t.step == MemStep::CachedWrite || t.step == MemStep::CachedRead) m.sync();
        return;
    }
    t.verify = false;
    t.step   = static_cast<MemStep>(static_cast<uint32_t>(t.step) + 1u);
}

} // namespace mem_test_detail

inline void mem_test_start(MemTest& t, uint32_t words, uint32_t span, uint32_t seed) {
    t       = MemTest{};
    t.words = words;
    t.span  = span < words ? span : words;
    t.seed  = seed;
    t.step  = MemStep::DataBus;
}

template <class M>
bool mem_test_step(MemTest& t, M& m, uint32_t budget) {
    using namespace mem_test_detail;
    while (t.step != MemStep::Done && budget != 0) {
        const uint32_t n    = items(t);
        const uint32_t end  = n - t.i > budget ? t.i + budget : n;
        budget             -= end - t.i;
        for (; t.i < end; ++t.i) {
            item(t, m, t.i);
        }
        if (t.i == n) advance(t, m);
    }
    return t.step == MemStep::Done;
}

// Пройдено, тысячные: по половине на проход каждого шага.
inline uint32_t mem_test_permille(const MemTest& t) {
    if (t.step == MemStep::Done) return 1000;
    const uint32_t n    = mem_test_detail::items(t);
    const uint32_t half = static_cast<uint32_t>(t.step) * 2u + (t.verify ? 1u : 0u);
    return (half * 1000u + (n != 0 ? t.i * 1000u / n : 0u)) / (kMemSteps * 2u);
}

// Линии DQ0..DQ3 с ошибками: в QPI разряд b идёт по линии b % 4.
inline uint8_t mem_test_dq(uint32_t bad_bits) {
    uint32_t dq = 0;
    for (uint32_t n = 0; n < 8u; ++n) {
        dq |= (bad_bits >> (4u * n)) & 0xfu;
    }
    return static_cast<uint8_t>(dq);
}

} // namespace util
