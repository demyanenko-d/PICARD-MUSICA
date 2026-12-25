// SPDX-License-Identifier: MIT
#pragma once

// Таблицы трекеров AY: периоды тона по 96 нотам (8 октав от C-1) и
// громкость PT3 3.0-3.4. Значения - как в проигрывателях ZXTune.

#include <array>
#include <cstddef>
#include <cstdint>

#include "core/chips/ay_chip.h"

namespace soundsinth::chiptune {

inline constexpr uint32_t kNotes = 96;

// Адрес или размер области, которой в модуле нет.
inline constexpr uint32_t kUndefined = ~0u;

// Что собирает проход паттерна при открытии модуля: задействованные
// сэмплы и орнаменты (биты номеров), конец занятых данных, признаки.
// Формат пользуется своими полями.
struct ScanUse {
    uint32_t samples = 0;
    uint64_t orns    = 0;
    uint32_t end     = 0;
    bool notes       = false; // есть нота
    bool broken      = false; // данные испорчены
    bool sounds      = false; // есть звучащая ячейка
};

// Версия формата для хоста: цифры BCD, major.minor.patch -> 0xMmp.
constexpr uint16_t bcd_version(uint32_t major, uint32_t minor, uint32_t patch = 0) {
    return static_cast<uint16_t>(major << 8 | minor << 4 | patch);
}

// Размер области k по началам областей addr: до ближайшего начала другой
// области не раньше её. Области нет (начало kUndefined) - 0, у последней
// размера нет - kUndefined. Тело одно на все N (ay_tables.cpp).
uint32_t area_size(const uint32_t* addr, uint32_t n, uint32_t k);
template <std::size_t N>
uint32_t area_size(const uint32_t (&addr)[N], uint32_t k) {
    return area_size(addr, static_cast<uint32_t>(N), k);
}

// Область есть, не последняя и не короче need.
template <std::size_t N>
bool area_fits(const uint32_t (&addr)[N], uint32_t k, uint32_t need) {
    const uint32_t size = area_size(addr, k);
    return size != kUndefined && size >= need;
}

// Подпись компилятора KSA перед названием (STC, STP).
inline constexpr char kKsaId[] = "KSA SOFTWARE COMPILATION OF ";

// Конец занятых модулем данных: не меньше stop.
inline void extend_end(uint32_t& end, uint32_t stop) {
    if (stop > end) end = stop;
}

inline int32_t clamp(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : v > hi ? hi : v;
}
using FreqTable = std::array<uint16_t, kNotes>;

extern const FreqTable kSoundTracker;
extern const FreqTable kProTracker2;
extern const FreqTable kProTracker33;
extern const FreqTable kProTracker34;
// Таблица PT3 "ST" и Sound Tracker Pro совпадают с PT2 и Sound Tracker.
inline const FreqTable& kProTracker3St = kProTracker2;
extern const FreqTable kProTracker33Asm;
extern const FreqTable kProTracker34Asm;
extern const FreqTable kProTracker33Real;
extern const FreqTable kProTracker34Real;
extern const FreqTable kAsm;
inline const FreqTable& kSoundTrackerPro = kSoundTracker;
extern const FreqTable kNaturalScaled;
extern const FreqTable kProSoundMaker;
extern const FreqTable kSqTracker;
extern const FreqTable kFastTracker;

// Регистры AY - общие имена ядра чипа.
using chips::kAyMixerNoiseOffA;
using chips::kAyMixerToneOffA;
using chips::kAyRegEnvCoarse;
using chips::kAyRegEnvFine;
using chips::kAyRegEnvShape;
using chips::kAyRegMixer;
using chips::kAyRegNoise;
using chips::kAyRegVolumeA;
using chips::kAySoundRegs;
using chips::kAyVolumeEnvelope;

// Регистры чипа после кадра. Значения копятся: регистр, который кадр не
// пишет, остаётся прежним. env - кадр записал R13 (перезапуск огибающей).
struct ChipRegs {
    uint8_t r[kAySoundRegs] = {};
    bool env                = false;

    // Период тона канала index, 12 бит.
    void set_tone(uint32_t index, uint32_t tone) {
        r[2 * index]     = static_cast<uint8_t>(tone);
        r[2 * index + 1] = static_cast<uint8_t>(tone >> 8);
    }
    // Период огибающей, 16 бит.
    void set_env_period(uint32_t period) {
        r[kAyRegEnvFine]   = static_cast<uint8_t>(period);
        r[kAyRegEnvCoarse] = static_cast<uint8_t>(period >> 8);
    }
    // Тон и шум канала index выключены.
    void mute(uint32_t index) { r[kAyRegMixer] |= static_cast<uint8_t>((kAyMixerToneOffA | kAyMixerNoiseOffA) << index); }
};

// Громкость PT3 3.0-3.4: level * (volume + 1) >> 4, старший байт шага
// 0x10 * (volume + 1) без округления, как у таблицы проигрывателя (совпадает с
// прежней таблицей во всех 256 клетках).
inline uint8_t pt3_volume34(uint32_t volume, uint32_t level) {
    return static_cast<uint8_t>(level * (volume + 1u) >> 4);
}

// Громкость PT3 3.5+: округлённое volume * level / 15 (совпадает с таблицей
// Vol35 ZXTune во всех 256 клетках).
inline uint8_t pt3_volume35(uint32_t volume, uint32_t level) {
    return static_cast<uint8_t>((volume * level + 7u) / 15u);
}

// Громкость PT1, PT2, FTC: громкость канала 0..15 - в 0..255 (17 на шаг и +1
// выше 7), умноженная на уровень 0..15; round - с округлением, а не вниз.
inline uint8_t pt_volume(uint32_t volume, uint32_t level, bool round) {
    return static_cast<uint8_t>(((volume * 17u + (volume > 7 ? 1u : 0u)) * level + (round ? 128u : 0u)) / 256u);
}

// Период ноты с прижимом номера к таблице: выход за 0..95 - край таблицы.
inline uint16_t note_period(const FreqTable& t, int32_t note) {
    return t[note < 0 ? 0 : note >= static_cast<int32_t>(kNotes) ? kNotes - 1u : static_cast<uint32_t>(note)];
}

// Текстовое поле заголовка без пробелов и нулей по краям; управляющие
// байты - '?'. out не длиннее cap - 1.
void ascii_field(const uint8_t* p, uint32_t n, char* out, uint32_t cap);

// Строка до нуля (и до end, если он не nullptr) без пробелов в конце;
// управляющие байты - пробел. out не длиннее cap - 1. У полей фиксированной
// длины правило другое - ascii_field.
void clean_text(const uint8_t* s, const uint8_t* end, char* out, uint32_t cap);

// Служебные области модуля (заголовок, таблицы), как у ZXTune: в данных,
// друг с другом не пересекаются, та же область повторно - можно.
struct ServiceRanges {
    static constexpr uint32_t kMax = 72;
    uint32_t count                 = 0;
    uint16_t at[kMax];
    uint16_t len[kMax];
    bool add(uint32_t a, uint32_t n, uint32_t limit);
};

} // namespace soundsinth::chiptune
