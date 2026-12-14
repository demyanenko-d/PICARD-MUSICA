// SPDX-License-Identifier: MIT
#include "core/chiptune/lh5.h"

namespace soundsinth::chiptune {

namespace {

// Разрядность числа длин (и одиночного символа) у трёх деревьев блока.
constexpr uint32_t kTempBits   = 5;
constexpr uint32_t kCodeBits   = 9;
constexpr uint32_t kOffsetBits = 4;
// Команда 256 - повтор kMinMatch байт, дальше на байт больше.
constexpr uint32_t kMinMatch = 3;

// Биты со старшего бита байта; нехватка входа - err.
struct Bits {
    const uint8_t* p;
    const uint8_t* end;
    uint32_t buf = 0;
    uint32_t cnt = 0;
    bool err     = false;

    uint32_t get(uint32_t n) {
        while (cnt < n) {
            if (p == end) {
                err = true;
                return 0;
            }
            buf  = buf << 8 | *p++;
            cnt += 8;
        }
        cnt -= n;
        return n == 0 ? 0u : (buf >> cnt) & ((1u << n) - 1u);
    }
};

using Tree = Lh5Work::Tree;

// Канонический код по длинам: короткие коды раньше, внутри длины - по
// номеру символа. false - длин больше, чем помещается кодов.
bool build(Tree& t, const uint8_t* len, uint32_t n) {
    t.single = -1;
    for (uint16_t& c : t.count) {
        c = 0;
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (len[i] > Lh5Work::kMaxBits) return false;
        ++t.count[len[i]];
    }
    int32_t left = 1;
    for (uint32_t l = 1; l <= Lh5Work::kMaxBits; ++l) {
        left = left * 2 - t.count[l];
        if (left < 0) return false;
    }
    uint16_t offs[Lh5Work::kMaxBits + 1];
    offs[1] = 0;
    for (uint32_t l = 1; l < Lh5Work::kMaxBits; ++l) {
        offs[l + 1] = static_cast<uint16_t>(offs[l] + t.count[l]);
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (len[i] != 0) t.symbol[offs[len[i]]++] = static_cast<uint16_t>(i);
    }
    return true;
}

// Символ дерева; < 0 - вход кончился или кода нет.
int32_t decode(Bits& b, const Tree& t) {
    if (t.single >= 0) return t.single;
    int32_t code = 0, first = 0, index = 0;
    for (uint32_t l = 1; l <= Lh5Work::kMaxBits; ++l) {
        code |= static_cast<int32_t>(b.get(1));
        if (b.err) return -1;
        const int32_t count = t.count[l];
        if (code - count < first) return t.symbol[index + code - first];
        index  += count;
        first   = (first + count) << 1;
        code  <<= 1;
    }
    return -1;
}

// Длина кода: 3 бита, у 7 - ещё по единице на каждый бит 1 до бита 0.
uint32_t length(Bits& b) {
    uint32_t l = b.get(3);
    if (l == 7) {
        while (b.get(1) == 1 && !b.err && l <= Lh5Work::kMaxBits) {
            ++l;
        }
    }
    return l;
}

// Дерево из n длин по bits_n битам числа; n == 0 - один символ. skip3 -
// после третьей длины 2 бита числа нулевых длин.
bool table(Bits& b, Tree& t, uint8_t* len, uint32_t bits_n, uint32_t max, bool skip3) {
    uint32_t n = b.get(bits_n);
    if (n == 0) {
        t.single = static_cast<int16_t>(b.get(bits_n));
        return !b.err;
    }
    n = n < max ? n : max;
    for (uint32_t i = 0; i < n;) {
        const uint32_t l = length(b);
        if (l > Lh5Work::kMaxBits) return false;
        len[i++] = static_cast<uint8_t>(l);
        if (skip3 && i == 3) {
            for (uint32_t k = b.get(2); k != 0 && i < n; --k) {
                len[i++] = 0;
            }
        }
    }
    return !b.err && build(t, len, n);
}

// Дерево команд: длины кодами вспомогательного дерева, 0..2 - пропуски.
bool code_table(Bits& b, Lh5Work& w) {
    uint32_t n = b.get(kCodeBits);
    if (n == 0) {
        w.code.single = static_cast<int16_t>(b.get(kCodeBits));
        return !b.err;
    }
    n = n < Lh5Work::kCodes ? n : Lh5Work::kCodes;
    for (uint32_t i = 0; i < n;) {
        const int32_t c = decode(b, w.aux);
        if (c < 0) return false;
        uint32_t zeros = c == 0 ? 1u : c == 1 ? b.get(4) + 3u : c == 2 ? b.get(9) + 20u : 0u;
        if (zeros == 0) {
            // У дерева из одного символа номер до 31, длина выходит за kMaxBits.
            if (static_cast<uint32_t>(c) - 2u > Lh5Work::kMaxBits) return false;
            w.len[i++] = static_cast<uint8_t>(c - 2);
            continue;
        }
        for (; zeros != 0 && i < n; --zeros) {
            w.len[i++] = 0;
        }
    }
    return !b.err && build(w.code, w.len, n);
}

// Вспомогательное дерево (длины деревьев команд) и дерево смещений.
bool temp_table(Bits& b, Lh5Work& w) {
    return table(b, w.aux, w.len, kTempBits, Lh5Work::kTemp, true);
}
bool offset_table(Bits& b, Lh5Work& w) {
    return table(b, w.aux, w.len, kOffsetBits, Lh5Work::kOffsets, false);
}

} // namespace

uint32_t lh5_unpack(const uint8_t* in, uint32_t size, uint8_t* out, uint32_t cap, Lh5Work& w) {
    Bits b{in, in + size};
    uint32_t at = 0, remaining = 0;
    while (at < cap) {
        while (remaining == 0) {
            remaining = b.get(16);
            if (b.err) return at;
            if (!temp_table(b, w) || !code_table(b, w) || !offset_table(b, w)) {
                return b.err ? at : 0u;
            }
        }
        --remaining;
        const int32_t c = decode(b, w.code);
        if (c < 0) return b.err ? at : 0u;
        if (c < 256) {
            out[at++] = static_cast<uint8_t>(c);
            continue;
        }
        const int32_t s = decode(b, w.aux);
        if (s < 0) return b.err ? at : 0u;
        const uint32_t offset = s <= 1 ? static_cast<uint32_t>(s) : b.get(static_cast<uint32_t>(s) - 1u) + (1u << (s - 1));
        if (b.err) return at;
        const uint32_t dist = offset + 1u;
        for (uint32_t n = static_cast<uint32_t>(c) - 256u + kMinMatch; n != 0 && at < cap; --n, ++at) {
            out[at] = at >= dist ? out[at - dist] : static_cast<uint8_t>(' ');
        }
    }
    return at;
}

} // namespace soundsinth::chiptune
