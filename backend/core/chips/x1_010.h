// SPDX-License-Identifier: MIT
#pragma once

// Seta X1-010: 16 каналов - PCM 8 разрядов из ПЗУ или волна 128 байт из
// своей памяти с огибающей. Поведение - как у ядра MAME, которым играет
// VGMPlay: частота вход / 512.
//
// Память 0x2000: каналы по 8 байт в начале, волны 0x1000-0x1FFF, огибающие -
// по номеру с начала.

#include <cstdint>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class X1010 {
public:
    void init(uint32_t clock, ReadFn read, void* ctx);
    void write(uint32_t reg, uint8_t data);
    void next(int32_t& l, int32_t& r);
    uint32_t rate() const { return clock_ / 512u; }
    uint32_t heard() const;

private:
    uint8_t reg_[0x2000]                = {};
    static constexpr uint32_t kChannels = 16;
    uint32_t smp_[kChannels]            = {};
    uint32_t env_[kChannels]            = {};
    uint32_t clock_                     = 0;
    ReadFn read_                        = nullptr;
    void* ctx_                          = nullptr;
};

} // namespace soundsinth::chips
