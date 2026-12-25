// SPDX-License-Identifier: MIT
#pragma once

// Обвязка чипов плеера VGM: SN76489, AY-3-8910, SAA1099, SCC, бипер, DMA Atari STE.

#include "core/chips/blep.h"
#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

struct Sn76489Unit : Unit {
    SnChip chip;

    Sn76489Unit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock, spec.sn, kRate); }
    void begin(uint32_t n) { chip.begin(n, sc->psg.rows); }
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t /*b*/, uint8_t /*d*/);
    void end(uint32_t n);
};

struct Ay8910Unit : Unit {
    AyChip chip;

    // Флаги заголовка 0x79: разряд 1 - один выход (выходы каналов соединены, Atari ST).
    static constexpr uint32_t kFlagSingleOutput = 0x02u;

    // Вариант - YM2149 (свои уровни).
    Ay8910Unit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock, spec.variant, kRate, (spec.flags & kFlagSingleOutput) != 0); }
    void begin(uint32_t n) { chip.begin(n, sc->psg.rows); }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void end(uint32_t n);
};

struct Saa1099Unit : Unit {
    SaaChip chip;

    Saa1099Unit(const Unit& u, const Blocks&) : Unit(u) { chip.init(spec.clock, kRate); }
    void begin(uint32_t n) { chip.begin(n, sc->psg.rows); }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void end(uint32_t n);
};

struct SccUnit : Unit {
    SccChip chip;

    SccUnit(const Unit& u, const Blocks&);
    // Порт, регистр, данные.
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t d);
    void run(int32_t* l, int32_t* r, uint32_t n);
};

// Бипер: уровень 0 или kLevel, каждое переключение - ступенька BLEP в своём
// отсчёте и фазе. Уровень - как у живого бипера (dac_live, по WoS 16384) и у
// Fuse: два канала AY на громкости 15 в раскладке ACB. Зазвучал (live) - с
// kLive переключений: одиночные щелчки порта бипером не считаются.
struct BeeperUnit : Unit {
    static constexpr int32_t kLevel        = 16384;
    static constexpr uint32_t kLive        = 16;
    uint32_t toggles                       = 0;
    int32_t row[kBatch + chips::kBlepTaps] = {};
    int32_t acc                            = 0;
    int32_t level                          = 0;

    BeeperUnit(const Unit& u, const Blocks&) : Unit(u) {}
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t /*b*/, uint8_t /*d*/);
    void end(uint32_t n);
    uint32_t heard() const { return acc != 0 ? 1u : 0u; }
};

// DMA Atari STE: 0xE2, разряд 7 второго байта 0 - фаза (0-4) и отсчёты int8
// L/R, 1 - LMC1992: ослабление L/R в дБ и YM в смеси. LMC1992 ослабляет всю
// сумму, сведённую до него (в SNDH - YM). Полная шкала - 1.63 канала YM на
// 15 (сведение psgplay).
struct SteDmaUnit : Unit {
    static constexpr int32_t kStep    = 105;   // 16384 * 1.63 / 255
    static constexpr int32_t kUnity   = 32768; // усиление LMC1992 0 дБ, Q15
    static constexpr uint32_t kLmcMax = 4;     // смен LMC1992 за батч
    struct Lmc {
        uint32_t at;
        int32_t g[2];
        bool psg;
    };
    int32_t row[2][kBatch + chips::kBlepTaps] = {};
    int32_t acc[2]                            = {};
    int32_t level[2]                          = {};
    int32_t g[2]                              = {kUnity, kUnity};
    bool psg                                  = true;
    Lmc lmc[kLmcMax]                          = {};
    uint32_t lmc_n                            = 0;

    SteDmaUnit(const Unit& u, const Blocks&) : Unit(u) {}
    void write(uint32_t /*at*/, uint8_t /*cmd*/, uint8_t /*a*/, uint8_t /*b*/, uint8_t /*d*/) {}
    void long_cmd(uint32_t at, const uint8_t* p);
    void end(uint32_t n);
    uint32_t heard() const { return acc[0] != 0 || acc[1] != 0 ? 1u : 0u; }

private:
    void mix(uint32_t from, uint32_t to);
};

} // namespace soundsinth::vgm
