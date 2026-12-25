// SPDX-License-Identifier: MIT
#include "core/chips/x1_010.h"

#include <new>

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
constexpr uint32_t kRegMask     = 0x1fffu; // память регистров и таблиц, 8 КБ

} // namespace

void X1010::init(uint32_t clock, RomRead rom) {
    new (this) X1010();
    clock_ = clock;
    rom_   = rom;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        update_steps(ch);
    }
}

void X1010::update_steps(uint32_t ch) {
    // NOLINTNEXTLINE(bugprone-integer-division): целое деление, как у VGMPlay
    const float rate   = static_cast<float>(clock_ / 512u);
    const uint8_t* c   = reg_ + ch * 8u;
    const uint32_t div = (c[0] & kFlagDiv2) != 0 ? 1u : 0u;
    if ((c[0] & kFlagWave) == 0) {
        uint32_t freq = c[2] >> div;
        if (freq == 0) freq = 4;
        step_[ch]  = static_cast<uint32_t>(static_cast<float>(clock_) / 8192.0f * static_cast<float>(freq) * (1u << kFreqBits) / rate + 0.5f);
        estep_[ch] = 0;
        return;
    }
    const uint32_t freq = ((static_cast<uint32_t>(c[3]) << 8) + c[2]) >> div;
    const float k       = static_cast<float>(clock_) / 128.0f / 1024.0f / 4.0f;
    step_[ch]           = static_cast<uint32_t>(k * static_cast<float>(freq) * (1u << kFreqBits) / rate + 0.5f);
    estep_[ch]          = static_cast<uint32_t>(k * static_cast<float>(c[4]) * (1u << kEnvBits) / rate + 0.5f);
}

void X1010::next(int32_t& l, int32_t& r) {
    l = r = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        uint8_t* const c = reg_ + ch * 8u;
        if ((c[0] & kFlagKeyOn) == 0) continue;
        if ((c[0] & kFlagWave) == 0) {
            // PCM из ПЗУ: начало и конец - по 4 КБ.
            const uint32_t start = c[4] * 0x1000u, end = (0x100u - c[5]) * 0x1000u;
            const auto delta = static_cast<uint32_t>(smp_[ch] >> kFreqBits);
            if (start + delta >= end) {
                c[0] &= static_cast<uint8_t>(~kFlagKeyOn);
                continue;
            }
            const int32_t data  = static_cast<int8_t>(rom_(start + delta));
            l                  += data * (((c[1] >> 4) & 15) * kVolBase) / 256;
            r                  += data * ((c[1] & 15) * kVolBase) / 256;
            smp_[ch]           += step_[ch];
        } else {
            // Волна 128 байт с огибающей.
            const uint32_t delta = env_[ch] >> kEnvBits;
            if ((c[0] & kFlagEnvOnce) != 0 && delta >= kTableStride) {
                c[0] &= static_cast<uint8_t>(~kFlagKeyOn);
                continue;
            }
            // Номер таблицы - весь байт регистра, адрес памяти 13 бит, как
            // у записи: номер больше 31 уходит по кругу, а не за reg_.
            const uint32_t vol  = reg_[(kEnvTable + c[5] * kTableStride + (delta & (kTableStride - 1u))) & kRegMask];
            const int32_t data  = static_cast<int8_t>(reg_[(kWaveTable + c[1] * kTableStride + ((smp_[ch] >> kFreqBits) & (kTableStride - 1u))) & kRegMask]);
            l                  += data * (static_cast<int32_t>((vol >> 4) & 15) * kVolBase) / 256;
            r                  += data * (static_cast<int32_t>(vol & 15) * kVolBase) / 256;
            smp_[ch]           += step_[ch];
            env_[ch]           += estep_[ch];
        }
    }
}

void X1010::write(uint32_t reg, uint8_t data) {
    reg               &= kRegMask;
    const uint32_t ch  = reg / 8u;
    if (ch < kChannels && (reg & 7u) == 0 && (reg_[reg] & kFlagKeyOn) == 0 && (data & kFlagKeyOn) != 0) {
        smp_[ch] = 0;
        env_[ch] = 0;
    }
    reg_[reg] = data;
    if (ch < kChannels && ((reg & 7u) == 0 || ((reg & 7u) >= 2 && (reg & 7u) <= 4))) update_steps(ch);
}

uint32_t X1010::heard() const {
    uint32_t n = 0;
    for (uint32_t ch = 0; ch < kChannels; ch++) {
        n += (reg_[ch * 8u] & 1u) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
