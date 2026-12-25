// SPDX-License-Identifier: MIT
#pragma once

// Разбор SysEx: что из него берут и загрузчик .mid, и живой поток. Тело
// сообщения - без F0 и завершающего F7.

#include <cstdint>

#include "core/midi/midi_codes.h"

namespace soundsinth::midi {

// Первые байты тела SysEx: производитель, устройство, модель, команда.
inline constexpr uint8_t kUniversalNonRt = 0x7e;
inline constexpr uint8_t kUniversalRt    = 0x7f;
inline constexpr uint8_t kRolandId       = 0x41;
inline constexpr uint8_t kGsModel        = 0x42;
inline constexpr uint8_t kDt1            = 0x12; // Data Set 1
inline constexpr uint8_t kYamahaId       = 0x43;
inline constexpr uint8_t kXgDevice       = 0x10; // 1n: старшая тетрада устройства
inline constexpr uint8_t kXgModel        = 0x4c;

// Roland GS DT1: 41 dev 42 12 и адрес с данными, len - не меньше 8.
inline bool is_gs_dt1(const uint8_t* s, uint32_t len) {
    return len >= 8 && s[0] == kRolandId && s[2] == kGsModel && s[3] == kDt1;
}
// Yamaha XG Parameter Change: 43 1n 4C и адрес, len - не меньше 7.
inline bool is_xg_param(const uint8_t* s, uint32_t len) {
    return len >= 7 && s[0] == kYamahaId && (s[1] & 0xf0u) == kXgDevice && s[2] == kXgModel;
}

// Умолчание GM: ударный только десятый канал.
inline void gm_drum_default(bool* drum_channel) {
    for (uint32_t i = 0; i < kChannels; ++i) {
        drum_channel[i] = (i == kDrumChannel);
    }
}

// Объявление канала ударным по спецификациям Roland GS и Yamaha XG.
//
// GS "Use For Rhythm Part": F0 41 dev 42 12 40 1n 15 vv sum F7. Блок n - не
// номер канала: партия 1 (n=0) на десятом канале, партии 2..10 (n=1..9) на
// первом..девятом, 11..16 (n=A..F) на своих. vv: 0 - мелодический, 1 и 2 -
// наборы ударных.
//
// XG "Part Mode": F0 43 1n 4C 08 part 07 vv F7, part - индекс канала, vv 0 -
// обычный, остальное - ударные.
//
// GM On (F0 7E dev 09 01), GM2 On (09 03), GS Reset (40 00 7F 00) и XG System
// On (F0 43 1n 4C 00 00 7E 00 F7) возвращают умолчание.
void sysex_drum_channels(const uint8_t* s, uint32_t len, bool* drum_channel);
// Сброс синтезатора: GM System On (и GM2), GS Reset, XG System On.
bool sysex_is_reset(const uint8_t* s, uint32_t len);

// Общая громкость из SysEx: Roland GS (41 dev 42 12 40 00 04 vv) и
// универсальная (7F dev 04 01 lsb msb). Нужна как событие со временем - в
// трёх файлах набора из 726 .mid ею сделаны затухания всего трека.
bool sysex_master_volume(const uint8_t* s, uint32_t len, uint8_t& vol);

// Параметр общего эффекта из SysEx: номер FxParam в param, значение 0..127
// в value. Одно сообщение - не больше одного параметра.
//
// GS (41 dev 42 12 40 01 aa vv): 30 - макрос реверберации, переводится во
// время хвоста; 33 - уровень реверберации; 34 - время; 3A - уровень
// хоруса.
//
// XG (43 1n 4C 02 01 aa ...): 00 - тип реверберации (MSB), переводится во
// время хвоста, тип 0 - эффект выключен, уровень 0; 0C - возврат
// реверберации; 20 - тип хоруса, тип 0 - уровень хоруса 0; 2C - возврат
// хоруса.
//
// Время по макросу и типу - приближение по названию зала: у GS и XG своя
// модель ревербератора, здесь меняется только длина хвоста.
bool sysex_effect_param(const uint8_t* s, uint32_t len, uint8_t& param, uint8_t& value);

// Сколько байт тела читают разборы выше: столько живому потоку и нужно
// держать, остальное сообщение пропускается.
inline constexpr uint32_t kSysexPrefix = 8;

} // namespace soundsinth::midi
