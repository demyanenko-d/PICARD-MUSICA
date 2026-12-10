// SPDX-License-Identifier: MIT
#pragma once

// Таблицы трекеров AY: периоды тона по 96 нотам (8 октав от C-1) и
// громкость PT3 3.0-3.4. Значения - как в проигрывателях ZXTune.

#include <array>
#include <cstdint>

namespace soundsinth::chiptune {

inline constexpr uint32_t kNotes = 96;
using FreqTable                  = std::array<uint16_t, kNotes>;

extern const FreqTable kSoundTracker;
extern const FreqTable kProTracker2;
extern const FreqTable kProTracker33;
extern const FreqTable kProTracker34;
extern const FreqTable kProTracker3St;
extern const FreqTable kProTracker33Asm;
extern const FreqTable kProTracker34Asm;
extern const FreqTable kProTracker33Real;
extern const FreqTable kProTracker34Real;
extern const FreqTable kAsm;
extern const FreqTable kSoundTrackerPro;
extern const FreqTable kNaturalScaled;
extern const FreqTable kProSoundMaker;
extern const FreqTable kSqTracker;
extern const FreqTable kFastTracker;

// Громкость PT3 3.0-3.4: [громкость канала * 16 + уровень сэмпла].
extern const uint8_t kPt3Volume34[256];

// Громкость PT3 3.5+: округлённое volume * level / 15 (совпадает с таблицей
// Vol35 ZXTune во всех 256 клетках).
inline uint8_t pt3_volume35(uint32_t volume, uint32_t level) {
    return static_cast<uint8_t>((volume * level + 7u) / 15u);
}

// Период ноты с прижимом номера к таблице: выход за 0..95 - край таблицы.
inline uint16_t note_period(const FreqTable& t, int32_t note) {
    return t[note < 0 ? 0 : note >= static_cast<int32_t>(kNotes) ? kNotes - 1u : static_cast<uint32_t>(note)];
}

// Текстовое поле заголовка без пробелов и нулей по краям; управляющие
// байты - '?'. out не длиннее cap - 1.
void ascii_field(const uint8_t* p, uint32_t n, char* out, uint32_t cap);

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
