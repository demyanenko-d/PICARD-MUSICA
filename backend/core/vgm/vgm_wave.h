// SPDX-License-Identifier: MIT
#pragma once

// Обвязка чипов плеера VGM: волновые и прямоугольные чипы приставок - NES
// APU (с FDS), HuC6280, Game Boy, Virtual Boy, WonderSwan, Atari POKEY.

#include <algorithm>
#include <cstdint>
#include <type_traits>

#include "core/chips/gb_apu.h"
#include "core/chips/huc6280.h"
#include "core/chips/nes_apu.h"
#include "core/chips/nes_cart.h"
#include "core/chips/pokey.h"
#include "core/chips/pokey_hw.h"
#include "core/chips/sid_out.h"
#include "core/chips/vsu.h"
#include "core/chips/ws_audio.h"
#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

using chips::GbApu;
using chips::Huc6280;
using chips::NesApu;
using chips::NesCart;
using chips::Pokey;
using chips::PokeyHw;
using chips::SidChip;
using chips::SidOut;
using chips::Vsu;
using chips::WsAudio;

// NES APU: регистр - первый байт команды без разряда 7 (второй чип), память
// DMC - записи в память вида 0xC2. Счёт сразу на частоте выхода.
struct NesApuUnit : Unit {
    NesApu chip;
    const Blocks& blocks;
    uint32_t last = 0;

    NesApuUnit(const Unit& u, const Blocks& b);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) { reg8_write(*this, at, a, b); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Звук картриджа NES: свои регистр и данные, чипы - ChipSpec::flags.
struct NesCartUnit : Unit {
    NesCart chip;

    NesCartUnit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock, static_cast<uint8_t>(spec.flags), kRate); }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) {
        run_to(*this, at);
        chip.write(a, b);
    }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// SID: чипов до трёх - ChipSpec::flags (kHdrSidKind); регистр с номером чипа,
// значение и такт внутри отсчёта. Пара - по сторонам, третий - в середине.
// Чипы и кривые 6581 лежат следом за узлом, сколько их есть в файле.
struct SidUnit : Unit {
    static constexpr uint32_t kChips = 3;
    SidChip* chip;
    SidOut out;
    chips::SidMixes none{0}; // запасной памяти нет

    SidUnit(const Unit& u, const Blocks&);
    static size_t bytes(const ChipSpec& s);
    static uint32_t count(const ChipSpec& s) { return std::min((s.flags & 3u) + 1u, kChips); }
    static bool old(const ChipSpec& s, uint32_t i) { return (s.flags >> (2u + i) & 1u) != 0; }
    uint32_t heard() const;
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// HuC6280 (PC Engine): регистр - младшие 4 разряда первого байта команды,
// разряд 7 - второй чип. Счёт сразу на частоте выхода, стерео.
struct Huc6280Unit : Unit {
    Huc6280 chip;

    // Вариант - Honey in the Sky.
    Huc6280Unit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock, kRate, spec.variant); }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Game Boy: регистр - первый байт команды без разряда 7 (второй чип). Счёт
// сразу на частоте выхода, стерео.
struct DmgUnit : Unit {
    GbApu chip;

    DmgUnit(const Unit& u, const Blocks&) : Unit(u) {
        const bool cgb = spec.variant;
        chip.init(spec.clock, cgb, kRate);
    }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/) { reg8_write(*this, at, a, b); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Virtual Boy VSU: команда - порт (разряд 7 - второй чип), регистр, данные.
// Счёт на частоте вход / 120, к выходу - прямой между отсчётами.
struct VsuUnit : Unit {
    Vsu chip;
    Lerp<2> lerp;

    VsuUnit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock); }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d) { reg16_write(*this, at, a, b, d); }
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// WonderSwan: 0xBC - порт 0x80 + первый байт (разряд 7 - второй чип), 0xC6 -
// запись в ОЗУ волн (адрес в 15 разрядах, разряд 15 - второй чип). Счёт на
// 24000 Гц, как у чипа, к выходу - прямой между отсчётами.
struct WonderSwanUnit : Unit {
    WsAudio chip;
    Lerp<2> lerp;

    WonderSwanUnit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock); }
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t d);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Atari POKEY: регистр - первый байт 0xBB без разряда 7 (второй чип). Моно;
// разряд 31 частоты (ym) - стерео SAP, первый чип слева. Выход Pokey -
// ступеньки BLEP на переключениях каналов. Pokey - ядро для VGM (MAME 0.144, как у VGMPlay), PokeyHw -
// для SAP (по ASAP).
//
// Выход PokeyHw: среднее по четвертям отсчёта, КИХ 64 отвода прореживает в
// 44100 Гц (среднее по целому отсчёту даёт -3.9 дБ у 22 кГц), срез постоянной
// около 20 Гц.
struct PokeyHwOut {
    static constexpr uint32_t kTaps = 64;
    int32_t hist[2 * kTaps]         = {}; // уровни четвертей, дважды: окно без деления по модулю
    uint32_t pos                    = 0;
    int64_t dc                      = 0; // постоянная составляющая, Q16
    uint64_t recip                  = 0; // 2^34 / clock: среднее четверти без деления
};
struct PokeyBlepOut {
    chips::BlepMix<1, kBatch> mix;
    int32_t last = 0; // уровень в строке разностей
};

template <class C>
struct PokeyBaseUnit : Unit {
    static constexpr bool kHw = std::is_same_v<C, PokeyHw>;
    C chip;
    std::conditional_t<kHw, PokeyHwOut, PokeyBlepOut> out;
    uint32_t span_ticks     = 0;     // длина текущего участка без событий, тактов
    uint32_t span_rest      = 0;     // его остаток, в 1/44100 такта
    uint32_t pre_write_rest = 0;     // остаток такта, начатого до записи, в 1/44100 такта
    int32_t pre_write_level = 0;     // его уровень - до записи
    bool rest_is_initial    = false; // остаток - начальная выдержка, уровень текущий

    PokeyBaseUnit(const Unit& u, const Blocks&);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void run(int32_t* l, int32_t* r, uint32_t n);

private:
    // Уровни за need долей (1/44100 такта): f(уровень, долей) подряд.
    template <class F>
    void walk(uint32_t need, F&& f);
    // Отсчёт выхода PokeyHw: четыре четверти через КИХ, без постоянной.
    int32_t hw_sample();
};
using PokeyUnit   = PokeyBaseUnit<Pokey>;
using PokeyHwUnit = PokeyBaseUnit<PokeyHw>;

} // namespace soundsinth::vgm
