// SPDX-License-Identifier: MIT
#include "net/bridge/frame.h"

#include "util/le_bytes.h"

namespace net::bridge {

// По полубайту: таблица 32 Б, около 10 тактов на байт.
uint16_t crc16(const uint8_t* p, uint32_t n) {
    static constexpr uint16_t kTable[16] = {0x0000, 0x1021, 0x2042, 0x3063, 0x4084, 0x50a5, 0x60c6, 0x70e7,
                                            0x8108, 0x9129, 0xa14a, 0xb16b, 0xc18c, 0xd1ad, 0xe1ce, 0xf1ef};
    uint32_t crc                         = 0xffff;
    for (uint32_t i = 0; i < n; ++i) {
        crc = (crc << 4 ^ kTable[(crc >> 12 ^ p[i] >> 4) & 15u]) & 0xffffu;
        crc = (crc << 4 ^ kTable[(crc >> 12 ^ p[i]) & 15u]) & 0xffffu;
    }
    return static_cast<uint16_t>(crc);
}

uint32_t encode_frame(uint8_t* raw, uint32_t n, uint8_t* out) {
    const uint32_t body = 2u + n, bytes = body + 2u;
    util::put_le16(raw + body, crc16(raw, body));
    uint32_t code_at = 0, at = 1;
    for (uint32_t i = 0; i < bytes; ++i) {
        if (raw[i] != 0) out[at++] = raw[i];
        const uint32_t code = at - code_at;
        // Полная группа (255) нуля за собой не означает; последняя группа
        // кадра закрывается ниже.
        if (raw[i] != 0 && (code != 0xff || i + 1u == bytes)) continue;
        out[code_at] = static_cast<uint8_t>(code);
        code_at      = at++;
    }
    out[code_at] = static_cast<uint8_t>(at - code_at);
    out[at++]    = 0;
    return at;
}

bool FrameReader::finish(Frame& out) {
    const uint32_t n = at_;
    const bool whole = !lost_ && left_ == 0 && n >= 4u && crc16(raw_, n - 2u) == util::le16(raw_ + n - 2u);
    const bool empty = n == 0 && !lost_ && !zero_ && left_ == 0; // нули подряд
    at_              = 0;
    left_            = 0;
    zero_            = false;
    lost_            = false;
    if (whole) {
        out = {raw_[0], raw_[1], raw_ + 2, n - 4u};
    } else if (!empty) {
        ++damaged_;
    }
    return whole;
}

bool FrameReader::feed(const uint8_t* p, uint32_t n, uint32_t& used, Frame& out) {
    for (used = 0; used < n;) {
        const uint8_t b = p[used++];
        if (b == 0) {
            if (finish(out)) return true;
            continue;
        }
        if (lost_) continue;
        const bool code = left_ == 0;
        if (!code || zero_) {
            if (at_ == kFrameRaw) {
                lost_ = true;
                continue;
            }
            raw_[at_++] = code ? uint8_t{0} : b;
        }
        if (code) {
            left_ = static_cast<uint8_t>(b - 1u);
            zero_ = b != 0xff;
        } else {
            --left_;
        }
    }
    return false;
}

} // namespace net::bridge
