// SPDX-License-Identifier: MIT
#include "core/midi/midi_fx.h"

#include <cstring>

#include "platform/compiler.h"

#include "core/sample_rate.h"

namespace soundsinth::midi {

using model::DelayConfig;

namespace {

// Типы XG, старший байт.
constexpr uint8_t kDelayLcr   = 0x05;
constexpr uint8_t kDelayLr    = 0x06;
constexpr uint8_t kEcho       = 0x07;
constexpr uint8_t kCrossDelay = 0x08;
constexpr uint8_t kKaraoke    = 0x14;
constexpr uint8_t kTempoDelay = 0x15;
constexpr uint8_t kTempoCross = 0x16;

constexpr uint8_t kPartOff   = 127;
constexpr uint8_t kUnity     = 64; // возврат 0 дБ; у Dry/Wet - поровну
constexpr int32_t kUnityQ14  = 1 << 14;
constexpr uint32_t kDryWet   = 9; // параметр 10
constexpr int32_t kDampSteps = 10;

// Поля задержки GS: адреса 40 01 50..5A по порядку.
enum GsField : uint8_t { kMacro, kPreLpf, kTime, kRatioLeft, kRatioRight, kLevelCenter, kLevelLeft, kLevelRight, kLevel, kFeedback, kToReverb };
static_assert(kToReverb + 1 == kFxGsParams, "a name for every GS delay address");

enum class Kind : uint8_t { Other, Reverb, Chorus, Delay };

// Ранние отражения и гейт - тоже реверберация: коротких у нас нет.
constexpr Kind kind_of(uint8_t type) {
    if ((type >= 0x01 && type <= 0x04) || (type >= 0x09 && type <= 0x0b) || (type >= 0x10 && type <= 0x13)) return Kind::Reverb;
    if (type == 0x41 || type == 0x42) return Kind::Chorus;
    if ((type >= kDelayLcr && type <= kCrossDelay) || (type >= kKaraoke && type <= kTempoCross)) return Kind::Delay;
    return Kind::Other;
}

// У этих типов параметры двухбайтные: короткие адреса Insertion не действуют.
constexpr bool wide_params(uint8_t type) {
    return type >= kDelayLcr && type <= kCrossDelay;
}

uint8_t clip7(uint32_t v) {
    return static_cast<uint8_t>(v > 127 ? 127 : v);
}

// Время в 0.1 мс - в отсчёты линии.
uint16_t samples_of(uint32_t tenths) {
    const uint32_t n = tenths > 20000u ? model::kDelayLineLen : tenths * (kSampleRateHz / 100u) / 100u;
    return static_cast<uint16_t>(n < 1 ? 1 : (n >= model::kDelayLineLen ? model::kDelayLineLen - 1u : n));
}

// Обратная связь 1..127, центр 64 - ноль.
int16_t feedback_of(uint32_t v) {
    return static_cast<int16_t>((static_cast<int32_t>(v < 1 ? 1 : (v > 127 ? 127 : v)) - 64) * 512);
}

uint16_t damp_of(uint32_t tenths) {
    return static_cast<uint16_t>(4096u * (tenths < 1 ? 1 : (tenths > kDampSteps ? kDampSteps : tenths)) / kDampSteps);
}

// Длина ноты у задержек в долях такта: 64T, 64., 32, 16T, 32., 16, 8T, 16.,
// 8, 4T, 8., 4, 2T, 4., 2 - в 1/96 четверти.
uint32_t note_time(uint32_t index, uint32_t beat) {
    constexpr uint8_t kNote[] = {4, 9, 12, 16, 18, 24, 32, 36, 48, 64, 72, 96, 128, 144, 192};
    constexpr uint32_t kLast  = sizeof(kNote) - 1u;
    return beat * kNote[index > kLast ? kLast : index] / 96u;
}

// Время задержки GS 01..73h в 0.1 мс: отрезки с постоянным шагом.
uint32_t gs_time(uint8_t v) {
    struct Segment {
        uint8_t from;
        uint8_t step;
        uint16_t start;
    };
    constexpr Segment kSegments[] = {{0x69, 0, 5000}, {0x5a, 200, 2000}, {0x50, 100, 1000}, {0x46, 50, 500}, {0x37, 20, 200},
                                     {0x2d, 10, 100}, {0x23, 5, 50},     {0x14, 2, 20},     {0x01, 1, 1}};
    if (v > 0x73) v = 0x73;
    if (v >= kSegments[0].from) return kSegments[0].start + (v - kSegments[0].from) * 500u;
    for (const Segment& s : kSegments) {
        if (v >= s.from) return s.start + static_cast<uint32_t>(v - s.from) * s.step;
    }
    return 1;
}

// Пинг-понг: прямой ход first, обратный second. На моно линии - два отвода и
// петля в полный оборот, за оборот сигнал проходит обратную связь дважды.
void ping_pong(DelayConfig& c, uint32_t to_left, uint32_t to_right, uint32_t feedback, uint32_t input) {
    const int32_t fb = feedback_of(feedback);
    if (input == 2) { // вход с обеих сторон - два встречных эха
        c.left         = samples_of(to_left);
        c.right        = samples_of(to_right);
        c.loop         = samples_of((to_left + to_right) / 2u);
        c.left_q14     = static_cast<int16_t>(kUnityQ14);
        c.right_q14    = static_cast<int16_t>(kUnityQ14);
        c.feedback_q15 = static_cast<int16_t>(fb);
        return;
    }
    const bool left_first = input == 1; // вход справа звучит сперва слева
    const uint16_t near   = samples_of(left_first ? to_left : to_right);
    const uint16_t far    = samples_of(to_left + to_right);
    const int16_t echo    = static_cast<int16_t>(fb / 2);
    c.left                = left_first ? near : far;
    c.right               = left_first ? far : near;
    c.loop                = far;
    c.left_q14            = left_first ? static_cast<int16_t>(kUnityQ14) : echo;
    c.right_q14           = left_first ? echo : static_cast<int16_t>(kUnityQ14);
    c.feedback_q15        = static_cast<int16_t>(fb * fb / 32768);
}

int16_t scale_level(int32_t q14, uint32_t level) {
    return static_cast<int16_t>(q14 * static_cast<int32_t>(level) / kUnity);
}

} // namespace

SOUNDSINTH_COLD void EffectBlocks::reset(ResetKind mode) {
    for (Block& b : blocks_) {
        b        = Block{};
        b.level  = kUnity;
        b.part   = kPartOff;
        b.type   = 0;
        b.system = false;
    }
    blocks_[kFxVariation].type = kDelayLcr;
    load_defaults(blocks_[kFxVariation]);
    gs_mode_ = mode == ResetKind::Gs;
    gs_[0]   = 0xff;
    set(fx_id(kFxGsDelay, kMacro), 0);
}

SOUNDSINTH_COLD void EffectBlocks::load_defaults(Block& b) {
    struct Defaults {
        uint8_t type;
        uint8_t lsb;
        uint16_t p[kParams];
    };
    static constexpr Defaults kDefaults[] = {
        {kDelayLcr, 0, {3333, 1667, 5000, 5000, 74, 100, 10, 0, 0, 32}},
        {kDelayLr, 0, {2500, 3750, 3752, 3750, 87, 10, 0, 0, 0, 32}},
        {kEcho, 0, {1700, 80, 1780, 80, 10, 1700, 1780, 0, 0, 32}},
        {kCrossDelay, 0, {1700, 1750, 111, 1, 10, 0, 0, 0, 0, 32}},
        {kKaraoke, 0, {63, 97, 0, 48, 0, 0, 0, 0, 0, 64}},
        {kKaraoke, 1, {55, 105, 0, 50, 0, 0, 0, 0, 0, 64}},
        {kKaraoke, 2, {43, 110, 14, 53, 0, 0, 0, 0, 0, 64}},
        {kTempoDelay, 0, {11, 80, 10, 0, 0, 0, 0, 0, 0, 32}},
        {kTempoCross, 0, {8, 8, 111, 1, 10, 0, 0, 0, 0, 32}},
    };
    std::memset(b.p, 0, sizeof(b.p));
    b.p[kDryWet] = 40;
    for (const Defaults& d : kDefaults) {
        if (d.type == b.type && (d.lsb == 0 || d.lsb == b.type_lsb)) std::memcpy(b.p, d.p, sizeof(b.p));
    }
}

void EffectBlocks::set(uint8_t id, uint8_t value) {
    const uint8_t block = static_cast<uint8_t>(id / kFxFields);
    const uint8_t field = static_cast<uint8_t>(id % kFxFields);
    value               = static_cast<uint8_t>(value & kDataMask);
    if (block == kFxGsDelay) {
        if (field >= kFxGsParams) return;
        gs_[field] = value;
        if (field != kMacro) return;
        // Delay 1..4, Pan Delay 1..4, Dly To Rev, PanRepeat - с адреса 52.
        static constexpr uint8_t kMacros[][kFxGsParams - kTime] = {
            {97, 1, 1, 127, 0, 0, 64, 80, 0},      {106, 1, 1, 127, 0, 0, 64, 80, 0},    {115, 1, 1, 127, 0, 0, 64, 72, 0},
            {83, 1, 1, 127, 0, 0, 64, 72, 0},      {105, 12, 24, 0, 125, 60, 64, 74, 0}, {109, 12, 24, 0, 125, 60, 64, 71, 0},
            {115, 12, 24, 0, 120, 64, 64, 73, 0},  {93, 12, 24, 0, 120, 64, 64, 72, 0},  {109, 12, 24, 0, 114, 60, 64, 61, 36},
            {110, 21, 32, 97, 127, 67, 64, 40, 0},
        };
        gs_[kPreLpf] = 0;
        if (value < sizeof(kMacros) / sizeof(kMacros[0])) std::memcpy(gs_ + kTime, kMacros[value], sizeof(kMacros[0]));
        return;
    }
    if (block > kFxGsDelay) return;
    Block& b = blocks_[block];
    if (field >= kFxParam && field < kFxParam + 2u * kParams) {
        uint16_t& p      = b.p[(field - kFxParam) / 2u];
        const bool upper = (field - kFxParam) % 2u == 0;
        p                = static_cast<uint16_t>(upper ? (p & kDataMask) | value << 7 : (p & ~kDataMask) | value);
        return;
    }
    if (field >= kFxShortParam && field < kFxShortParam + kParams) {
        if (!wide_params(b.type)) b.p[field - kFxShortParam] = value;
        return;
    }
    switch (field) {
        case kFxType:
            b.type     = value;
            b.type_lsb = 0;
            load_defaults(b);
            break;
        case kFxTypeLsb:
            b.type_lsb = value;
            load_defaults(b);
            break;
        case kFxReturn:
            b.level = value;
            break;
        case kFxToReverb:
            b.reverb = value;
            break;
        case kFxConnection:
            b.system = value != 0;
            break;
        case kFxPart:
            b.part = value;
            break;
        default:
            break;
    }
}

void EffectBlocks::add(const Block& b, uint8_t index, uint32_t level, FxSends& out) {
    const uint32_t gain = return_of(b);
    if (level == 0 || gain == 0) return;
    switch (kind_of(b.type)) {
        case Kind::Reverb:
            out.reverb = clip7(out.reverb + level * gain / kUnity);
            break;
        case Kind::Chorus:
            out.chorus = clip7(out.chorus + level * gain / kUnity);
            break;
        case Kind::Delay:
            // Возврат - в уровнях отводов. Линия одна: два эха на партии - первое.
            if (out.delay != 0) break;
            out.delay       = clip7(level);
            out.delay_block = index;
            break;
        case Kind::Other:
            break;
    }
}

FxSends EffectBlocks::sends(uint8_t ch, uint8_t cc91, uint8_t cc93, uint8_t cc94) const {
    FxSends out;
    out.reverb = cc91;
    out.chorus = cc93;
    for (uint8_t i = 0; i < kFxGsDelay; ++i) {
        const Block& b = blocks_[i];
        if (i == kFxVariation && b.system) {
            add(b, i, cc94, out);
        } else if (b.part == ch) {
            // Поровну сухого и обработанного - посыл в полную громкость.
            add(b, i, clip7(2u * b.p[kDryWet]), out);
        }
    }
    if (gs_mode_ && out.delay == 0 && gs_[kLevel] != 0) {
        out.delay       = cc94;
        out.delay_block = kFxGsDelay;
    }
    return out;
}

SOUNDSINTH_COLD DelayConfig EffectBlocks::gs_delay() const {
    DelayConfig c;
    const uint32_t time = gs_time(gs_[kTime]);
    const auto ratio    = [&](uint8_t r) { return samples_of(time * (r < 1 ? 1u : r) / 24u); };
    // Возврат 64 у GS - на 1.5 дБ ниже, чем у XG.
    const auto level = [&](uint8_t v) { return scale_level(kUnityQ14 * 27 / 32 * v / 127, gs_[kLevel]); };
    c.center         = samples_of(time);
    c.left           = ratio(gs_[kRatioLeft]);
    c.right          = ratio(gs_[kRatioRight]);
    c.loop           = c.center;
    c.center_q14     = level(gs_[kLevelCenter]);
    c.left_q14       = level(gs_[kLevelLeft]);
    c.right_q14      = level(gs_[kLevelRight]);
    c.feedback_q15   = feedback_of(gs_[kFeedback]);
    c.reverb_q14     = static_cast<uint16_t>(kUnityQ14 * gs_[kToReverb] / 127);
    return c;
}

SOUNDSINTH_COLD DelayConfig EffectBlocks::delay(uint8_t block, uint32_t beat) const {
    if (block >= kFxGsDelay) return gs_delay();
    const Block& b    = blocks_[block];
    const uint16_t* p = b.p;
    DelayConfig c;
    switch (b.type) {
        case kDelayLcr:
            c.left         = samples_of(p[0]);
            c.right        = samples_of(p[1]);
            c.center       = samples_of(p[2]);
            c.loop         = samples_of(p[3]);
            c.left_q14     = static_cast<int16_t>(kUnityQ14);
            c.right_q14    = static_cast<int16_t>(kUnityQ14);
            c.center_q14   = static_cast<int16_t>(kUnityQ14 * clip7(p[5]) / 127);
            c.feedback_q15 = feedback_of(p[4]);
            c.damp_q12     = damp_of(p[6]);
            break;
        case kDelayLr:
        case kEcho: {
            const bool echo = b.type == kEcho;
            c.left          = samples_of(p[0]);
            c.right         = samples_of(p[echo ? 2 : 1]);
            c.loop          = samples_of(echo ? p[0] : p[2]);
            c.left_q14      = static_cast<int16_t>(kUnityQ14);
            c.right_q14     = static_cast<int16_t>(kUnityQ14);
            c.feedback_q15  = feedback_of(p[echo ? 1 : 4]);
            c.damp_q12      = damp_of(p[echo ? 4 : 5]);
            break;
        }
        case kCrossDelay:
            ping_pong(c, p[1], p[0], p[2], p[3]);
            c.damp_q12 = damp_of(p[4]);
            break;
        case kTempoCross:
            ping_pong(c, note_time(p[1], beat), note_time(p[0], beat), p[2], p[3]);
            c.damp_q12 = damp_of(p[4]);
            break;
        case kKaraoke:
        default: {
            // Караоке: шаг времени 400 мс / 127, срез верха 34..60 - 1..20 кГц.
            const bool karaoke = b.type == kKaraoke;
            c.center           = samples_of(karaoke ? p[0] * 4000u / 127u : note_time(p[0], beat));
            c.loop             = c.center;
            c.center_q14       = static_cast<int16_t>(kUnityQ14);
            c.feedback_q15     = feedback_of(p[1]);
            c.damp_q12         = karaoke ? damp_of(p[3] < 34 ? 1u : 1u + (p[3] - 34u) * 9u / 26u) : 4096;
            break;
        }
    }
    const uint32_t level = return_of(b);
    c.left_q14           = scale_level(c.left_q14, level);
    c.right_q14          = scale_level(c.right_q14, level);
    c.center_q14         = scale_level(c.center_q14, level);
    c.reverb_q14         = static_cast<uint16_t>(kUnityQ14 * b.reverb / 127);
    return c;
}

} // namespace soundsinth::midi
