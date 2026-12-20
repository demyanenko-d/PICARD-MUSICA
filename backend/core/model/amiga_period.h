// SPDX-License-Identifier: MIT
#pragma once

// Периоды модели Amiga. Таблица ProTracker (finetune 0) <-> нота - для
// загрузчика MOD (период -> нота при разборе паттерна) и Voice (шаг на
// триггере). Период канала по таблицам OpenMPT (note_period) - для
// секвенсора.

#include <cstdint>

#include "util/saturate.h"

namespace soundsinth::model {

// Три октавы Amiga, C-1..B-3 (периоды 856..113, как у libxmp) - ноты
// 36..71 общей шкалы 0..119; так средний диапазон совпадает с другими
// форматами (XM: C-4 = 48). Периоды - из таблицы ProTracker в
// amiga_period.cpp, границы сверены с ней static_assert.
inline constexpr uint8_t kAmigaFirstNote  = 36;
inline constexpr uint8_t kAmigaLastNote   = 71;
inline constexpr uint16_t kAmigaPeriodMax = 856; // нота kAmigaFirstNote
inline constexpr uint16_t kAmigaPeriodMin = 113; // нота kAmigaLastNote

// Период ячейки MOD -> нота, как у OpenMPT: таблица
// ProTracker на семь октав (3424..28, ноты 12..95 - расширенные октавы
// xCHN/xxCH и части M.K.), из двух соседних - ближайшая, при равенстве -
// более высокая. В файлах встречаются периоды не строго по таблице
// (портаменто, округление в оригинальном трекере). kNoteNone при period 0
// и 0xFFF.
uint8_t amiga_period_to_note(uint16_t period);

// Нота -> период: таблица трёх октав, за пределами нот 36..71 - удвоением
// по октавам (период вдвое меньше на октаву выше, вдвое больше ниже), с
// ограничением 16-битным периодом вместо переполнения. Периоды нот 0..120
// посчитаны при сборке; нота больше 120 - как 120.
uint16_t amiga_note_to_period(uint8_t note);

// Нижняя граница по сетке нот 0..count-1, период с ростом ноты убывает.
// nearest - граница между n и n+1 - среднее геометрическое их периодов
// (середина полутона по высоте), сравнение в квадратах, без корня; иначе
// первая нота с периодом не больше period. note_period(n) зовётся и для
// n = count. Возвращает номер ноты 0..count.
template <typename NotePeriod>
uint32_t snap_note(uint32_t period, bool nearest, uint32_t count, NotePeriod note_period) {
    const uint64_t p2 = static_cast<uint64_t>(period) * period;
    uint32_t lo       = 0;
    while (count > 0) {
        const uint32_t step = count / 2;
        const uint32_t mid  = lo + step;
        const uint64_t pm   = note_period(mid);
        const bool below    = nearest ? pm * note_period(mid + 1) <= p2 : pm <= period;
        if (!below) {
            lo     = mid + 1;
            count -= step + 1;
        } else {
            count = step;
        }
    }
    return lo;
}

// Период канала в модели Amiga - единица OpenMPT (Snd_fx.cpp
// GetPeriodFromNote, четверть периода Paula) с kPeriodFracBits дробными
// битами: у IT частота в герцах, целый период при высокой C5 грубее цента.
// У S3M и IT в период входит C5-частота сэмпла. Таблица своя у формата.
inline constexpr uint32_t kPeriodFracBits = 4;
inline constexpr uint32_t kPeriodOne      = 1u << kPeriodFracBits;
enum class PeriodTable : uint8_t {
    ProTracker, // MOD: таблица ProTracker, finetune - таблица ProTracker с подстройкой
    S3m,        // 8363 * (таблица ST3 << 5) / (C5 << октава)
    Xm,         // таблица FT2 по 8 подстроек на полутон
    It,         // 8363 * 1712 / частота ноты, частота - по таблице линейных слайдов
};

// C5-частота для шага Voice (Voice::step = 428 * c5 / период): MOD - такт
// Paula PAL через C5 сэмпла (c5 * 4), прочие - 8363 * 1712 / 428; обе на
// kPeriodOne, как период.
inline constexpr uint32_t kPeriodTableC5 = 33452;
static_assert(kPeriodTableC5 * 428u == 8363u * 1712u, "8363 * 1712 / period is the note rate");
inline uint32_t period_step_c5(PeriodTable table, uint32_t sample_c5) {
    return (table == PeriodTable::ProTracker ? sample_c5 * 4u : kPeriodTableC5) << kPeriodFracBits;
}

// Период ноты 0..120 с finetune (1/128 полутона, MOD и XM) и C5-частотой
// (S3M и IT), не больше kMaxPeriod.
inline constexpr uint32_t kMaxPeriod = 0xffffu << kPeriodFracBits;
uint32_t note_period(PeriodTable table, uint8_t note, int8_t finetune, uint32_t c5_speed);

// C5-частота S3M и IT после S2x: таблица ST3 по ниблу 0..15, 8 - 8363.
uint32_t s3m_finetune_c5(uint8_t nibble);

// Границы периода при kQuirkAmigaLimits, как у OpenMPT (Sndmix.cpp): S3M -
// 113..856 периода Paula, MOD - по таблице ProTracker с finetune сэмпла.
struct PeriodBounds {
    int32_t low;
    int32_t high;
};
PeriodBounds amiga_limit_bounds(PeriodTable table, int8_t finetune);
inline constexpr PeriodBounds kNoPeriodBounds = {static_cast<int32_t>(kPeriodOne), static_cast<int32_t>(kMaxPeriod)};

// Ограничение периода (возможно отрицательного после сложения со
// смещением вибрато) границами bounds.
inline uint32_t clamp_period(int32_t period, PeriodBounds bounds) {
    return static_cast<uint32_t>(util::clamp_i32(period, bounds.low, bounds.high));
}

} // namespace soundsinth::model
