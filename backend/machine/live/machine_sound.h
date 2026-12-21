// SPDX-License-Identifier: MIT
#pragma once

// Звук машины на шине для звуковой цепочки: эффекты General Sound, живые
// AY/TurboSound, SAA1099, Covox, Soundrive и бипер. Без шины цепочка играет
// только трек.

#include "player/audio/sound_provider.h"

namespace machine::live {

const player::audio::SoundProvider& bus_machine_sound();

// Живые чипы по настройкам: on - включить те, что включены настройками,
// false - выключить все (файл VGM играет своими).
void live_chips_configure(bool on);

} // namespace machine::live
