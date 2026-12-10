// SPDX-License-Identifier: MIT
#include "core/chiptune/unpack.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader    = 12; // Hrust 1
constexpr uint32_t kLastBytes = 6;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | p[1] << 8);
}

// Поток Hrust 1 и MicroSpace. Слово битов берётся сразу, как кончилось прежнее: байты
// данных, прочитанные следом, идут уже за ним.
class Hrust1Stream {
public:
    Hrust1Stream(const uint8_t* p, uint32_t n) : p_(p), end_(p + n) { refill(); }
    bool eof() const { return p_ >= end_; }
    uint8_t byte() { return p_ < end_ ? *p_++ : 0; }
    uint32_t bit() {
        const uint32_t b   = (bits_ & mask_) != 0 ? 1u : 0u;
        mask_            >>= 1;
        if (mask_ == 0) refill();
        return b;
    }
    uint32_t bits(uint32_t n) {
        uint32_t v = 0;
        while (n-- != 0) {
            v = v << 1 | bit();
        }
        return v;
    }
    // Длина: пары битов складываются, пока пара 11 и сумма не 15.
    uint32_t len() {
        uint32_t len = 0, b = 3;
        while (b == 3 && len != 15) {
            b    = bits(2);
            len += b;
        }
        return len;
    }

private:
    void refill() {
        bits_  = byte();
        bits_ |= static_cast<uint32_t>(byte()) << 8;
        mask_  = 0x8000;
    }
    const uint8_t* p_;
    const uint8_t* end_;
    uint32_t bits_ = 0, mask_ = 0;
};

// Распакованное растёт в out; копии - из уже распакованного на dist назад.
struct Out {
    uint8_t* p;
    uint32_t cap;
    uint32_t n = 0;
    bool ok    = true;
    void put(uint8_t b) {
        if (n < cap) {
            p[n++] = b;
        } else {
            ok = false;
        }
    }
    void copy(uint32_t dist, uint32_t len) {
        if (dist == 0 || dist > n) {
            ok = false;
            return;
        }
        while (len-- != 0 && ok) {
            put(p[n - dist]);
        }
    }
    // Байт на dist назад, байт потока, снова байт на dist назад.
    void split(uint32_t dist, Hrust1Stream& s) {
        copy(dist, 1);
        put(s.byte());
        copy(dist, 1);
    }
};

uint32_t hrust1(const uint8_t* p, uint32_t avail, uint8_t* out) {
    if (avail <= kHeader + 2 || p[0] != 'H' || p[1] != 'R') return 0;
    const uint32_t size = le16(p + 2), packed = le16(p + 4);
    if (size <= kLastBytes || size > kUnpackLimit || packed <= kHeader || packed > avail) return 0;
    static constexpr uint8_t kHigh[] = {0, 0, 0xFC, 0xF8, 0xF0, 0xE0, 0xC0, 0x80};
    Hrust1Stream s(p + kHeader, packed - kHeader);
    Out o{out, kUnpackLimit};
    uint32_t ref_bits = 2; // разрядов старшего байта дальнего смещения
    o.put(s.byte());
    while (!s.eof() && o.ok && o.n < kUnpackLimit) {
        if (s.bit() != 0) {
            o.put(s.byte());
            continue;
        }
        uint32_t len = s.len();
        if (len == 0) {
            o.copy(8 - s.bits(3), 1);
            continue;
        }
        if (len == 1) {
            // Два байта; смещение по двум битам кода.
            const uint32_t code = s.bits(2);
            uint32_t dist       = 0;
            if (code == 2) {
                uint32_t b = s.byte();
                if (b >= 0xE0) {
                    b = ((b << 1 | 1) ^ 2) & 0xFF;
                    if (b == 0xFF) {
                        ++ref_bits;
                    } else {
                        o.split(0x100 + 15 - b, s);
                    }
                    continue;
                }
                dist = 0x100 - b;
            } else if (code == 3) {
                dist = 32 - s.bits(5);
            } else {
                dist = (code != 0 ? 0x200u : 0x300u) - s.byte();
            }
            o.copy(dist, 2);
            continue;
        }
        if (len == 3) {
            if (s.bit() != 0) {
                o.split(16 - s.bits(4), s);
                continue;
            }
            if (s.bit() != 0) {
                for (uint32_t n = 2 * (6 + s.bits(4)); n != 0; --n) {
                    o.put(s.byte());
                }
                continue;
            }
            len = s.bits(7);
            if (len == 15) break; // конец потока
            if (len < 15) len = len << 8 | s.byte();
        }
        if (len == 2) len = 3;
        const uint32_t code = s.bits(2);
        uint32_t dist       = 0;
        if (code == 1) {
            uint32_t b = s.byte();
            if (b >= 0xE0) {
                if (len > 3) return 0;
                o.split(0x100 + 15 - (((b << 1 | 1) ^ 3) & 0xFF), s);
                continue;
            }
            dist = 0x100 - b;
        } else if (code == 0) {
            dist = 0x200 - s.byte();
        } else if (code == 2) {
            dist = 32 - s.bits(5);
        } else {
            if (ref_bits >= sizeof(kHigh)) return 0;
            const uint32_t high = kHigh[ref_bits] + s.bits(ref_bits);
            dist                = 0x10000 - ((high << 8 | s.byte()) & 0xFFFF);
        }
        o.copy(dist, len);
    }
    for (uint32_t i = 0; i < kLastBytes; ++i) {
        o.put(p[6 + i]);
    }
    return o.ok ? o.n : 0;
}

// MicroSpace Packer: заголовок 16 байт, поток битов с 0x0E длиной Size - 2,
// за ним пять последних байт.
uint32_t msp(const uint8_t* p, uint32_t avail, uint8_t* out) {
    if (avail <= 16 || std::memcmp(p, "MsPk", 4) != 0) return 0;
    const uint32_t size = le16(p + 0x0A), last = le16(p + 4) + 1u - 5u, src = le16(p + 6);
    // Блок переносится вперёд (поток с адреса Src) или назад (конец у Src).
    if (last - size != src && last != src + 1u) return 0;
    if (size < 2 || 0x0Cu + size + 5u > avail) return 0;
    Hrust1Stream s(p + 0x0E, size - 2u);
    Out o{out, kUnpackMax};
    while (!s.eof() && o.ok && o.n < kUnpackLimit) {
        if (s.bit() == 0) {
            o.put(s.byte());
            continue;
        }
        uint32_t len = s.len() + 2u;
        if (len == 2) {
            o.copy(s.byte() + 1u, 2);
            continue;
        }
        if (len == 5) {
            const uint32_t b = s.byte();
            if (b == 0xFF) break;
            if (b == 0xFE) {
                len  = s.byte();
                len |= static_cast<uint32_t>(s.byte()) << 8;
            } else {
                len = b + 17u;
            }
        } else if (len > 5) {
            --len;
        }
        // Смещение: байт, перед ним - код старшего байта переменной длины.
        uint32_t high = 0;
        if (s.bit() == 0) {
            const uint32_t c1 = s.bits(3);
            const uint32_t c2 = c1 < 2 ? 0 : 2 * c1 + s.bit();
            const uint32_t c3 = c1 < 2 || c2 < 8 ? 0 : 2 * c2 + s.bit();
            const uint32_t c4 = c1 < 2 || c2 < 8 || c3 < 0x17 ? 0 : (2 * c3 + s.bit()) & 0x1Fu;
            high              = c1 < 2 ? c1 + 1 : c2 < 8 ? c2 - 1 : c3 < 0x17 ? c3 - 9 : c4 < 0x1F ? c4 : s.byte();
        }
        o.copy((high << 8 | s.byte()) + 1u, len);
    }
    const uint8_t* const rest = p + 0x0C + size;
    for (uint32_t i = 0; i < 5; ++i) {
        o.put(rest[i]);
    }
    return o.ok ? o.n : 0;
}

// ASC LZS Pack: код распаковщика, поток с 0x82 длиной Size.
// В шаблоне 0x100 - любой байт.
uint32_t lzs(const uint8_t* p, uint32_t avail, uint8_t* out) {
    static constexpr uint16_t kAny    = 0x100;
    static constexpr uint16_t kCode[] = {0xCD, kAny, kAny, kAny, 0xED, 0x73, kAny, kAny, 0x21, kAny, kAny, 0x11, kAny, kAny, 0x01, kAny, kAny, 0xD5, 0xED,
                                         0xB0, 0x21, kAny, kAny, 0x11, kAny, kAny, 0x01, kAny, kAny, 0xC9, 0xED, kAny, 0x21, kAny, kAny, 0x11, kAny, kAny,
                                         0x06, kAny, 0x7E, 0xCB, 0x7F, 0x20, 0x1D, 0xE6, kAny, 0x47, 0xED, 0x6F, 0xC6, kAny, 0x4F, 0x23, 0x7B, 0x96, 0x23,
                                         0xF9, 0x66, 0x6F, 0x7A, 0x98, 0x44, 0x67, 0x78, 0x06, kAny, 0xED, 0xB0, 0x60, 0x69, 0x39, 0x18, 0xDF};
    constexpr uint32_t kData          = 0x82;
    if (avail <= kData) return 0;
    for (uint32_t i = 0; i < sizeof(kCode) / sizeof(kCode[0]); ++i) {
        if (kCode[i] != kAny && kCode[i] != p[i]) return 0;
    }
    // Перенос данных ldir (0xB0) или lddr (0xB8) кончается на первом байте потока.
    const uint32_t dst = le16(p + 0x18), size = le16(p + 0x1B), dir = p[0x1F];
    if (size == 0 || (dir != 0xB0 && dir != 0xB8) || kData + size > avail) return 0;
    if ((dir == 0xB0 ? dst : (dst - size + 1u) & 0xFFFFu) != le16(p + 0x21)) return 0;
    const uint8_t* s         = p + kData;
    const uint8_t* const end = s + size;
    Out o{out, kUnpackMax};
    while (s < end && o.n < kUnpackLimit) {
        const uint32_t b = *s++;
        if (b == 0x80) break;
        if (s >= end) return 0;
        if ((b & 0xC0) == 0x80) {
            uint32_t len = b & 0x3Fu;
            for (; len != 0 && s < end; --len) {
                o.put(*s++);
            }
            if (len != 0) return 0;
        } else if ((b & 0xC0) == 0xC0) {
            const uint8_t fill = *s++;
            for (uint32_t len = (b & 0x3Fu) + 3u; len != 0; --len) {
                o.put(fill);
            }
        } else {
            o.copy((b & 0x0Fu) << 8 | *s++, (b >> 4) + 3u);
        }
        if (!o.ok) return 0;
    }
    while (s < end) {
        o.put(*s++); // хвост за концом потока - как есть
    }
    return o.ok ? o.n : 0;
}

} // namespace

uint32_t unpack(const uint8_t* p, uint32_t avail, uint8_t* out, const char** name) {
    struct Packer {
        const char* name;
        uint32_t (*unpack)(const uint8_t*, uint32_t, uint8_t*);
    };
    static constexpr Packer kPackers[] = {{"Hrust 1", hrust1}, {"MicroSpace", msp}, {"ASC LZS", lzs}};
    for (const Packer& k : kPackers) {
        const uint32_t n = k.unpack(p, avail, out);
        if (n == 0) continue;
        *name = k.name;
        return n;
    }
    return 0;
}

} // namespace soundsinth::chiptune
