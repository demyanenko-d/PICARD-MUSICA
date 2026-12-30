// SPDX-License-Identifier: MIT
#pragma once

// Звук машины на шине для звуковой цепочки: эффекты General Sound, живые
// AY/TurboSound, SAA1099, Covox, Soundrive и бипер. Без шины цепочка играет
// только трек.

#include "player/audio/sound_provider.h"

#include "machine/events.h"

namespace machine::live {

const player::audio::SoundProvider& bus_machine_sound();

// Живые чипы по настройкам: on - включить те, что включены настройками,
// false - выключить все (файл VGM играет своими).
void live_chips_configure(bool on);

// Сменилась программа машины - сброс машины или запуск из навигатора: AY и
// SAA сброшены, как линией RESET (регистры прежней программы не звучат
// под новой); музыка без хоста по настройке STOP_MUSIC_ON_RESET
// останавливается, иначе карта GS - лёгким сбросом. why - MachineReset или
// ProgramStart, для строки журнала.
void sound_after_program_change(MusicStop why);

// Весь звук платы - в исходное, при любой настройке: живые чипы, карта GS,
// музыка.
void sound_reset();

} // namespace machine::live
