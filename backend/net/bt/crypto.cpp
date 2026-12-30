// SPDX-License-Identifier: MIT

#include "net/bt/crypto.h"

#include <cstring>

namespace net::bt {
namespace {

constexpr uint8_t times2(uint8_t v) {
    return static_cast<uint8_t>(v << 1 ^ ((v & 0x80u) != 0 ? 0x1b : 0));
}

// Умножение в поле GF(2^8), FIPS-197, 4.2.
constexpr uint8_t times(uint8_t a, uint8_t b) {
    uint8_t sum = 0;
    for (uint32_t bit = 0; bit < 8; ++bit) {
        if ((b >> bit & 1u) != 0) sum ^= a;
        a = times2(a);
    }
    return sum;
}

struct Sbox {
    uint8_t v[256];
};

// FIPS-197, 5.1.1: обратный элемент (степень 254, у нуля - ноль), затем каждый
// разряд складывается с четырьмя другими и с разрядом числа 0x63.
constexpr Sbox sbox_build() {
    Sbox s{};
    for (uint32_t i = 0; i < 256; ++i) {
        uint8_t power   = static_cast<uint8_t>(i);
        uint8_t inverse = 1;
        for (uint32_t k = 0; k < 7; ++k) { // 254 = 2 + 4 + ... + 128
            power   = times(power, power);
            inverse = times(inverse, power);
        }
        for (uint32_t bit = 0; bit < 8; ++bit) {
            uint32_t sum = 0x63u >> bit ^ inverse >> bit;
            for (uint32_t k = 4; k < 8; ++k) {
                sum ^= static_cast<uint32_t>(inverse >> (bit + k) % 8u);
            }
            s.v[i] = static_cast<uint8_t>(s.v[i] | (sum & 1u) << bit);
        }
    }
    return s;
}
constexpr Sbox kSbox = sbox_build();
static_assert(kSbox.v[0x53] == 0xed && kSbox.v[0x01] == 0x7c, "the example of FIPS-197");

// e() спецификации: те же 128 разрядов, но младшим байтом вперёд.
void encrypt_le(const uint8_t (&key)[16], uint8_t (&block)[16]) {
    uint8_t k[16], in[16], out[16];
    for (uint32_t i = 0; i < 16; ++i) {
        k[i]  = key[15u - i];
        in[i] = block[15u - i];
    }
    aes128(k, in, out);
    for (uint32_t i = 0; i < 16; ++i) {
        block[i] = out[15u - i];
    }
}

} // namespace

void aes128(const uint8_t (&key)[16], const uint8_t (&in)[16], uint8_t (&out)[16]) {
    uint8_t k[16], s[16];
    for (uint32_t i = 0; i < 16; ++i) {
        k[i] = key[i];
        s[i] = in[i] ^ key[i];
    }
    uint8_t rcon = 1;
    for (uint32_t round = 1; round <= 10; ++round) {
        // Подстановка вместе со сдвигом строк; столбец - четыре байта подряд.
        uint8_t t[16];
        for (uint32_t i = 0; i < 16; ++i) {
            t[i] = kSbox.v[s[(i + 4u * (i & 3u)) & 15u]];
        }
        for (uint32_t i = 0; i < 4; ++i) {
            k[i] ^= kSbox.v[k[12u + ((i + 1u) & 3u)]];
        }
        k[0] ^= rcon;
        rcon  = times2(rcon);
        for (uint32_t i = 4; i < 16; ++i) {
            k[i] ^= k[i - 4u];
        }
        for (uint32_t i = 0; i < 16; ++i) {
            const uint8_t* const c = t + (i & 12u);
            const uint8_t a        = t[i];
            const uint8_t b        = c[(i + 1u) & 3u];
            const uint8_t all      = c[0] ^ c[1] ^ c[2] ^ c[3];
            s[i]                   = static_cast<uint8_t>((round == 10 ? a : a ^ all ^ times2(a ^ b)) ^ k[i]);
        }
    }
    std::memcpy(out, s, sizeof(out));
}

void pairing_confirm(const uint8_t (&tk)[16], const uint8_t (&random)[16], const uint8_t (&req)[7], const uint8_t (&rsp)[7], const PairingAddresses& a,
                     uint8_t (&out)[16]) {
    uint8_t p1[16], p2[16] = {};
    p1[0] = a.initiator_type;
    p1[1] = a.responder_type;
    std::memcpy(p1 + 2, req, 7);
    std::memcpy(p1 + 9, rsp, 7);
    std::memcpy(p2, a.responder, 6);
    std::memcpy(p2 + 6, a.initiator, 6);
    for (uint32_t i = 0; i < 16; ++i) {
        out[i] = random[i] ^ p1[i];
    }
    encrypt_le(tk, out);
    for (uint32_t i = 0; i < 16; ++i) {
        out[i] ^= p2[i];
    }
    encrypt_le(tk, out);
}

void pairing_key(const uint8_t (&tk)[16], const uint8_t (&responder_random)[16], const uint8_t (&initiator_random)[16], uint8_t (&out)[16]) {
    std::memcpy(out, initiator_random, 8);
    std::memcpy(out + 8, responder_random, 8);
    encrypt_le(tk, out);
}

} // namespace net::bt
