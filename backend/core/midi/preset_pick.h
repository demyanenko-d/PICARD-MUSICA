// SPDX-License-Identifier: MIT
#pragma once

// Какой пресет банка играет канал MIDI: правила GM2 и XG поверх таблицы
// "банк, программа".

#include <cstdint>

#include "core/midi/bank_reader.h"
#include "core/midi/midi_sysex.h"

namespace soundsinth::midi {

// Старший байт банка у XG и GM2.
inline constexpr uint8_t kXgSfxBank      = 64;  // звуковые эффекты
inline constexpr uint8_t kGm2DrumBank    = 120; // ударные GM2
inline constexpr uint8_t kXgSfxKitBank   = 126; // эффекты по клавишам
inline constexpr uint8_t kXgDrumBank     = 127; // ударные XG
inline constexpr uint8_t kGsSfxKitNumber = 56;

// Программа канала. Банк действует не сразу, а со следующей программой.
struct ProgramChoice {
    uint8_t next_bank = 0; // последний Bank Select
    uint8_t bank      = 0;
    uint8_t program   = 0;

    void select(uint8_t p) {
        program = p;
        bank    = next_bank;
    }
};

struct PresetRef {
    uint8_t bank;
    uint8_t program;
};

// Номер программы, под которым у XG лежит набор ударных.
inline constexpr bool is_kit_number(uint8_t program) {
    return program % 8 == 0 ? program <= 48 : program == 1 || program == 25;
}

// Ударные на любом канале: банк 120 у GM2, 126 и 127 у XG. Файлы XG часто
// лишены сброса, тогда решает номер набора; после сброса GS банк 127 -
// мелодические звуки MT-32.
inline constexpr bool bank_is_drums(const ProgramChoice& c, ResetKind mode) {
    if (c.bank == kGm2DrumBank) return true;
    if (c.bank < kXgSfxKitBank || c.bank > kXgDrumBank || mode == ResetKind::Gs) return false;
    return mode == ResetKind::Xg || is_kit_number(c.program);
}

// drum - канал объявлен ударным, mode - последний сброс потока. Свой звук банка
// важнее замены: замена - ближайший эффект GS. key - клавиша; у набора эффектов
// XG без своего пресета она выбирает эффект и сама становится средней до.
PresetRef pick_preset(const bank::Bank& b, const ProgramChoice& c, bool drum, ResetKind mode, uint8_t& key);

} // namespace soundsinth::midi
