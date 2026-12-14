// SPDX-License-Identifier: MIT
#pragma once

// Sega PCM (System 16/18/X/Y): 16 каналов PCM 8 разрядов без знака из ПЗУ,
// громкость сторон, петля, банки ПЗУ. Поведение - как у ядра MAME, которым
// играет VGMPlay: частота вход / 128.
//
// Память регистров 0x800: 8 байт на канал с 0x000 и с 0x080.

#include <cstdint>
#include <iterator>

#include "core/chips/pcm_util.h"

namespace soundsinth::chips {

class SegaPcm {
public:
    // intf - слово банков из заголовка VGM (0x3C): сдвиг в младшем байте,
    // маска в разрядах 16-23.
    void init(uint32_t intf, ReadFn read, SizeFn size, void* ctx);
    void write(uint32_t addr, uint8_t data) { ram_[addr & (std::size(ram_) - 1u)] = data; }
    void next(int32_t& l, int32_t& r);
    uint32_t heard() const;

private:
    static constexpr uint32_t kChannels = 16;
    // Поля канала ch в ram_ (8 * ch + поле): громкости, петля (старшие два
    // байта), конец (старший байт + 1), шаг; позиция и признаки - во второй
    // половине.
    static constexpr uint32_t kChVolL     = 0x02;
    static constexpr uint32_t kChVolR     = 0x03;
    static constexpr uint32_t kChLoopLo   = 0x04;
    static constexpr uint32_t kChLoopHi   = 0x05;
    static constexpr uint32_t kChEnd      = 0x06;
    static constexpr uint32_t kChStep     = 0x07;
    static constexpr uint32_t kChPosLo    = 0x84;
    static constexpr uint32_t kChPosHi    = 0x85;
    static constexpr uint32_t kChFlags    = 0x86; // с маской банка
    static constexpr uint8_t kFlagStopped = 1u;
    static constexpr uint8_t kFlagNoLoop  = 2u;

    void masks();
    // Маска образа rmask и по ней маска банков из слова intf_.
    void set_masks(uint32_t rmask);

    uint8_t ram_[0x800]; // заполняет init
    uint8_t low_[16]     = {};
    uint32_t bank_shift_ = 0;
    uint32_t bank_mask_  = 0;
    uint32_t rgn_mask_   = 0x7ffff;
    uint32_t intf_       = 0;
    uint32_t rom_size_   = 0;
    ReadFn read_         = nullptr;
    SizeFn size_         = nullptr;
    void* ctx_           = nullptr;
};

} // namespace soundsinth::chips
