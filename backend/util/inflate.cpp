// SPDX-License-Identifier: MIT
#include "util/inflate.h"

#include <initializer_list>

namespace util {

namespace {

constexpr int kMaxBits             = 15;
constexpr int kLitCodes            = 288;
constexpr int kDistCodes           = 30;
constexpr uint32_t kServiceSymbols = 4096;

enum InflatePhase : uint8_t { kHeader, kCodes, kStored, kDone, kBad };

struct Stream {
    const uint8_t* src;
    size_t len, at;
    uint32_t bits;
    int nbits;
    bool cut; // вход кончился посреди единицы разбора

    // n младших разрядов потока, n до 16; за концом входа - cut.
    uint32_t take(int n) {
        while (nbits < n) {
            if (at == len) {
                cut = true;
                return 0;
            }
            bits  |= static_cast<uint32_t>(src[at++]) << nbits;
            nbits += 8;
        }
        const uint32_t v   = bits & ((1u << n) - 1u);
        bits             >>= n;
        nbits             -= n;
        return v;
    }
};

// Место во входе до единицы разбора: вход кончился посреди неё - разбор
// возвращается сюда и ждёт следующего куска.
struct Mark {
    size_t at;
    uint32_t bits;
    int nbits;
};

Mark mark(const Stream& s) {
    return Mark{s.at, s.bits, s.nbits};
}

void back(Stream& s, const Mark& m) {
    s.at    = m.at;
    s.bits  = m.bits;
    s.nbits = m.nbits;
    s.cut   = false;
}

// false - длины не образуют полного кода (перебор или недобор).
bool build(InflateCode& c, const uint8_t* lengths, int n) {
    for (uint16_t& k : c.count) {
        k = 0;
    }
    for (int i = 0; i < n; i++) {
        c.count[lengths[i]]++;
    }
    int left = 1;
    for (int len = 1; len <= kMaxBits; len++) {
        left = left * 2 - c.count[len];
        if (left < 0) return false;
    }
    uint16_t offs[kMaxBits + 1];
    offs[1] = 0;
    for (int len = 1; len < kMaxBits; len++) {
        offs[len + 1] = static_cast<uint16_t>(offs[len] + c.count[len]);
    }
    for (int i = 0; i < n; i++) {
        if (lengths[i] != 0) c.symbol[offs[lengths[i]]++] = static_cast<uint16_t>(i);
    }
    // Недобор допустим только у кода из одного символа (расстояния).
    return left == 0 || n - c.count[0] == 1;
}

// Символ по коду; -1 - кода такой длины нет или вход кончился (cut).
int decode(Stream& s, const InflateCode& c) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= kMaxBits; len++) {
        code |= static_cast<int>(s.take(1));
        if (s.cut) return -1;
        const int count = c.count[len];
        if (code - count < first) return c.symbol[index + (code - first)];
        index  += count;
        first   = (first + count) * 2;
        code  <<= 1;
    }
    return -1;
}

// clang-format off
constexpr uint16_t kLenBase[29]   = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLenExtra[29]   = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[30]  = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[30]  = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr uint8_t kLengthOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
// clang-format on

void fixed(Inflater& z) {
    uint8_t* const lengths = z.work->lengths;
    for (int i = 0; i < kLitCodes; i++) {
        lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
    }
    build(z.lit, lengths, kLitCodes);
    for (int i = 0; i < kDistCodes; i++) {
        lengths[i] = 5;
    }
    build(z.dist, lengths, kDistCodes);
}

// false - таблица испорчена; при cut вызывающий откатывается к заголовку блока.
bool dynamic(Inflater& z, Stream& s) {
    uint8_t* const lengths = z.work->lengths;
    const int nlen = static_cast<int>(s.take(5)) + 257, ndist = static_cast<int>(s.take(5)) + 1, ncode = static_cast<int>(s.take(4)) + 4;
    if (s.cut) return true;
    if (nlen > 286 || ndist > kDistCodes) return false;
    for (int i = 0; i < 19; i++) {
        lengths[kLengthOrder[i]] = i < ncode ? static_cast<uint8_t>(s.take(3)) : uint8_t{0};
    }
    if (s.cut) return true;
    // Код длин кодов - в таблице литералов, пока она не нужна.
    if (!build(z.lit, lengths, 19)) return false;
    for (int i = 0; i < nlen + ndist;) {
        const int sym = decode(s, z.lit);
        if (s.cut) return true;
        if (sym < 0) return false;
        if (sym < 16) {
            lengths[i++] = static_cast<uint8_t>(sym);
            continue;
        }
        if (sym == 16 && i == 0) return false;
        const uint8_t value = sym == 16 ? lengths[i - 1] : uint8_t{0};
        int repeat          = sym == 16 ? 3 + static_cast<int>(s.take(2)) : sym == 17 ? 3 + static_cast<int>(s.take(3)) : 11 + static_cast<int>(s.take(7));
        if (s.cut) return true;
        if (i + repeat > nlen + ndist) return false;
        for (; repeat != 0; repeat--) {
            lengths[i++] = value;
        }
    }
    return lengths[256] != 0 && build(z.lit, lengths, nlen) && build(z.dist, lengths + nlen, ndist);
}

// Заголовок блока целиком: тип, у динамического - таблица, у хранимого -
// длина. false - поток испорчен; cut - откат к началу заголовка.
bool header(Inflater& z, Stream& s) {
    z.last              = s.take(1) != 0;
    const uint32_t type = s.take(2);
    if (s.cut) return true;
    if (type == 3) return false;
    if (type == 1) {
        fixed(z);
        z.phase = kCodes;
        return true;
    }
    if (type == 2) {
        if (!dynamic(z, s)) return false;
        if (!s.cut) z.phase = kCodes;
        return true;
    }
    // Хранимый: до границы байта, длина и её дополнение.
    s.bits  = 0;
    s.nbits = 0;
    if (s.len - s.at < 4) {
        s.cut = true;
        return true;
    }
    const uint32_t n = static_cast<uint32_t>(s.src[s.at] | (s.src[s.at + 1] << 8));
    if (n != (~static_cast<uint32_t>(s.src[s.at + 2] | (s.src[s.at + 3] << 8)) & 0xffffu)) return false;
    s.at          += 4;
    z.stored_left  = n;
    z.phase        = kStored;
    return true;
}

} // namespace

void inflater_init(Inflater& z, uint8_t* dst, size_t dst_cap, InflateWork& work) {
    z             = Inflater{};
    z.dst         = dst;
    z.cap         = dst_cap;
    z.work        = &work;
    z.lit.symbol  = work.lit_symbol;
    z.dist.symbol = work.dist_symbol;
}

InflateStatus inflate_run(Inflater& z, const uint8_t* src, size_t len, void (*service)(void*), void* user) {
    Stream s{src, len, z.at, z.bits, z.nbits, false};
    uint32_t until = kServiceSymbols;
    auto keep      = [&](InflateStatus st) {
        z.at    = s.at;
        z.bits  = s.bits;
        z.nbits = s.nbits;
        if (st == InflateStatus::Bad) z.phase = kBad;
        return st;
    };
    for (;;) {
        if (z.phase == kDone) return keep(InflateStatus::Done);
        if (z.phase == kBad) return keep(InflateStatus::Bad);
        if (z.phase == kHeader) {
            const Mark m = mark(s);
            if (!header(z, s)) return keep(InflateStatus::Bad);
            if (s.cut) {
                back(s, m);
                z.phase = kHeader;
                return keep(InflateStatus::More);
            }
            continue;
        }
        if (z.phase == kStored) {
            const size_t have = s.len - s.at;
            const size_t n    = z.stored_left < have ? z.stored_left : have;
            if (n > z.cap - z.out) return keep(InflateStatus::Bad);
            for (size_t i = 0; i < n; i++) {
                z.dst[z.out++] = s.src[s.at++];
            }
            z.stored_left -= static_cast<uint32_t>(n);
            if (z.stored_left != 0) return keep(InflateStatus::More);
            z.phase = z.last ? kDone : kHeader;
            continue;
        }
        // Коды: символ или пара длина-расстояние - единица разбора.
        for (;;) {
            if (service != nullptr && --until == 0) {
                until = kServiceSymbols;
                service(user);
            }
            const Mark m  = mark(s);
            const int sym = decode(s, z.lit);
            if (s.cut) {
                back(s, m);
                return keep(InflateStatus::More);
            }
            if (sym < 0) return keep(InflateStatus::Bad);
            if (sym < 256) {
                if (z.out == z.cap) return keep(InflateStatus::Bad);
                z.dst[z.out++] = static_cast<uint8_t>(sym);
                continue;
            }
            if (sym == 256) {
                z.phase = z.last ? kDone : kHeader;
                break;
            }
            if (sym >= 257 + 29) return keep(InflateStatus::Bad);
            const size_t n = kLenBase[sym - 257] + s.take(kLenExtra[sym - 257]);
            const int d    = decode(s, z.dist);
            const size_t b = (d < 0 || d >= kDistCodes) ? 0 : kDistBase[d] + s.take(kDistExtra[d]);
            if (s.cut) {
                back(s, m);
                return keep(InflateStatus::More);
            }
            if (d < 0 || d >= kDistCodes || b > z.out || n > z.cap - z.out) return keep(InflateStatus::Bad);
            for (size_t i = 0; i < n; i++, z.out++) {
                z.dst[z.out] = z.dst[z.out - b];
            }
        }
    }
}

size_t inflate(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, InflateWork& work, void (*service)(void*), void* user) {
    Inflater z;
    inflater_init(z, dst, dst_cap, work);
    return inflate_run(z, src, src_len, service, user) == InflateStatus::Done ? z.out : 0;
}

bool gzip_header(const uint8_t* src, size_t len, size_t& data_at) {
    if (len < 10 || src[0] != 0x1f || src[1] != 0x8b || src[2] != 8) return false;
    const uint8_t flags = src[3];
    size_t at           = 10;
    if ((flags & 0x04u) != 0) { // дополнительное поле
        if (at + 2 > len) return false;
        at += 2u + static_cast<size_t>(src[at] | (src[at + 1] << 8));
    }
    for (const uint8_t text : {uint8_t{0x08}, uint8_t{0x10}}) { // имя, комментарий
        if ((flags & text) == 0) continue;
        while (at < len && src[at] != 0) {
            at++;
        }
        at++;
    }
    if ((flags & 0x02u) != 0) at += 2; // сумма заголовка
    if (at > len) return false;
    data_at = at;
    return true;
}

bool gzip_parse(const uint8_t* src, size_t len, size_t& data_at, uint32_t& out_len) {
    if (len < 18 || !gzip_header(src, len, data_at) || data_at + 8 > len) return false;
    out_len = static_cast<uint32_t>(src[len - 4]) | (static_cast<uint32_t>(src[len - 3]) << 8) | (static_cast<uint32_t>(src[len - 2]) << 16) |
              (static_cast<uint32_t>(src[len - 1]) << 24);
    return true;
}

} // namespace util
