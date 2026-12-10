// SPDX-License-Identifier: MIT
#include "util/lz_block.h"

#include <cstring>

namespace util {

namespace {

constexpr uint32_t kMinMatch = 4;

uint32_t read32(const uint8_t* p) {
    return p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
}

uint32_t hash_of(uint32_t v) {
    return (v * 2654435761u) >> (32u - kLzHashBits);
}

// Длина сверх 15 - байтами по 255 и остатком. false - не влезло.
bool put_length(uint8_t* dst, uint32_t cap, uint32_t& op, uint32_t len) {
    for (; len >= 255u; len -= 255u) {
        if (op >= cap) return false;
        dst[op++] = 255u;
    }
    if (op >= cap) return false;
    dst[op++] = static_cast<uint8_t>(len);
    return true;
}

// Последовательность: литералы src[from..to) и ссылка (match 0 - нет).
bool put_sequence(const uint8_t* src, uint32_t from, uint32_t to, uint32_t match, uint32_t offset, uint8_t* dst, uint32_t cap, uint32_t& op) {
    const uint32_t lit = to - from;
    const uint32_t ml  = match != 0 ? match - kMinMatch : 0u;
    if (op >= cap) return false;
    dst[op++] = static_cast<uint8_t>((lit < 15u ? lit : 15u) << 4 | (ml < 15u ? ml : 15u));
    if (lit >= 15u && !put_length(dst, cap, op, lit - 15u)) return false;
    if (op + lit > cap) return false;
    std::memcpy(dst + op, src + from, lit);
    op += lit;
    if (match == 0) return true;
    if (op + 2u > cap) return false;
    dst[op++] = static_cast<uint8_t>(offset);
    dst[op++] = static_cast<uint8_t>(offset >> 8);
    return ml < 15u || put_length(dst, cap, op, ml - 15u);
}

// Длина продолжением: 15 и байты до первого не 255. false - вход кончился.
bool get_length(const uint8_t* src, uint32_t n, uint32_t& ip, uint32_t& len) {
    if (len != 15u) return true;
    for (;;) {
        if (ip >= n) return false;
        const uint8_t b  = src[ip++];
        len             += b;
        if (b != 255u) return true;
    }
}

} // namespace

uint32_t lz_compress(const uint8_t* src, uint32_t n, uint8_t* dst, uint32_t cap, uint16_t* hash) {
    if (n > kLzBlockMax) return 0;
    // В таблице - позиция + 1, ноль - пусто.
    std::memset(hash, 0, kLzHashEntries * sizeof(uint16_t));
    uint32_t ip = 0, anchor = 0, op = 0;
    while (ip + kMinMatch <= n) {
        const uint32_t v    = read32(src + ip);
        uint16_t& slot      = hash[hash_of(v)];
        const uint32_t cand = slot;
        slot                = static_cast<uint16_t>(ip + 1u);
        if (cand == 0 || read32(src + cand - 1u) != v) {
            ++ip;
            continue;
        }
        const uint32_t from = cand - 1u;
        uint32_t len        = kMinMatch;
        while (ip + len < n && src[from + len] == src[ip + len]) {
            ++len;
        }
        if (!put_sequence(src, anchor, ip, len, ip - from, dst, cap, op)) return 0;
        // Позиции внутри ссылки - в таблицу: следующая строка журнала ищет
        // начало повтора и там.
        for (uint32_t k = ip + 1u; k + kMinMatch <= n && k < ip + len; ++k) {
            hash[hash_of(read32(src + k))] = static_cast<uint16_t>(k + 1u);
        }
        ip     += len;
        anchor  = ip;
    }
    if (!put_sequence(src, anchor, n, 0, 0, dst, cap, op)) return 0;
    return op;
}

uint32_t lz_decompress(const uint8_t* src, uint32_t n, uint8_t* dst, uint32_t cap) {
    uint32_t ip = 0, op = 0;
    while (ip < n) {
        const uint8_t token = src[ip++];
        uint32_t lit        = token >> 4;
        if (!get_length(src, n, ip, lit) || ip + lit > n || op + lit > cap) return 0;
        std::memcpy(dst + op, src + ip, lit);
        ip += lit;
        op += lit;
        if (ip == n) return op; // последняя - одни литералы
        if (ip + 2u > n) return 0;
        const uint32_t offset  = src[ip] | (uint32_t{src[ip + 1]} << 8);
        ip                    += 2u;
        uint32_t len           = token & 0x0fu;
        if (!get_length(src, n, ip, len)) return 0;
        len += kMinMatch;
        if (offset == 0 || offset > op || op + len > cap) return 0;
        // По байту: ссылка может перекрывать то, что сама пишет.
        for (uint32_t k = 0; k < len; ++k, ++op) {
            dst[op] = dst[op - offset];
        }
    }
    return op;
}

} // namespace util
