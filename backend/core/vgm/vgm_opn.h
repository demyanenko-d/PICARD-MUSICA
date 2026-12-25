// SPDX-License-Identifier: MIT
#pragma once

// Обвязка чипов плеера VGM: YM2203, YM2608, YM2610, YM2612.

#include "core/vgm/vgm_unit.h"

namespace soundsinth::vgm {

// YM2203: три канала FM на движке OPNA (каналы 0-2), SSG и выбор делителя
// входа.
struct Ym2203Unit : Unit {
    static constexpr uint32_t kChannels = 3;
    Fm<OpnaEngine> fm;
    OpnShadow<256> shadow;
    Box<1> box;
    uint8_t sel = 2; // регистры 0x2D-0x2F: 2 - делитель 6, 3 - 3, 0 - 2
    AyChip ssg;
    int32_t ssg_gain;

    Ym2203Unit(const Unit& u, const Blocks&);
    // Делитель входа по выбору sel: отсчёт FM - вход / 72, / 36 или / 24,
    // такт SSG - половина входа, вход или два входа.
    void divider();
    void begin(uint32_t n) { ssg.begin(n, sc->psg.rows); }
    void write(uint32_t at, uint8_t /*cmd*/, uint8_t a, uint8_t b, uint8_t /*d*/);
    // Строки FM - рядом с выходами SSG: его строки разностей живут весь батч.
    void run(int32_t* l, int32_t* r, uint32_t n);
    void end(uint32_t n);
    uint32_t heard() const { return fm.engine.heard_channels((1u << kChannels) - 1u, kHeard) + ssg.heard(); }
};

// YM2610 (OPNB): FM на движке OPNA (каналы 2, 3, 5 и 6; у YM2610B все
// шесть), SSG, шесть каналов ADPCM-A и канал ADPCM-B из образов в блоках
// данных журнала (0x82 и 0x83). ADPCM считается на частоте отсчётов FM,
// ADPCM-A идёт каждый третий отсчёт.
// YM2608 (OPNA) - то же с другой картой регистров: шесть каналов FM (с
// разрядом 7 регистра 0x29, без него три), ADPCM-A - шесть ритм-сэмплов из
// ПЗУ чипа (том и римшот идут через раз), память ADPCM-B - блоки 0x81,
// адреса без сдвига.
struct Ym2610Unit : Unit {
    const bool opna; // YM2608
    Fm<OpnaEngine> fm;
    Box<2> box;     // FM
    Box<2> pcm_box; // ADPCM
    OpnShadow<512> shadow;
    Rom rom;
    ymfm::adpcm_a_engine pcm_a;
    ymfm::adpcm_b_engine pcm_b;
    uint8_t fm_mask;
    uint8_t third = 0;     // отсчёт FM в тройке: ADPCM-A идёт на нулевом
    bool half     = false; // YM2608: такт ADPCM-A без тома и римшота
    AyChip ssg;
    int32_t ssg_gain;

    Ym2610Unit(const Unit& u, const Blocks& blocks);
    void begin(uint32_t n) { ssg.begin(n, sc->psg.rows); }
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t /*d*/);
    void write_opna(uint32_t at, bool hi, uint8_t a, uint8_t b);
    void run(int32_t* l, int32_t* r, uint32_t n);
    void end(uint32_t n);
    uint32_t heard() const { return fm.engine.heard_channels(fm_mask, kHeard) + pcm_a.playing() + playing(pcm_b) + ssg.heard(); }
};

// YM2612: шесть каналов FM на движке OPNA и ЦАП канала 6. Отсчёт канала - 9
// разрядов со знаком; ЦАП подменяет отсчёт канала 6, пока включён.
struct Ym2612Unit : Unit {
    static constexpr uint32_t kChannels = 6;
    Fm<OpnaEngine> fm;
    uint16_t dac_data = 0;     // байт регистра 0x2A со знаком (b ^ 0x80) в разрядах 1-8, разряд 0 - из 0x2C
    bool dac_on       = false; // регистр 0x2B, разряд 7
    uint32_t dac_done = 0;     // отсчётов строки ЦАП батча заполнено
    Box<4> box; // каналы 1-5 слева, они же справа, канал 6 на включённой и на выключенной стороне
    Stream stream;
    OpnShadow<512> shadow;
    const Blocks& blocks; // банк отсчётов ЦАП

    Ym2612Unit(const Unit& u, const Blocks& b) : Unit(u), blocks(b) { set_span(*this, 144); }
    void begin(uint32_t) { dac_done = 0; }
    void write(uint32_t at, uint8_t cmd, uint8_t a, uint8_t b, uint8_t /*d*/);
    void dac_write(uint8_t b) { dac_data = static_cast<uint16_t>((dac_data & 1u) | (static_cast<uint32_t>(b ^ 0x80u) << 1)); }
    // Строка ЦАП батча - до отсчёта to: отсчёт ЦАП или отметка "играет FM".
    // Поток пишет в регистр ЦАП перед каждым отсчётом выхода.
    void dac_run(uint32_t to);
    // Один отсчёт выхода потока ЦАП. Не встраивается: dac_run зовут из
    // трёх мест.
    SOUNDSINTH_NOINLINE void stream_tick();
    // Команды потока ЦАП (stream_command): вид чипа 2 - YM2612, цель -
    // регистр 0x2A первого банка.
    void stream_cmd(uint32_t at, const uint8_t* p);
    // Каналы 1-5 сводятся в стороны до усреднения, канал 6 - отдельно: его
    // отсчёт подменяет ЦАП (строка kChannels батча, с отсчёта done).
    void run(int32_t* l, int32_t* r, uint32_t n);
    // ЦАП подменяет канал 6.
    uint32_t heard() const { return dac_on ? fm.engine.heard_channels(0x1fu, kHeard) + 1u : fm.engine.heard_channels(0x3fu, kHeard); }
};

} // namespace soundsinth::vgm
