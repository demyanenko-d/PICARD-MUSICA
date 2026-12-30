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
// SAP (6502 и POKEY), SNDH (68000 и YM), NSF (6502 и 2A03), SID (6510 и SID
// C64). Ym - запись
// YM5/YM6 с эффектами таймеров: процессора нет, но записи идут между кадрами.
enum class Machine : uint8_t { Ay, Kss, Sap, Sndh, Ym, Nsf, Sid };

// Машина .ay по пробному прогону; у Dual Core их две.
struct AyPart {
    bool beeper = false, saa = false, ay = false, cpc = false, ts = false, pentagon = false;
    bool heard      = false; // громкость AY бывала не нулевой
    uint32_t ay_hz  = chips::kAyClockHz;
    uint32_t length = 0;
    uint32_t fade   = 0;
};

// Итог пробного прогона .ay, KSS, SAP и SNDH и описание трека: берутся из
// проигрывателей загрузки до scratch_leave, после него те не читаются.
struct Probe {
    static constexpr uint32_t kDefaultSong = ~0u; // SNDH: подпесня по умолчанию (тег !#)
    Machine machine                        = Machine::Ay;
    bool dual                              = false; // .ay Dual Core: song и song + 1 разом
    AyPart part[2];
    uint8_t kss_chips       = 0;
    uint32_t song           = 0; // номер песни с 0: KSS - найденная при открытии, прочие - выбранная
    uint16_t pick_seconds   = 0; // длина из плейлиста, 0 - своя
    uint8_t pick_fade       = 0; // затухание из плейлиста, секунд
    uint32_t length         = 0; // кадров без затухания; у SNDH - после INIT
    uint32_t fade           = 0; // .ay: затухание внутри длины, кадров (FadeLength); 0 - своё за концом
    char title[kTextBytes]  = {};
    char author[kTextBytes] = {};
    const char* system      = "ZX Spectrum";
};

// Пробный прогон .ay: чипы, бипер, CPC, строй нот (машина ZX по нему).
void probe_ay(AyEmul& ay, AyPart& p, util::ServiceFn service, void* user);
// Описание трека .ay по пробам его машин.
void describe_ay(Probe& p);
// Пробный прогон KSS: чипы, в которые песня пишет.
void probe_kss(Kss& kss, Probe& p, util::ServiceFn service, void* user);
// После пробы и scratch_leave: эмулятор в постоянной памяти трека,
// заголовок журнала и плеер с подачей.
bool load_emulated(Probe& p, const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error,
                   util::ServiceFn service, void* user);

} // namespace soundsinth::chiptune::detail
