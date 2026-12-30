// SPDX-License-Identifier: MIT
#pragma once

// Разбор SysEx: что из него берут и загрузчик .mid, и живой поток. Тело
// сообщения - без F0 и завершающего F7.

#include <cstdint>

#include "core/midi/midi_codes.h"

namespace soundsinth::midi {

// Служебные события из SysEx, вперемежку с сообщениями канала: у них своё
// время. Значения 0xf1..0xf6 в дорожке SMF не встречаются.
inline constexpr uint8_t kMasterVolumeStatus = 0xf1; // d1 - громкость
inline constexpr uint8_t kDrumChannelStatus  = 0xf2; // d1 - канал, d2 - ударный он или нет
inline constexpr uint8_t kEffectParamStatus  = 0xf3; // d1 - номер FxParam, d2 - значение 0..127
// Сброс GM/GS/XG: каналы MIDI, ударность, общая громкость и эффекты - к
// умолчанию (SpessaSynth reset). d1 - ResetKind, d2 - 1 у GM2.
inline constexpr uint8_t kResetStatus    = 0xf4;
inline constexpr uint8_t kKeyShiftStatus = 0xf5; // d1 - канал, d2 - сдвиг по полутонам от 64
// Байт блока эффектов XG или задержки GS (midi_fx.h): d1 - fx_id, d2 - значение.
inline constexpr uint8_t kEffectBlockStatus = 0xf6;

// Блоки эффектов и их поля - одним байтом.
inline constexpr uint8_t kFxVariation = 0; // за ним Insertion 1..4
inline constexpr uint8_t kFxInsertion = 1;
inline constexpr uint8_t kFxGsDelay   = 5; // поля - адреса 40 01 50..5A по порядку
inline constexpr uint8_t kFxGsParams  = 11;
inline constexpr uint8_t kFxFields    = 40;
enum FxField : uint8_t {
    kFxType       = 0,
    kFxTypeLsb    = 1,
    kFxParam      = 2,  // параметры 1..10 парами, старший байт первым
    kFxShortParam = 22, // они же одним байтом (Insertion, адреса 02..0B)
    kFxReturn     = 32,
    kFxToReverb   = 33,
    kFxConnection = 34, // 0 - в разрыв партии, 1 - на посылах
    kFxPart       = 35,
};
constexpr uint8_t fx_id(uint8_t block, uint8_t field) {
    return static_cast<uint8_t>(block * kFxFields + field);
}
static_assert(kFxGsDelay * kFxFields + kFxGsParams <= 256, "an effect block field fits one byte");

// Первые байты тела SysEx: производитель, устройство, модель, команда.
inline constexpr uint8_t kUniversalNonRt = 0x7e;
inline constexpr uint8_t kUniversalRt    = 0x7f;
inline constexpr uint8_t kGmMessage      = 0x09; // General MIDI: GM On, GM2 On
inline constexpr uint8_t kGmOn           = 0x01;
inline constexpr uint8_t kGm2On          = 0x03;
inline constexpr uint8_t kRolandId       = 0x41;
inline constexpr uint8_t kGsModel        = 0x42;
inline constexpr uint8_t kDt1            = 0x12; // Data Set 1
inline constexpr uint8_t kYamahaId       = 0x43;
inline constexpr uint8_t kXgDevice       = 0x10; // 1n: старшая тетрада устройства
inline constexpr uint8_t kXgModel        = 0x4c;
inline constexpr uint8_t kXgPart         = 0x08; // старший байт адреса партии
// XG Bulk Dump: 43 0n 4C размер(2) адрес(3), данные - адреса подряд.
inline constexpr uint32_t kXgDumpData = 8;

// Roland GS DT1: 41 dev 42 12 и адрес с данными, len - не меньше 8.
inline bool is_gs_dt1(const uint8_t* s, uint32_t len) {
    return len >= 8 && s[0] == kRolandId && s[2] == kGsModel && s[3] == kDt1;
}
// Yamaha XG Parameter Change: 43 1n 4C и адрес, len - не меньше 7.
inline bool is_xg_param(const uint8_t* s, uint32_t len) {
    return len >= 7 && s[0] == kYamahaId && (s[1] & 0xf0u) == kXgDevice && s[2] == kXgModel;
}
// Дамп партии XG: адреса 08 партия aa.
inline bool is_xg_part_dump(const uint8_t* s, uint32_t len) {
    return len > kXgDumpData && s[0] == kYamahaId && (s[1] & 0xf0u) == 0 && s[2] == kXgModel && s[5] == kXgPart && s[6] < kChannels;
}

// Умолчание GM: ударный только десятый канал.
inline void gm_drum_default(bool* drum_channel) {
    for (uint32_t i = 0; i < kChannels; ++i) {
        drum_channel[i] = (i == kDrumChannel);
    }
}

// Сброс синтезатора: GM System On (и GM2), GS Reset, XG System On.
enum class ResetKind : uint8_t { None, Gm, Gs, Xg };

struct SysexEvent {
    uint8_t status;
    uint8_t d1;
    uint8_t d2;
};
// Самое длинное - блок Variation целиком: 02 01 40..5B.
inline constexpr uint32_t kMaxSysexEvents = 28;

// События сообщения в out, не больше kMaxSysexEvents; число. Один разбор у
// файла и живого потока: сброс, ударность канала, параметры партии, общая
// громкость, эффекты.
//
// Канал ударным объявляют Roland GS и Yamaha XG.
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
//
// Параметр партии, равный сообщению канала: XG (43 1n 4C 08 канал aa vv) -
// 01 банк, 03 программа, 0B громкость, 0E панорама, 12 хорус, 13 реверберация,
// 14 Variation; GS (41 dev 42 12 40 1n aa vv) - 19, 1C, 21, 22, 2C то же с громкости, 00 - банк
// и программа вместе. Сдвиг партии по полутонам (XG 08, GS 16) -
// kKeyShiftStatus. Панорама 0 - случайная, не берётся. У XG партия приходит и
// дампом (43 0n 4C): те же адреса подряд.
//
// Общая громкость: Roland GS (41 dev 42 12 40 00 04 vv), Yamaha XG
// (43 1n 4C 00 00 04 vv) и универсальная (7F dev 04 01 lsb msb). Нужна как событие со временем - в
// трёх файлах набора из 726 .mid ею сделаны затухания всего трека.
//
// Блоки эффектов - kEffectBlockStatus на байт: XG Variation (43 1n 4C 02 01
// 40..5B), Insertion (43 1n 4C 03 блок 00..43), задержка GS (41 dev 42 12 40 01
// 50..5A). Данных в сообщении бывает несколько, адреса подряд.
uint32_t sysex_events(const uint8_t* s, uint32_t len, SysexEvent* out);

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

// Сколько байт тела читает разбор: столько живому потоку и нужно держать,
// остальное сообщение пропускается. Дамп партии XG - до резонанса (адрес 19).
inline constexpr uint32_t kSysexPrefix = kXgDumpData + 0x19 + 1;

} // namespace soundsinth::midi
