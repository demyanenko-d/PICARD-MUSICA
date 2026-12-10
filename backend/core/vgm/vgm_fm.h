// SPDX-License-Identifier: MIT
// Обвязка чипов плеера VGM: YM2413, YM2151, OPL2, OPL3, Y8950.
#pragma once

#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

// YM2413: движок OPLL с ПЗУ тембров микросхемы; класс ymfm открывает движок
// наследнику. Девять каналов по 9 разрядов, ритм занимает каналы 7-9.
// VRC7 - тот же движок с другими тембрами, без ритма и каналов 7-9.
struct Opll : Unit {
    struct Core : ymfm::ym2413 {
        Core(ymfm::ymfm_interface& intf, bool vrc7) : ym2413(intf, vrc7 ? ymfm::ds1001::s_default_instruments : nullptr) {}
        fm_engine& engine() { return m_fm; }
        const fm_engine& engine() const { return m_fm; }
    };
    static constexpr uint32_t kChannels     = Core::fm_engine::CHANNELS;
    static constexpr uint32_t kVrc7Channels = 6;
    Intf intf;
    Core core;
    uint32_t channels;
    Box<1> box;

    Opll(const Unit& u, const Blocks&);
    void write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t);
    void run(int32_t* l, int32_t* r, uint32_t n);
    void end(uint32_t n) { run_to(*this, n); }
    uint32_t heard() const { return core.engine().heard_channels((1u << channels) - 1u, kHeard); }
};

// YM2151: восемь каналов по четыре оператора, у канала свои левая и правая
// стороны; отсчёт чипа - вход / 64.
struct Opm2151 : Unit {
    Fm<Opm> fm;
    OpnShadow<272> shadow; // регистры, взятие клавиш по каналу, AMD и PMD
    const uint32_t ratio;  // отсчётов чипа на отсчёт выхода, Q24

    Opm2151(const Unit& u, const Blocks&) : Unit(u), ratio(fm_ratio(spec.clock, 64)) {}
    void write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t);
    void run(int32_t* l, int32_t* r, uint32_t n);
    void end(uint32_t n) { run_to(*this, n); }
    uint32_t heard() const { return fm.engine.heard_channels(Opm::ALL_CHANNELS, kHeard); }
};

// OPL2 (YM3812, YM3526) и OPL3 на движке OPL3.
struct Opl : Unit {
    Fm<Opl3> fm;
    const bool opl3;
    const uint32_t channels;
    const uint32_t ratio; // отсчётов чипа на отсчёт выхода, Q24
    bool wave = false;    // OPL2: формы волны разрешены регистром 1

    Opl(const Unit& u, const Blocks&);
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t);
    // Не встраивается: один на OPL и Y8950.
    SOUNDSINTH_NOINLINE void run(int32_t* l, int32_t* r, uint32_t n);
    void end(uint32_t n) { run_to(*this, n); }
    uint32_t heard() const { return fm.engine.heard_channels((1u << channels) - 1u, kHeard); }
};

// Y8950: OPL без форм волны и ADPCM-B - движок ymfm с памятью из блоков 0x88.
// run и end - свои: унаследованный end считал бы один FM.
struct Y8950 : Opl {
    Rom memory;
    ymfm::adpcm_b_engine adpcm{memory};
    Box<1> box;

    Y8950(const Unit& u, const Blocks& blocks);
    void write(uint32_t at, uint8_t, uint8_t a, uint8_t b, uint8_t);
    void run(int32_t* l, int32_t* r, uint32_t n);
    void end(uint32_t n) { run_to(*this, n); }
    uint32_t heard() const { return Opl::heard() + playing(adpcm); }
};

} // namespace soundsinth::vgm
