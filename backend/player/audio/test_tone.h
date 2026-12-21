// SPDX-License-Identifier: MIT
#pragma once

// Генератор проверки звукового выхода (TOOLS - AUDIO TEST): сигналы для
// осциллографа прямо в буфер вывода, мимо микшера, его фильтра и
// лимитера. Ставит клиент (утилита проверки), играет задача рендера.

#include <cstdint>

namespace player::audio {

enum class ToneSignal : uint8_t { Sine, Square, Triangle, Sweep, Burst, Impulse, Silence };
enum class ToneChannels : uint8_t { Both, Left, Right, Antiphase };

inline constexpr uint32_t kToneSignals           = 7;
inline constexpr const char* kToneSignalNames[]  = {"SINE", "SQUARE", "TRIANGLE", "SWEEP 20-20K", "BURST", "IMPULSE", "SILENCE"};
inline constexpr uint32_t kToneChannelModes      = 4;
inline constexpr const char* kToneChannelNames[] = {"BOTH", "LEFT", "RIGHT", "ANTIPHASE"};
inline constexpr uint16_t kToneFreqHz[]          = {20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 15000, 20000};
inline constexpr uint32_t kToneFreqs             = 11;
inline constexpr uint8_t kToneFreqDefault        = 5; // 1 кГц
inline constexpr int8_t kToneLevelDb[]           = {0, -1, -3, -6, -10, -20, -40, -60};
inline constexpr uint32_t kToneLevels            = 8;
inline constexpr uint8_t kToneLevelDefault       = 3; // -6 dBFS
inline constexpr uint32_t kToneSweepSeconds      = 10;
inline constexpr uint32_t kToneBurstCycles       = 8; // периодов звучит, столько же молчит
// Частота вывода под генератор: ЦАП без своего фильтра (на PICARD -
// TDA1387T) держит отсчёт ступенькой, и на 44.1 кГц синус 20 кГц - две с небольшим
// ступеньки на период. 8x - передискретизация, на которую ЦАП рассчитан.
inline constexpr uint32_t kToneRateHz = 352800;

struct ToneParams {
    ToneSignal signal     = ToneSignal::Sine;
    uint8_t freq          = kToneFreqDefault;
    uint8_t level         = kToneLevelDefault;
    ToneChannels channels = ToneChannels::Both;
};

// Включить с параметрами или выключить. Любое ядро.
void test_tone_set(bool on, const ToneParams& p);
bool test_tone_on();
// Частота вывода, которую просит генератор: kToneRateHz, выключен - 44100.
uint32_t test_tone_rate();
// Размах отсчёта при уровне level: 32767 - 0 dBFS.
int32_t test_tone_peak(uint8_t level);
// Задача рендера: буфер L, R целиком - сигналом генератора.
void test_tone_fill(int16_t* lr, uint32_t frames);

} // namespace player::audio
