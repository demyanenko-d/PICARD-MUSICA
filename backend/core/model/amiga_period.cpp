// SPDX-License-Identifier: MIT
#include "core/model/amiga_period.h"

#include <algorithm>
#include <iterator>

#include "platform/hot_path.h"

#include "core/model/instrument.h"
#include "core/model/song.h"

namespace soundsinth::model {

namespace {

// Таблица периодов ProTracker: семь октав, индекс 0 - наша
// нота 12 (856 - индекс 24, нота 36).
constexpr uint16_t kProTrackerPeriods[7 * 12] = {
    3424, 3232, 3048, 2880, 2712, 2560, 2416, 2280, 2152, 2032, 1920, 1812, 1712, 1616, 1524, 1440, 1356, 1280, 1208, 1140, 1076,
    1016, 960,  907,  856,  808,  762,  720,  678,  640,  604,  570,  538,  508,  480,  453,  428,  404,  381,  360,  339,  320,
    302,  285,  269,  254,  240,  226,  214,  202,  190,  180,  170,  160,  151,  143,  135,  127,  120,  113,  107,  101,  95,
    90,   85,   80,   75,   71,   67,   63,   60,   56,   53,   50,   47,   45,   42,   40,   37,   35,   33,   31,   30,   28,
};
constexpr uint8_t kProTrackerFirstNote = 12;

static_assert(kProTrackerPeriods[kAmigaFirstNote - kProTrackerFirstNote] == kAmigaPeriodMax &&
                  kProTrackerPeriods[kAmigaLastNote - kProTrackerFirstNote] == kAmigaPeriodMin,
              "the three Amiga octaves bound the ProTracker table at notes 36..71");

constexpr uint16_t period_by_octaves(int32_t note) {
    int32_t table_note   = note;
    int32_t octave_shift = 0; // >0 - октав выше таблицы (период делится), <0 - ниже (умножается)
    while (table_note < kAmigaFirstNote) {
        table_note += 12;
        --octave_shift;
    }
    while (table_note > kAmigaLastNote) {
        table_note -= 12;
        ++octave_shift;
    }
    uint32_t period = kProTrackerPeriods[table_note - kProTrackerFirstNote];
    for (int32_t i = 0; i < octave_shift && period > 1; ++i) {
        period >>= 1;
    }
    for (int32_t i = 0; i < -octave_shift; ++i) {
        if (period > 0xffffu / 2u) {
            period = 0xffffu;
            break;
        }
        period <<= 1;
    }
    return static_cast<uint16_t>(period);
}

// Периоды нот 0..120.
struct NotePeriods {
    uint16_t period[kNoteMapSize + 1];
};

constexpr NotePeriods make_note_periods() {
    NotePeriods t{};
    for (uint32_t n = 0; n <= kNoteMapSize; ++n) {
        t.period[n] = period_by_octaves(static_cast<int32_t>(n));
    }
    return t;
}

constexpr NotePeriods kNotePeriods = make_note_periods();

// Таблицы OpenMPT (Tables.cpp). ProTracker с finetune: строка на нибл
// finetune 0..15 (8..15 - отрицательные), период ноты C-5 = 1712.
// clang-format off
constexpr uint16_t kTunedPeriods[16 * 12] = {
    1712,1616,1524,1440,1356,1280,1208,1140,1076,1016,960,907,
    1700,1604,1514,1430,1348,1274,1202,1134,1070,1010,954,900,
    1688,1592,1504,1418,1340,1264,1194,1126,1064,1004,948,894,
    1676,1582,1492,1408,1330,1256,1184,1118,1056,996,940,888,
    1664,1570,1482,1398,1320,1246,1176,1110,1048,990,934,882,
    1652,1558,1472,1388,1310,1238,1168,1102,1040,982,926,874,
    1640,1548,1460,1378,1302,1228,1160,1094,1032,974,920,868,
    1628,1536,1450,1368,1292,1220,1150,1086,1026,968,914,862,
    1814,1712,1616,1524,1440,1356,1280,1208,1140,1076,1016,960,
    1800,1700,1604,1514,1430,1350,1272,1202,1134,1070,1010,954,
    1788,1688,1592,1504,1418,1340,1264,1194,1126,1064,1004,948,
    1774,1676,1582,1492,1408,1330,1256,1184,1118,1056,996,940,
    1762,1664,1570,1482,1398,1320,1246,1176,1110,1048,988,934,
    1750,1652,1558,1472,1388,1310,1238,1168,1102,1040,982,926,
    1736,1640,1548,1460,1378,1302,1228,1160,1094,1032,974,920,
    1724,1628,1536,1450,1368,1292,1220,1150,1086,1026,968,914,
};
// FT2: 8 подстроек на полутон, от B ниже C-5 до B.
constexpr uint16_t kXmPeriods[104] = {
    907,900,894,887,881,875,868,862,856,850,844,838,832,826,820,814,
    808,802,796,791,785,779,774,768,762,757,752,746,741,736,730,725,
    720,715,709,704,699,694,689,684,678,675,670,665,660,655,651,646,
    640,636,632,628,623,619,614,610,604,601,597,592,588,584,580,575,
    570,567,563,559,555,551,547,543,538,535,532,528,524,520,516,513,
    508,505,502,498,494,491,487,484,480,477,474,470,467,463,460,457,
    453,450,447,443,440,437,434,431,
};
// clang-format on
constexpr uint16_t kS3mPeriods[12]      = {1712, 1616, 1524, 1440, 1356, 1280, 1208, 1140, 1076, 1016, 960, 907};
constexpr uint32_t kSemitoneUp[12]      = {65536, 69433, 73562, 77936, 82570, 87480, 92682, 98193, 104032, 110218, 116772, 123715}; // 65536 * 2^(k/12)
constexpr uint16_t kS3mFinetuneC5[16]   = {7895, 7941, 7985, 8046, 8107, 8169, 8232, 8280, 8363, 8413, 8463, 8529, 8581, 8651, 8723, 8757};
constexpr uint32_t kNoteRateTimesPeriod = 8363u * 1712u; // частота ноты * период S3M/XM/IT
// Границы 32-битных делений note_period: S3M - числитель, IT - числитель с половиной частоты.
static_assert(8363ull * (1712u << 5) <= 0xffffffffu);
static_assert((uint64_t{kNoteRateTimesPeriod} << kPeriodFracBits) + 0x7fffffffu <= 0xffffffffu);
constexpr int32_t kS3mLimitLow  = 113 * 4;
constexpr int32_t kS3mLimitHigh = 856 * 4;

// Границы ProTracker по строке finetune, из kTunedPeriods. В SRAM вместе с
// amiga_limit_bounds: тик зовёт её на каждом играющем канале.
struct TunedBounds {
    uint16_t low[16];
    uint16_t high[16];
};
SOUNDSINTH_HOT_PATH_ATTR("amiga_tuned_bounds")
constexpr TunedBounds kTunedBounds = [] {
    TunedBounds b{};
    for (uint32_t f = 0; f < 16; ++f) {
        const int32_t low = kTunedPeriods[f * 12u + 11u] / 2;
        b.low[f]          = static_cast<uint16_t>(low < kS3mLimitLow ? kS3mLimitLow : low);
        b.high[f]         = static_cast<uint16_t>(kTunedPeriods[f * 12u] * 2);
    }
    return b;
}();

// Период в единицах OpenMPT -> с дробными битами, не больше kMaxPeriod.
uint32_t saturate_period(uint64_t period) {
    return period > 0xffffu ? kMaxPeriod : static_cast<uint32_t>(period) << kPeriodFracBits;
}

uint32_t xm_period_entry(int32_t index) {
    return kXmPeriods[util::clamp_i32(index, 0, static_cast<int32_t>(std::size(kXmPeriods)) - 1)];
}

} // namespace

uint32_t note_period(PeriodTable table, uint8_t note, int8_t finetune, uint32_t c5_speed) {
    // Нота OpenMPT от 0: наша нота 48 - его 60 (C-5 таблиц, период 1712).
    const uint32_t m      = static_cast<uint32_t>(note > kNoteMapSize ? kNoteMapSize : note) + 12u;
    const uint32_t octave = m / 12u;
    const uint32_t semi   = m % 12u;
    switch (table) {
        case PeriodTable::ProTracker: {
            const uint32_t fine = static_cast<uint8_t>(finetune) >> 4;
            if (fine == 0 && m >= 24u && m - 24u < std::size(kProTrackerPeriods)) {
                return saturate_period(static_cast<uint32_t>(kProTrackerPeriods[m - 24u]) << 2);
            }
            return saturate_period((static_cast<uint32_t>(kTunedPeriods[fine * 12u + semi]) << 5) >> octave);
        }
        case PeriodTable::S3m: {
            // Числитель меньше 2^32 (8363 * 1712 << 5): делитель шире - частное 0,
            // иначе деление 32-битное (одна UDIV вместо __aeabi_uldivmod).
            const uint64_t den = static_cast<uint64_t>(c5_speed != 0 ? c5_speed : 8363u) << octave;
            if (den > 0xffffffffu) return saturate_period(0);
            return saturate_period((8363u * (static_cast<uint32_t>(kS3mPeriods[semi]) << 5)) / static_cast<uint32_t>(den));
        }
        case PeriodTable::Xm: {
            // FT2 отбрасывает три младших бита finetune (kFT2FinetunePrecision).
            int32_t fine        = finetune & ~7;
            const uint32_t n    = m < 12u ? 0u : m - 12u;
            const int32_t rnote = static_cast<int32_t>(n % 12u) * 8;
            int32_t rfine       = fine / 16;
            uint32_t per1       = xm_period_entry(rnote + rfine + 8);
            if (fine < 0) {
                --rfine;
                fine = -fine;
            } else {
                ++rfine;
            }
            uint32_t per2        = xm_period_entry(rnote + rfine + 8);
            const uint32_t frac  = static_cast<uint32_t>(fine) & 0x0fu;
            per1                *= 16u - frac;
            per2                *= frac;
            return saturate_period(((per1 + per2) << 1) >> (n / 12u));
        }
        case PeriodTable::It: {
            const uint64_t freq = static_cast<uint64_t>(c5_speed) * (static_cast<uint64_t>(kSemitoneUp[semi]) << octave) / (65536u << 5);
            if (freq == 0) return kMaxPeriod;
            // Частота в герцах, как у OpenMPT: период с дробными битами. Частота
            // шире 32 бит больше числителя - период 0; иначе сумма меньше 2^32 и
            // деление 32-битное.
            if (freq > 0xffffffffu) return 0;
            const auto f32        = static_cast<uint32_t>(freq);
            const uint32_t period = ((kNoteRateTimesPeriod << kPeriodFracBits) + f32 / 2u) / f32;
            return period > kMaxPeriod ? kMaxPeriod : period;
        }
    }
    return kMaxPeriod;
}

uint32_t s3m_finetune_c5(uint8_t nibble) {
    return kS3mFinetuneC5[nibble & 0x0fu];
}

SOUNDSINTH_HOT_PATH_ATTR("amiga_limit_bounds")
PeriodBounds amiga_limit_bounds(PeriodTable table, int8_t finetune) {
    constexpr int32_t kOne = static_cast<int32_t>(kPeriodOne);
    if (table == PeriodTable::S3m) return {kS3mLimitLow * kOne, kS3mLimitHigh * kOne};
    if (table != PeriodTable::ProTracker) return kNoPeriodBounds;
    const uint32_t f = static_cast<uint8_t>(finetune) >> 4;
    return {kTunedBounds.low[f] * kOne, kTunedBounds.high[f] * kOne};
}

uint8_t amiga_period_to_note(uint16_t period) {
    if (period == 0 || period == 0xfff) {
        return kNoteNone;
    }
    constexpr uint32_t count = std::size(kProTrackerPeriods);
    // Первый период таблицы, не больший period (таблица убывает).
    const uint16_t* const at = std::partition_point(kProTrackerPeriods, kProTrackerPeriods + count, [period](uint16_t p) { return p > period; });
    const uint32_t i         = static_cast<uint32_t>(at - kProTrackerPeriods);
    if (i == count) return static_cast<uint8_t>(kProTrackerFirstNote + count - 1); // короче таблицы - самая высокая нота
    // Между соседями - ближайший; строгое <: на середине - более высокая нота.
    if (*at != period && i != 0 && at[-1] - period < period - *at) return static_cast<uint8_t>(kProTrackerFirstNote + i - 1);
    return static_cast<uint8_t>(kProTrackerFirstNote + i);
}

uint16_t amiga_note_to_period(uint8_t note) {
    return kNotePeriods.period[note > kNoteMapSize ? kNoteMapSize : note];
}

} // namespace soundsinth::model
