// SPDX-License-Identifier: MIT
#include "core/chips/okim6295.h"

#include "core/chips/oki_adpcm.h"

namespace soundsinth::chips {

namespace {

constexpr int32_t kIndexShift[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
constexpr int32_t kVolume[16]    = {0x20, 0x16, 0x10, 0x0b, 0x08, 0x06, 0x04, 0x03, 0x02, 0, 0, 0, 0, 0, 0, 0};

} // namespace

void Okim6295::init(uint32_t clock, ReadFn read, void* ctx) {
    *this = Okim6295{};
    oki_diff_table(diff_);
    clock_ = clock & 0x7fffffffu;
    pin7_  = (clock & 0x80000000u) != 0;
    read_  = read;
    ctx_   = ctx;
}

// Адрес ПЗУ через банк 256 КБ или банки NMK112 (по 64 КБ, таблица сэмплов -
// своими банками по 256 байт).
uint8_t Okim6295::rom(uint32_t offset) const {
    uint32_t at = 0;
    if (nmk_mode_ == 0) {
        at = bank_ | offset;
    } else {
        uint32_t id = 0;
        if (offset < 0x400 && (nmk_mode_ & 0x80u) != 0) {
            id = offset >> 8;
            at = offset & 0x3ffu;
        } else {
            id = offset >> 16;
            at = offset & 0xffffu;
        }
        at |= static_cast<uint32_t>(nmk_bank_[id & 3u]) << 16;
    }
    return read_(ctx_, at);
}

int32_t Okim6295::next() {
    int32_t sum = 0;
    for (Voice& v : v_) {
        if (!v.playing) continue;
        const uint32_t nibble  = (rom(v.base + v.sample / 2u) >> (((v.sample & 1u) << 2) ^ 4u)) & 15u;
        v.signal              += diff_[v.step * 16 + static_cast<int32_t>(nibble)];
        v.signal               = v.signal > 2047 ? 2047 : v.signal < -2048 ? -2048 : v.signal;
        v.step                += kIndexShift[nibble & 7u];
        v.step                 = v.step > 48 ? 48 : v.step < 0 ? 0 : v.step;
        sum                   += v.signal * v.volume / 2;
        if (++v.sample >= v.count) v.playing = false;
    }
    return sum;
}

void Okim6295::command(uint8_t data) {
    if (command_ != -1) {
        uint32_t voices = data >> 4;
        for (Voice& v : v_) {
            if ((voices & 1u) != 0) {
                const uint32_t base  = static_cast<uint32_t>(command_) * 8u;
                const uint32_t start = ((static_cast<uint32_t>(rom(base)) << 16) | (static_cast<uint32_t>(rom(base + 1u)) << 8) | rom(base + 2u)) & 0x3ffffu;
                const uint32_t stop =
                    ((static_cast<uint32_t>(rom(base + 3u)) << 16) | (static_cast<uint32_t>(rom(base + 4u)) << 8) | rom(base + 5u)) & 0x3ffffu;
                if (start < stop) {
                    // Играющий голос новой командой не перезапускается.
                    if (!v.playing) {
                        v.playing = true;
                        v.base    = start;
                        v.sample  = 0;
                        v.count   = 2u * (stop - start + 1u);
                        v.signal  = -2;
                        v.step    = 0;
                        v.volume  = kVolume[data & 0x0fu];
                    }
                } else {
                    v.playing = false;
                }
            }
            voices >>= 1;
        }
        command_ = -1;
    } else if ((data & 0x80u) != 0) {
        command_ = data & 0x7f;
    } else {
        uint32_t voices = data >> 3;
        for (Voice& v : v_) {
            if ((voices & 1u) != 0) v.playing = false;
            voices >>= 1;
        }
    }
}

void Okim6295::write(uint8_t reg, uint8_t data) {
    switch (reg) {
        case 0x00:
            command(data);
            break;
        case 0x08:
        case 0x09:
        case 0x0a:
        case 0x0b: {
            const uint32_t shift = (reg - 0x08u) * 8u;
            clock_               = (clock_ & ~(0xffu << shift)) | (static_cast<uint32_t>(reg == 0x0b ? data & 0x7fu : data) << shift);
            break;
        }
        case 0x0c:
            pin7_ = data != 0;
            break;
        case 0x0e:
            nmk_mode_ = data;
            break;
        case 0x0f:
            bank_ = static_cast<uint32_t>(data) << 18;
            break;
        case 0x10:
        case 0x11:
        case 0x12:
        case 0x13:
            nmk_bank_[reg & 3u] = data;
            break;
        default:
            break;
    }
}

uint32_t Okim6295::heard() const {
    uint32_t n = 0;
    for (const Voice& v : v_) {
        n += v.playing && v.volume != 0 ? 1u : 0u;
    }
    return n;
}

} // namespace soundsinth::chips
