// SPDX-License-Identifier: MIT
#include "util/inflate.h"

#include <initializer_list>

#include "util/le_bytes.h"

namespace util {

namespace {

constexpr int kMaxBits             = 15;
constexpr int kLitCodes            = kInflateLitCodes;
constexpr int kDistCodes           = kInflateDistCodes;
constexpr uint32_t kServiceSymbols = 4096;

// RFC 1951: конец блока, первый символ длины и их число, предел литералов
// и длин в динамическом блоке, коды кода длин (16 - повтор прошлой длины,
// 17 и 18 - нули), типы блока.
constexpr int kEndOfBlock        = 256;
constexpr int kFirstLenSym       = 257;
constexpr int kLenSyms           = 29;
constexpr int kMaxLitLens        = 286;
constexpr int kCodeLenCodes      = 19;
constexpr int kRepeatPrev        = 16;
constexpr int kRepeatZero3       = 17;
constexpr uint32_t kBlockFixed   = 1;
constexpr uint32_t kBlockDynamic = 2;
constexpr uint32_t kBlockBad     = 3;

// RFC 1952: заголовок gzip, флаги, хвост (CRC32 и длина).
constexpr size_t kGzipHeadBytes    = 10;
constexpr size_t kGzipTailBytes    = 8;
constexpr uint8_t kGzipFlagHcrc    = 0x02;
constexpr uint8_t kGzipFlagExtra   = 0x04;
constexpr uint8_t kGzipFlagName    = 0x08;
constexpr uint8_t kGzipFlagComment = 0x10;

using P = InflatePhase;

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
constexpr uint16_t kLenBase[kLenSyms]   = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLenExtra[kLenSyms]   = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[kDistCodes]  = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[kDistCodes]  = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr uint8_t kLengthOrder[kCodeLenCodes] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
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

// Итог разбора единицы: готова, вход кончился посреди неё (вызывающий
// откатывается к её началу), поток испорчен.
enum class Parse : uint8_t { Ok, Cut, Bad };

// Таблица динамического блока.
Parse dynamic(Inflater& z, Stream& s) {
    uint8_t* const lengths = z.work->lengths;
    const int nlen         = static_cast<int>(s.take(5)) + kFirstLenSym;
    const int ndist        = static_cast<int>(s.take(5)) + 1;
    const int ncode        = static_cast<int>(s.take(4)) + 4;
    if (s.cut) return Parse::Cut;
    if (nlen > kMaxLitLens || ndist > kDistCodes) return Parse::Bad;
    for (int i = 0; i < kCodeLenCodes; i++) {
        lengths[kLengthOrder[i]] = i < ncode ? static_cast<uint8_t>(s.take(3)) : uint8_t{0};
    }
    if (s.cut) return Parse::Cut;
    // Код длин кодов - в таблице литералов, пока она не нужна.
    if (!build(z.lit, lengths, kCodeLenCodes)) return Parse::Bad;
    for (int i = 0; i < nlen + ndist;) {
        const int sym = decode(s, z.lit);
        if (s.cut) return Parse::Cut;
        if (sym < 0) return Parse::Bad;
        if (sym < kRepeatPrev) {
            lengths[i++] = static_cast<uint8_t>(sym);
            continue;
        }
        if (sym == kRepeatPrev && i == 0) return Parse::Bad;
        const uint8_t value = sym == kRepeatPrev ? lengths[i - 1] : uint8_t{0};
        int repeat          = sym == kRepeatPrev    ? 3 + static_cast<int>(s.take(2))
                              : sym == kRepeatZero3 ? 3 + static_cast<int>(s.take(3))
                                                    : 11 + static_cast<int>(s.take(7));
        if (s.cut) return Parse::Cut;
        if (i + repeat > nlen + ndist) return Parse::Bad;
        for (; repeat != 0; repeat--) {
            lengths[i++] = value;
        }
    }
    return lengths[kEndOfBlock] != 0 && build(z.lit, lengths, nlen) && build(z.dist, lengths + nlen, ndist) ? Parse::Ok : Parse::Bad;
}

// Заголовок блока целиком: тип, у динамического - таблица, у хранимого -
// длина.
Parse header(Inflater& z, Stream& s) {
    z.last              = s.take(1) != 0;
    const uint32_t type = s.take(2);
    if (s.cut) return Parse::Cut;
    if (type == kBlockBad) return Parse::Bad;
    if (type == kBlockFixed) {
        fixed(z);
        z.phase = P::Codes;
        return Parse::Ok;
    }
    if (type == kBlockDynamic) {
        const Parse r = dynamic(z, s);
        if (r == Parse::Ok) z.phase = P::Codes;
        return r;
    }
    // Хранимый: до границы байта, длина и её дополнение.
    s.bits  = 0;
    s.nbits = 0;
    if (s.len - s.at < 4) return Parse::Cut;
    const uint32_t n = le16(s.src + s.at);
    if (n != (~static_cast<uint32_t>(le16(s.src + s.at + 2)) & 0xffffu)) return Parse::Bad;
    s.at          += 4;
    z.stored_left  = n;
    z.phase        = P::Stored;
    return Parse::Ok;
}

// Заголовок с откатом: вход кончился посреди него - разбор встанет к его
// началу.
Parse run_header(Inflater& z, Stream& s) {
    const Mark m  = mark(s);
    const Parse r = header(z, s);
    if (r == Parse::Cut) {
        back(s, m);
        z.phase = P::Header;
    }
    return r;
}

// Хранимый блок: байты как есть, сколько есть во входе.
Parse run_stored(Inflater& z, Stream& s) {
    const size_t have = s.len - s.at;
    const size_t n    = z.stored_left < have ? z.stored_left : have;
    if (n > z.cap - z.out) return Parse::Bad;
    for (size_t i = 0; i < n; i++) {
        z.dst[z.out++] = s.src[s.at++];
    }
    z.stored_left -= static_cast<uint32_t>(n);
    if (z.stored_left != 0) return Parse::Cut;
    z.phase = z.last ? P::Done : P::Header;
    return Parse::Ok;
}

// Блок кодов: символ или пара длина-расстояние - единица разбора; до
// конца блока или входа. until - символов до вызова service.
Parse run_codes(Inflater& z, Stream& s, ServiceFn service, void* user, uint32_t& until) {
    for (;;) {
        if (service != nullptr && --until == 0) {
            until = kServiceSymbols;
            service(user);
        }
        const Mark m  = mark(s);
        const int sym = decode(s, z.lit);
        if (s.cut) {
            back(s, m);
            return Parse::Cut;
        }
        if (sym < 0) return Parse::Bad;
        if (sym < kEndOfBlock) {
            if (z.out == z.cap) return Parse::Bad;
            z.dst[z.out++] = static_cast<uint8_t>(sym);
            continue;
        }
        if (sym == kEndOfBlock) {
            z.phase = z.last ? P::Done : P::Header;
            return Parse::Ok;
        }
        if (sym >= kFirstLenSym + kLenSyms) return Parse::Bad;
        const size_t n = kLenBase[sym - kFirstLenSym] + s.take(kLenExtra[sym - kFirstLenSym]);
        const int d    = decode(s, z.dist);
        const size_t b = (d < 0 || d >= kDistCodes) ? 0 : kDistBase[d] + s.take(kDistExtra[d]);
        if (s.cut) {
            back(s, m);
            return Parse::Cut;
        }
        if (d < 0 || d >= kDistCodes || b > z.out || n > z.cap - z.out) return Parse::Bad;
        for (size_t i = 0; i < n; i++, z.out++) {
            z.dst[z.out] = z.dst[z.out - b];
        }
    }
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

InflateStatus inflate_run(Inflater& z, const uint8_t* src, size_t len, ServiceFn service, void* user) {
    Stream s{src, len, z.at, z.bits, z.nbits, false};
    uint32_t until = kServiceSymbols;
    auto keep      = [&](InflateStatus st) {
        z.at    = s.at;
        z.bits  = s.bits;
        z.nbits = s.nbits;
        if (st == InflateStatus::Bad) z.phase = P::Bad;
        return st;
    };
    for (;;) {
        Parse r = Parse::Ok;
        switch (z.phase) {
            case P::Done:
                return keep(InflateStatus::Done);
            case P::Bad:
                return keep(InflateStatus::Bad);
            case P::Header:
                r = run_header(z, s);
                break;
            case P::Stored:
                r = run_stored(z, s);
                break;
            case P::Codes:
                r = run_codes(z, s, service, user, until);
                break;
        }
        if (r == Parse::Cut) return keep(InflateStatus::More);
        if (r == Parse::Bad) return keep(InflateStatus::Bad);
    }
}

size_t inflate(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_cap, InflateWork& work, ServiceFn service, void* user) {
    Inflater z;
    inflater_init(z, dst, dst_cap, work);
    return inflate_run(z, src, src_len, service, user) == InflateStatus::Done ? z.out : 0;
}

bool gzip_header(const uint8_t* src, size_t len, size_t& data_at) {
    if (len < kGzipHeadBytes || src[0] != 0x1f || src[1] != 0x8b || src[2] != 8) return false;
    const uint8_t flags = src[3];
    size_t at           = kGzipHeadBytes;
    if ((flags & kGzipFlagExtra) != 0) {
        if (at + 2 > len) return false;
        at += 2u + le16(src + at);
    }
    for (const uint8_t text : {kGzipFlagName, kGzipFlagComment}) {
        if ((flags & text) == 0) continue;
        while (at < len && src[at] != 0) {
            at++;
        }
        at++;
    }
    if ((flags & kGzipFlagHcrc) != 0) at += 2;
    if (at > len) return false;
    data_at = at;
    return true;
}

bool gzip_parse(const uint8_t* src, size_t len, size_t& data_at, uint32_t& out_len) {
    if (len < kGzipHeadBytes + kGzipTailBytes || !gzip_header(src, len, data_at) || data_at + kGzipTailBytes > len) return false;
    out_len = le32(src + len - 4);
    return true;
}

} // namespace util
