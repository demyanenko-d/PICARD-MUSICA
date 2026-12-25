// SPDX-License-Identifier: MIT
#include "core/chips/ws_audio.h"

#include <new>

namespace soundsinth::chips {

namespace {

// Порты: отсчёт PCM второго канала, режимы каналов, сдвиговый регистр шума.
constexpr uint32_t kPortPcm     = 0x89;
constexpr uint32_t kPortMode    = 0x90;
constexpr uint32_t kPortNoiseLo = 0x92;
constexpr uint32_t kPortNoiseHi = 0x93;
// Разряды kPortMode сверх включения каналов 0-3: PCM на втором, свип
// третьего, шум четвёртого.
constexpr uint8_t kModePcm   = 0x20u;
constexpr uint8_t kModeSweep = 0x40u;
constexpr uint8_t kModeNoise = 0x80u;
// Основная громкость: у Oswan - постоянная.
constexpr int32_t kMainVolume   = 2;
constexpr uint32_t kSweepClocks = 256; // тактов на шаг счётчика свипа

// Начальные значения портов 0x80-0xC8 у Oswan.
constexpr uint8_t kInitial[0x49] = {0xff, 0x07, 0xff, 0x07, 0xff, 0x07, 0xff, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
                                    0x4f, 0xff, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xdb, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00,
                                    0x00, 0x01, 0x00, 0x42, 0x00, 0x83, 0x00, 0x2f, 0x3f, 0xff, 0xff, 0x00, 0x00, 0x00, 0x00, 0xd1};
// Шум: LFSR 15 разрядов, отвод режима вместе с разрядом 7, XNOR, сдвиг влево
// (WSdev; MAME, Mednafen, ares). Длины режимов 0-7: 32767, 1953, 254, 217,
// 73, 63, 42, 28.
constexpr uint8_t kNoiseTap[8] = {14, 10, 13, 4, 8, 6, 9, 11};

} // namespace

void WsAudio::init(uint32_t clock) {
    new (this) WsAudio();
    clock_ = clock;
    for (uint32_t i = 0; i < sizeof(kInitial); i++) {
        write(static_cast<uint8_t>(0x80u + i), kInitial[i]);
    }
}

void WsAudio::write(uint8_t port, uint8_t value) {
    io(port) = value;
    switch (port) {
        case 0x80:
        case 0x81:
        case 0x82:
        case 0x83:
        case 0x84:
        case 0x85:
        case 0x86:
        case 0x87: {
            const uint32_t c   = (port - 0x80u) >> 1;
            const uint32_t reg = (static_cast<uint32_t>(io(0x81 + 2 * c)) << 8) | io(0x80 + 2 * c);
            if (c == 2) sweep_freq_ = static_cast<int32_t>(reg);
            ch_[c].period = period_of(reg);
            break;
        }
        case 0x88:
        case kPortPcm:
        case 0x8a:
        case 0x8b:
            ch_[port - 0x88u].lvol = (value >> 4) & 15;
            ch_[port - 0x88u].rvol = value & 15;
            break;
        case 0x8c:
            sweep_step_ = static_cast<int8_t>(value);
            break;
        case 0x8d:
            sweep_time_  = (value + 1) << 5;
            sweep_count_ = sweep_time_;
            break;
        case 0x8e:
            noise_type_ = value & 7;
            if ((value & 8u) != 0) noise_rng_ = 0;
            break;
        case 0x8f:
            for (uint32_t c = 0; c < kChannels; c++) {
                ch_[c].wave = (static_cast<uint32_t>(value) << 6) + 0x10u * c;
            }
            break;
        case 0x91:
            io(port) |= 0x80u;
            break;
        case 0x94:
            pcm_l_ = (value & 0xc) * 2;
            pcm_r_ = ((value << 2) & 0xc) * 2;
            break;
        default:
            break;
    }
}

// Свип третьего канала: шаг частоты раз в sweep_time тактов частоты вход / 256.
void WsAudio::sweep() {
    if (sweep_step_ == 0 || (io(kPortMode) & kModeSweep) == 0) return;
    if (sweep_count_ < 0) {
        sweep_count_  = sweep_time_;
        sweep_freq_   = (sweep_freq_ + sweep_step_) & 0x7ffu;
        ch_[2].period = period_of(static_cast<uint32_t>(sweep_freq_));
    }
    sweep_count_--;
}

void WsAudio::next(int32_t& l, int32_t& r) {
    const uint8_t mode  = io(kPortMode);
    sweep_clocks_      += kSampleClocks;
    if (sweep_clocks_ >= kSweepClocks) {
        sweep_clocks_ -= kSweepClocks;
        sweep();
    }
    int32_t sl = 0, sr = 0;
    for (uint32_t c = 0; c < kChannels; c++) {
        Channel& ch = ch_[c];
        if (c == 1 && (mode & kModePcm) != 0) {
            const int32_t w  = static_cast<int32_t>(io(kPortPcm)) - 0x80;
            sl              += pcm_l_ * w;
            sr              += pcm_r_ * w;
        } else if ((mode & (1u << c)) != 0) {
            uint32_t cnt = 0;
            if (ch.period != 0) {
                ch.clocks += kSampleClocks;
                cnt        = ch.clocks / ch.period;
                ch.clocks -= cnt * ch.period;
            }
            int32_t w = 0;
            if (c == 3 && (mode & kModeNoise) != 0) {
                for (; cnt > 0; cnt--) {
                    const int32_t o = (1 ^ (noise_rng_ >> 7) ^ (noise_rng_ >> kNoiseTap[noise_type_])) & 1;
                    noise_rng_      = ((noise_rng_ << 1) | o) & 0x7fff;
                }
                io(kPortNoiseLo) = static_cast<uint8_t>(noise_rng_ & 0xffu);
                io(kPortNoiseHi) = static_cast<uint8_t>((noise_rng_ >> 8) & 0x7fu);
                w                = (noise_rng_ & 1) != 0 ? 0x7f : -0x80;
            } else {
                ch.pos           = (ch.pos + cnt) & 0x1fu;
                const uint32_t a = (ch.wave & 0xfff0u) + (ch.pos >> 1);
                const uint8_t b  = a < kRam ? ram_[a] : 0;
                w                = ((ch.pos & 1u) == 0 ? (b << 4) & 0xf0 : b & 0xf0) - 0x80;
            }
            sl += ch.lvol * w;
            sr += ch.rvol * w;
        }
    }
    l = sl * kMainVolume;
    r = sr * kMainVolume;
}

uint32_t WsAudio::heard() const {
    uint32_t n = 0;
    for (uint32_t c = 0; c < kChannels; c++) {
        n += (io(kPortMode) & (1u << c)) != 0 && (ch_[c].lvol | ch_[c].rvol) != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
