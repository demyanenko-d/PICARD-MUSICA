// SPDX-License-Identifier: MIT
#pragma once

// Sega PCM (System 16/18/X/Y): 16 каналов PCM 8 разрядов без знака из ПЗУ,
// громкость сторон, петля, банки ПЗУ. Поведение - как у ядра MAME, которым
// играет VGMPlay: частота вход / 128.
//
// Память регистров 0x800: 8 байт на канал с 0x000 и с 0x080.

#include <cstdint>

namespace soundsinth::chips {

class SegaPcm {
public:
    using ReadFn = uint8_t (*)(void* ctx, uint32_t addr);
    using SizeFn = uint32_t (*)(void* ctx);

    // intf - слово банков из заголовка VGM (0x3C): сдвиг в младшем байте,
    // маска в разрядах 16-23.
    void init(uint32_t intf, ReadFn read, SizeFn size, void* ctx);
    void write(uint32_t addr, uint8_t data) { ram_[addr & 0x7ffu] = data; }
    void next(int32_t& l, int32_t& r);
    uint32_t heard() const;

private:
    void masks();

    uint8_t ram_[0x800];
    uint8_t low_[16]     = {};
    uint32_t bank_shift_ = 0, bank_mask_ = 0, rgn_mask_ = 0x7ffff, intf_ = 0, rom_size_ = 0;
    ReadFn read_ = nullptr;
    SizeFn size_ = nullptr;
    void* ctx_   = nullptr;
};

} // namespace soundsinth::chips
