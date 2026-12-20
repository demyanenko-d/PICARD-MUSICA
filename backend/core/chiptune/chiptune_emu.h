// SPDX-License-Identifier: MIT
#pragma once

// Эмулируемые машины .ay, KSS, SAP и SNDH: пробный прогон в проигрывателях
// загрузки и трек, у которого процессор исполняется по ходу игры, а журнал
// VGM подаётся кусками по кадру машины; только для каталога chiptune.

#include <cstdint>

#include "util/service.h"
#include "core/chips/ay_chip.h"
#include "core/chiptune/chiptune_log.h"

namespace soundsinth::chiptune {
class AyEmul;
class Kss;
} // namespace soundsinth::chiptune

namespace soundsinth::chiptune::detail {

// Эмулируемая машина: .ay (Z80 и AY/SAA/бипер), KSS (Z80 MSX и Sega),
// SAP (6502 и POKEY), SNDH (68000 и YM).
enum class Machine : uint8_t { Ay, Kss, Sap, Sndh };

// Итог пробного прогона .ay, KSS, SAP и SNDH и описание трека: берутся из
// проигрывателей загрузки до scratch_leave, после него те не читаются.
struct Probe {
    Machine machine = Machine::Ay;
    bool beeper = false, saa = false, ay = true, cpc = false, ts = false, pentagon = false;
    uint8_t kss_chips       = 0;
    uint32_t ay_hz          = chips::kAyClockHz;
    uint32_t song           = 0; // KSS - найденная при открытии, SAP - выбранная
    uint32_t length         = 0; // кадров без затухания; у SNDH - после INIT
    char title[kTextBytes]  = {};
    char author[kTextBytes] = {};
    const char* system      = "ZX Spectrum";
};

// Пробный прогон .ay: чипы, бипер, CPC, строй нот (машина ZX по нему).
void probe_ay(AyEmul& ay, Probe& p, util::ServiceFn service, void* user);
// Пробный прогон KSS: чипы, в которые песня пишет.
void probe_kss(Kss& kss, Probe& p, util::ServiceFn service, void* user);
// После пробы и scratch_leave: эмулятор в постоянной памяти трека,
// заголовок журнала и плеер с подачей.
bool load_emulated(Probe& p, const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error,
                   util::ServiceFn service, void* user);

} // namespace soundsinth::chiptune::detail
