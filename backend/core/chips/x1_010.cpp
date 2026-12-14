// SPDX-License-Identifier: MIT
#include "core/chips/x1_010.h"

namespace soundsinth::chips {

namespace {

constexpr int32_t kVolBase   = 2 * 32 * 256 / 30;
constexpr uint32_t kFreqBits = 14;
constexpr uint32_t kEnvBits  = 16;
// Регистр 0 канала: ключ, волна вместо PCM, огибающая один раз, частота / 2.
constexpr uint8_t kFlagKeyOn   = 0x01u;
constexpr uint8_t kFlagWave    = 0x02u;
constexpr uint8_t kFlagEnvOnce = 0x04u;
constexpr uint8_t kFlagDiv2    = 0x80u;
// Таблицы огибающих и волн в памяти регистров, по kTableStride байт.
constexpr uint32_t kEnvTable    = 0;
constexpr uint32_t kWaveTable   = 0x1000;
constexpr uint32_t kTableStride = 128;

} // namespace

void X1010::init(uint32_t clock, ReadFn read, void* ctx) {
    *this  = X1010{};
    clock_ = clock;
    read_  = read;
    ctx_   = ctx;
}

void X1010::next(int32_t& l, int32_t& r) {
    l = r = 0;
    // NOLINTNEXTLINE(bugprone-integer-division): целое деление, как у VGMPlay
    const float rate = static_cast<float>(clock_ / 512u);
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        uint8_t* const c = reg_ + ch * 8u;
        if ((c[0] & kFlagKeyOn) == 0) continue;
        const uint32_t div = (c[0] & kFlagDiv2) != 0 ? 1u : 0u;
        if ((c[0] & kFlagWave) == 0) {
            // PCM из ПЗУ: начало и конец - по 4 КБ.
            const uint32_t start = c[4] * 0x1000u, end = (0x100u - c[5]) * 0x1000u;
            uint32_t freq = c[2] >> div;
            if (freq == 0) freq = 4;
            const uint32_t step  = static_cast<uint32_t>(static_cast<float>(clock_) / 8192.0f * static_cast<float>(freq) * (1u << kFreqBits) / rate + 0.5f);
            const uint32_t delta = smp_[ch] >> kFreqBits;
            if (start + delta >= end) {
                c[0] &= static_cast<uint8_t>(~kFlagKeyOn);
                continue;
            }
            const int32_t data  = static_cast<int8_t>(read_(ctx_, start + delta));
            l                  += data * (((c[1] >> 4) & 15) * kVolBase) / 256;
            r                  += data * ((c[1] & 15) * kVolBase) / 256;
            smp_[ch]           += step;
        } else {
            // Волна 128 байт с огибающей.
            const uint32_t freq  = ((static_cast<uint32_t>(c[3]) << 8) + c[2]) >> div;
            const float k        = static_cast<float>(clock_) / 128.0f / 1024.0f / 4.0f;
            const uint32_t step  = static_cast<uint32_t>(k * static_cast<float>(freq) * (1u << kFreqBits) / rate + 0.5f);
            const uint32_t estep = static_cast<uint32_t>(k * static_cast<float>(c[4]) * (1u << kEnvBits) / rate + 0.5f);
            const uint32_t delta = env_[ch] >> kEnvBits;
            if ((c[0] & kFlagEnvOnce) != 0 && delta >= kTableStride) {
                c[0] &= static_cast<uint8_t>(~kFlagKeyOn);
                continue;
            }
            const uint32_t vol  = reg_[kEnvTable + c[5] * kTableStride + (delta & (kTableStride - 1u))];
            const int32_t data  = static_cast<int8_t>(reg_[kWaveTable + c[1] * kTableStride + ((smp_[ch] >> kFreqBits) & (kTableStride - 1u))]);
            l                  += data * (static_cast<int32_t>((vol >> 4) & 15) * kVolBase) / 256;
            r                  += data * (static_cast<int32_t>(vol & 15) * kVolBase) / 256;
            smp_[ch]           += step;
            env_[ch]           += estep;
        }
    }
}

void X1010::write(uint32_t reg, uint8_t data) {
    reg               &= 0x1fffu;
    const uint32_t ch  = reg / 8u;
    if (ch < kChannels && (reg & 7u) == 0 && (reg_[reg] & kFlagKeyOn) == 0 && (data & kFlagKeyOn) != 0) smp_[ch] = env_[ch] = 0;
    reg_[reg] = data;
}

uint32_t X1010::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        n += (reg_[ch * 8u] & 1u) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
