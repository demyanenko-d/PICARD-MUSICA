// SPDX-License-Identifier: MIT
#pragma once

// Память сэмплов чипов PCM: её даёт вызывающий (ПЗУ из блоков VGM, ОЗУ).

#include <cstdint>

namespace soundsinth::chips {

// Байт памяти по адресу addr.
using ReadFn = uint8_t (*)(void* user, uint32_t addr);
// Длина памяти в байтах; 0 - ещё не пришла.
using SizeFn = uint32_t (*)(void* user);
// Чтение памяти сэмплов: функция и её контекст одним значением.
struct RomRead {
    ReadFn fn = nullptr;
    void* ctx = nullptr;
    uint8_t operator()(uint32_t addr) const { return fn(ctx, addr); }
};
// Байт i заливки ОЗУ чипа.
using RamSourceFn = uint8_t (*)(void* user, uint32_t i);

} // namespace soundsinth::chips
