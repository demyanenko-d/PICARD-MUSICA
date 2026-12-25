// SPDX-License-Identifier: MIT
#include "player/audio/test_tone.h"

#include <atomic>
#include <cmath>
#include <cstring>

#include "core/chips/blep.h"
#include "core/sample_rate.h"

namespace player::audio {

namespace {

using soundsinth::kSampleRateHz;
using soundsinth::chips::blep_add;
using soundsinth::chips::kBlepPhases;
using soundsinth::chips::kBlepTaps;

// Параметры одним словом: утилита пишет, рендер читает раз на буфер.
// Разряд 31 - включён.
std::atomic<uint32_t> s_word{0};

constexpr uint32_t kOn = 1u << 31;
// Поля слова: сигнал - младший байт, частота, уровень, каналы (4 разряда).
constexpr uint32_t kToneFreqLsb     = 8;
constexpr uint32_t kToneLevelLsb    = 16;
constexpr uint32_t kToneChannelsLsb = 24;
constexpr uint32_t kToneByteMask    = 0xffu;
constexpr uint32_t kToneChannelMask = 0x0fu;

// Отсчёты считаются порциями: строка разностей ступенек - на стеке рендера,
// в .bss только её хвост.
constexpr uint32_t kChunk = 64;
// Перепад отсчёта i ложится в отсчёт i или i + 1, второй перепад импульса -
// ещё на один дальше, доля между фазами таблицы - ещё на один: строка
// пишется до i + 3 + kBlepTaps - 1, и всё за порцией переходит в следующую.
constexpr uint32_t kTail = kBlepTaps + 2u;
// Доля отсчёта у времени перепада: фаза таблицы ступенек (kBlepPhases) и
// 256 долей между соседними фазами - вклад делится между ними.
constexpr uint32_t kFracBits = 13;
static_assert((1u << kFracBits) == kBlepPhases * 256u, "fraction bits = table phases x 256");
// Развёртка меняет частоту раз в столько отсчётов: множитель на шаг в float
// тогда точен, а частота меняется на 0.012% за шаг.
constexpr uint32_t kSweepStep = 64;

uint32_t pack(bool on, const ToneParams& p) {
    return (on ? kOn : 0u) | static_cast<uint32_t>(p.signal) | (uint32_t{p.freq} << kToneFreqLsb) | (uint32_t{p.level} << kToneLevelLsb) |
           (static_cast<uint32_t>(p.channels) << kToneChannelsLsb);
}

// Состояние - только задачи рендера.
struct Gen {
    uint32_t word         = 0;                // параметры, под которые оно заведено
    ToneSignal signal     = ToneSignal::Sine; // нули: состояние в .bss, не в .data
    ToneChannels channels = ToneChannels::Both;
    float amp             = 0;
    int32_t peak          = 0;
    uint32_t phase        = 0;
    uint32_t inc          = 0;
    float sweep_hz        = 0;
    float sweep_k         = 0; // множитель частоты на kSweepStep отсчётов
    uint32_t sweep_left   = 0;
    uint32_t cycles       = 0; // периодов от начала пачки
    int32_t level         = 0; // меандр и импульс: итог разностей
    int32_t tail[kTail]   = {};
};
Gen s_gen;

uint32_t inc_of(float hz) {
    return static_cast<uint32_t>(hz * (4294967296.0f / static_cast<float>(kToneRateHz)));
}

void restart(uint32_t word) {
    Gen& g            = s_gen;
    const auto signal = static_cast<ToneSignal>(word & kToneByteMask);
    // Тот же сигнал - фаза и хвост ступенек продолжаются: смена частоты,
    // уровня или каналов без разрыва.
    const bool same      = g.inc != 0 && g.signal == signal;
    const uint32_t phase = same ? g.phase : 0u;
    int32_t tail[kTail]  = {};
    if (same) std::memcpy(tail, g.tail, sizeof(tail));
    g        = Gen{};
    g.word   = word;
    g.signal = signal;
    g.phase  = phase;
    std::memcpy(g.tail, tail, sizeof(tail));
    const uint8_t freq  = static_cast<uint8_t>((word >> kToneFreqLsb) & kToneByteMask);
    const uint8_t level = static_cast<uint8_t>((word >> kToneLevelLsb) & kToneByteMask);
    g.channels          = static_cast<ToneChannels>((word >> kToneChannelsLsb) & kToneChannelMask);
    g.peak              = test_tone_peak(level);
    g.amp               = static_cast<float>(g.peak);
    // Шаг фазы целым счётом: частота точна до 2^-32 периода на отсчёт.
    const uint32_t hz = kToneFreqHz[freq < kToneFreqs ? freq : kToneFreqDefault];
    g.inc             = static_cast<uint32_t>((static_cast<uint64_t>(hz) << 32) / kToneRateHz);
    g.sweep_hz        = 20.0f;
    g.sweep_k = std::exp(std::log(1000.0f) * static_cast<float>(kSweepStep) / (static_cast<float>(kToneSweepSeconds) * static_cast<float>(kToneRateHz)));
    // Меандр: полка по фазе (фаза 0 - начало периода, верхняя полка).
    if (g.signal == ToneSignal::Square) g.level = phase < 0x80000000u ? g.peak : -g.peak;
}

// Перепад d в момент, когда фаза от ph проходит отметку mark (distance -
// сколько до неё осталось, не больше шага): отсчёт at и доля отсчёта.
// Вклад делится между двумя соседними фазами таблицы, сумма - ровно d.
void step_at(int32_t* row, uint32_t at, uint32_t distance, uint32_t inc, int32_t d) {
    const uint32_t q   = static_cast<uint32_t>((static_cast<uint64_t>(distance) << kFracBits) / inc); // 0..2^kFracBits
    const uint32_t idx = at + (q >> kFracBits);
    const uint32_t f   = q & ((1u << kFracBits) - 1u);
    const uint32_t p   = f >> 8;
    const int32_t d2   = static_cast<int32_t>((static_cast<int64_t>(d) * static_cast<int32_t>(f & 255u)) >> 8);
    blep_add(row, idx, p, d - d2);
    if (d2 != 0) {
        if (p + 1u < kBlepPhases) {
            blep_add(row, idx, p + 1u, d2);
        } else {
            blep_add(row, idx + 1u, 0, d2);
        }
    }
}

// n отсчётов сигнала, уже в единицах int16.
void render(int32_t* out, uint32_t n) {
    Gen& g = s_gen;
    // Меандр и импульс: перепады - ступеньками с ограниченной полосой в
    // точный миг, когда фаза проходит отметку. Ступенька на ближайшем
    // отсчёте дрожала бы на отсчёт от периода к периоду.
    const bool edges = g.signal == ToneSignal::Square || g.signal == ToneSignal::Impulse;
    int32_t row[kChunk + kTail];
    if (edges) {
        std::memcpy(row, g.tail, sizeof(g.tail));
        std::memset(row + kTail, 0, n * sizeof(int32_t));
    }
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t ph = g.phase;
        if (g.signal == ToneSignal::Sweep && g.sweep_left-- == 0) {
            g.sweep_left  = kSweepStep - 1u;
            g.inc         = inc_of(g.sweep_hz);
            g.sweep_hz   *= g.sweep_k;
            if (g.sweep_hz >= 20000.0f) g.sweep_hz = 20.0f;
        }
        g.phase            += g.inc;
        const bool wrapped  = g.phase < ph;
        const float x       = static_cast<float>(ph) * (1.0f / 4294967296.0f);
        switch (g.signal) {
            case ToneSignal::Square:
                if (wrapped) {
                    step_at(row, i, 0u - ph, g.inc, 2 * g.peak);
                } else if (ph < 0x80000000u && g.phase >= 0x80000000u) {
                    step_at(row, i, 0x80000000u - ph, g.inc, -2 * g.peak);
                }
                break;
            case ToneSignal::Impulse:
                // Импульс шириной в отсчёт: подъём в миг начала периода,
                // спад ровно на отсчёт позже.
                if (wrapped) {
                    step_at(row, i, 0u - ph, g.inc, g.peak);
                    step_at(row, i + 1u, 0u - ph, g.inc, -g.peak);
                }
                break;
            case ToneSignal::Triangle:
                out[i] = static_cast<int32_t>(std::lround((x < 0.5f ? 4.0f * x - 1.0f : 3.0f - 4.0f * x) * g.amp));
                break;
            case ToneSignal::Burst: {
                const bool loud = (g.cycles / kToneBurstCycles) % 2u == 0u;
                if (wrapped) ++g.cycles;
                out[i] = loud ? static_cast<int32_t>(std::lround(std::sin(6.2831853f * x) * g.amp)) : 0;
                break;
            }
            case ToneSignal::Silence:
                out[i] = 0;
                break;
            default:
                out[i] = static_cast<int32_t>(std::lround(std::sin(6.2831853f * x) * g.amp));
                break;
        }
    }
    if (edges) {
        int32_t level = g.level;
        for (uint32_t i = 0; i < n; ++i) {
            level  += row[i];
            out[i]  = level;
        }
        g.level = level;
        std::memcpy(g.tail, row + n, sizeof(g.tail));
    }
}

} // namespace

void test_tone_set(bool on, const ToneParams& p) {
    s_word.store(pack(on, p), std::memory_order_release);
}

bool test_tone_on() {
    return (s_word.load(std::memory_order_acquire) & kOn) != 0;
}

uint32_t test_tone_rate() {
    return test_tone_on() ? kToneRateHz : kSampleRateHz;
}

int32_t test_tone_peak(uint8_t level) {
    const int8_t db = kToneLevelDb[level < kToneLevels ? level : kToneLevelDefault];
    return static_cast<int32_t>(std::lround(32767.0 * std::pow(10.0, db / 20.0)));
}

void test_tone_fill(int16_t* lr, uint32_t frames) {
    const uint32_t word = s_word.load(std::memory_order_acquire);
    if (word != s_gen.word) restart(word);
    const ToneChannels ch = s_gen.channels;
    int32_t chunk[kChunk];
    for (uint32_t at = 0; at < frames; at += kChunk) {
        const uint32_t n = frames - at < kChunk ? frames - at : kChunk;
        render(chunk, n);
        for (uint32_t i = 0; i < n; ++i) {
            // Выброс ступеньки на 0 dBFS упирается в шкалу.
            const int32_t s = chunk[i] > 32767 ? 32767 : (chunk[i] < -32767 ? -32767 : chunk[i]);
            const auto v    = static_cast<int16_t>(s);
            int16_t* f      = lr + 2u * (at + i);
            f[0]            = ch == ToneChannels::Right ? int16_t{0} : v;
            f[1]            = ch == ToneChannels::Left ? int16_t{0} : (ch == ToneChannels::Antiphase ? static_cast<int16_t>(-v) : v);
        }
    }
}

} // namespace player::audio
