// SPDX-License-Identifier: MIT
#pragma once

// Живой MIDI с шины: Spectrum 128 выводит MIDI программно через порт A AY.
// Записи в порты AY приходят отводом, разбор собирает из них байты и
// сообщения MIDI.

#include "player/live/live_session.h"

namespace machine::live {

const player::live::LiveInput& ay_tap_input();

} // namespace machine::live
