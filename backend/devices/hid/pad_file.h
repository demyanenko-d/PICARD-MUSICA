// SPDX-License-Identifier: MIT
#pragma once

// Профиль геймпада в файле .jmap и встроенный пресет вида геймпада.
//
// Файл - один профиль: его органы и его слой модификатора, без VID:PID и
// серийного номера: годится любому геймпаду того же вида и любому из трёх
// профилей. Системная кнопка, сочетания и кнопка модификатора - общие на
// три профиля, в файл не входят.
//
// Встроенный пресет - набор вида геймпада (три профиля, системная кнопка,
// модификатор), который действует, пока у геймпада нет своей записи; DEFAULT
// PRESET профиля берёт из него профиль с тем же номером.

#include <cstdint>

#include "devices/hid/pad_layouts.h"
#include "devices/hid/pad_profile.h"

namespace devices::hid {

// Только байты: лежит в файле как есть.
struct PadSet {
    PadProfile profile[kPadProfiles];
    PadSystem system;
    PadModifier modifier;
};
static_assert(sizeof(PadSet) == kPadProfiles * sizeof(PadProfile) + sizeof(PadSystem) + sizeof(PadModifier), "the set is stored byte for byte");

// Профиль в файле: органы и слой модификатора этого профиля.
struct PadOne {
    PadProfile profile;
    uint8_t layer[kPadControls][kPadTargets];
};
static_assert(sizeof(PadOne) == sizeof(PadProfile) + sizeof(PadModifier::target[0]), "the profile file is stored byte for byte");

// Заголовок: "JMAP", версия, вид геймпада (PadKind), два нуля, CRC32 данных
// младшим вперёд. Версия 2 - профиль, версия 1 - набор (только пресет).
inline constexpr uint32_t kPadFileHeader = 12;
// Поля заголовка: подпись 4 байта, версия, вид геймпада, резерв 2, CRC32 данных.
inline constexpr uint32_t kPadFileVersionAt = 4;
inline constexpr uint32_t kPadFileKindAt    = 5;
inline constexpr uint32_t kPadFileCrcAt     = 8;
inline constexpr uint32_t kPadFileBytes     = kPadFileHeader + sizeof(PadOne);
inline constexpr uint8_t kPadFileVersion    = 2;

void pad_file_build(const PadOne& o, PadKind kind, uint8_t* out);
// false - не файл профиля: подпись, версия, длина или сумма.
bool pad_file_check(const uint8_t* in, uint32_t n);
bool pad_file_read(const uint8_t* in, uint32_t n, PadOne& o);

// Имя файла по умолчанию: xbox-1.jmap, ps2-2.jmap (DS3, DS4, DualSense),
// hid-3.jmap (прочие); profile - 0..2. out - не меньше kPadFileNameMax.
inline constexpr uint32_t kPadFileNameMax = 16;
void pad_file_name(PadKind kind, uint8_t profile, char* out);

// Встроенный пресет вида; nullptr - нет, тогда профили kDefaultPadProfile.
const PadSet* pad_preset(PadKind kind);

} // namespace devices::hid
