// SPDX-License-Identifier: MIT
#pragma once

// Обвязка чипов плеера VGM: YM2413, YM2151, OPL2, OPL3, Y8950.

#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

// YM2413: движок OPLL с ПЗУ тембров микросхемы; класс ymfm открывает движок
// наследнику. Девять каналов по 9 разрядов, ритм занимает каналы 7-9.
// VRC7 - тот же движок с другими тембрами, без ритма и каналов 7-9.
struct Ym2413Unit : Unit {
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

    Ym2413Unit(const Unit& u, const Blocks&);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void run(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const { return core.engine().heard_channels((1u << channels) - 1u, kHeard); }
};

// YM2151: восемь каналов по четыре оператора, у канала свои левая и правая
// стороны; отсчёт чипа - вход / 64.
struct Ym2151Unit : Unit {
    Fm<OpmEngine> fm;
    OpnShadow<kOpmShadowSize> shadow; // регистры, взятие клавиш по каналу, AMD и PMD
    const uint32_t ratio;             // отсчётов чипа на отсчёт выхода, Q24

    Ym2151Unit(const Unit& u, const Blocks&) : Unit(u), ratio(fm_ratio(spec.clock, 64)) {}
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void run(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const { return fm.engine.heard_channels(OpmEngine::ALL_CHANNELS, kHeard); }
};

// OPL2 (YM3812, YM3526) и OPL3 на движке OPL3, на частоте чипа: отсчёт
// выхода - среднее отсчётов чипа (Box). На сетке выхода модулятор с
// сильной обратной связью (почти шум) доходил до несущей интерполяцией -
// хрип вместо тона.
struct Opl3Unit : Unit {
    Fm<Opl3Engine> fm;
    const bool opl3;
    const uint32_t channels;
    Box<2> fmbox;      // стороны L и R на частоте чипа
    bool wave = false; // OPL2: формы волны разрешены регистром 1

    Opl3Unit(const Unit& u, const Blocks&);
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t /*d*/);
    // Не встраивается: один на OPL и Y8950.
    SOUNDSINTH_NOINLINE void run(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const { return fm.engine.heard_channels((1u << channels) - 1u, kHeard); }
};

// Y8950: OPL без форм волны и ADPCM-B - движок ymfm с памятью из блоков 0x88.
// run - свой (FM и ADPCM-B), конец батча - run_to через unit_end.
struct Y8950Unit : Opl3Unit {
    Rom memory;
    ymfm::adpcm_b_engine adpcm{memory};
    Box<1> box;

    Y8950Unit(const Unit& u, const Blocks& blocks);
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    void run(int32_t* l, int32_t* r, uint32_t n);
    uint32_t heard() const { return Opl3Unit::heard() + playing(adpcm); }
};

} // namespace soundsinth::vgm
