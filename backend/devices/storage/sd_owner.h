// SPDX-License-Identifier: MIT
#pragma once

// Хозяин носителя - эмулятор карты. Без зависимостей: номер хозяина
// задаёт арбитр носителя, эмулятор карты берёт его отсюда.

#include <cstdint>

namespace devices::storage {

// Эмуляторы носителя: две карты DivMMC (порты 0xE7/0xEB) и Z-Controller
// (0x77/0x57). У каждой карты свой автомат SD; общий только носитель.
//
// Значение хозяина - индекс автомата и носителя, поэтому хозяева идут
// первыми: пустой нулевой элемент держал бы лишний автомат с двумя
// буферами сектора. None - признак "писателя нет", не индекс.
enum class SdOwner : uint8_t { DivMmc = 0, ZController = 1, DivMmc2 = 2, None = 3 };

// Число хозяев носителя.
inline constexpr uint8_t kSdOwnerCount = 3;
static_assert(static_cast<uint8_t>(SdOwner::DivMmc) == 0, "SdOwner is an index: DivMMC first");
static_assert(static_cast<uint8_t>(SdOwner::ZController) == 1, "SdOwner is an index: Z-Controller second");
static_assert(static_cast<uint8_t>(SdOwner::DivMmc2) == 2, "SdOwner is an index: DivMMC card 2 third");
static_assert(static_cast<uint8_t>(SdOwner::None) == kSdOwnerCount, "None follows the owners and is not an index");

} // namespace devices::storage
