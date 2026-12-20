// SPDX-License-Identifier: MIT
#pragma once

// Общий разбор команд эффектов загрузчиков: буквенная система S3M и IT,
// цифровая ProTracker у MOD и XM. Особые правила формата (BCD, шкала
// громкости, макросы, темп) загрузчик разбирает до вызова.

#include <cstdint>

#include "core/model/effect.h"

namespace soundsinth::tracker {

// Буква S3M/IT (1 = 'A' .. 26 = 'Z') -> EffectCommand, как у OpenMPT: Cxx -
// номер строки как есть, Vxx - как есть, Zxx - SetMidiMacro. Тонкость слайда
// - в параметре (kQuirkFineSlideInParam), rate не ставится. Неразобранная
// команда (S0x, S7x, вне A..Z) - out не трогается, счётчик effect_cells_dropped.
void decode_st3_effect(uint8_t command, uint8_t param, model::EffectCommand& out);

// Команда ProTracker 0x0..0xC и 0xE -> EffectCommand. 000 - эффекта нет:
// иначе каждая пустая ячейка активна. Cxx режется до 64. Dxx и Fxx у MOD и XM
// разные - их разбирает формат.
void decode_protracker_effect(uint8_t command, uint8_t param, model::EffectCommand& out);

} // namespace soundsinth::tracker
