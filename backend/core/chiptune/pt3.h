// SPDX-License-Identifier: MIT
#pragma once

// Pro Tracker 3.x и Vortex Tracker II (скомпилированный модуль PT3): кадр
// 1/50 с -> регистры AY. Поведение - как у проигрывателя ZXTune
// (module/players/aym/vortex.cpp).
//
// Паттерн целиком не разбирается: на входе в позицию проход по потокам
// каналов запоминает, где в файле начинается ячейка каждой строки, и
// строка разбирается из файла в свой кадр. TurboSound по полю Mode -
// второй экземпляр состояния на паттерне Mode - 1 - (номер паттерна позиции)
// той же строки.

#include <cstdint>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

inline constexpr uint32_t kRegs = 14;

// Регистры чипа после кадра. Значения копятся: регистр, который кадр не
// пишет, остаётся прежним. env - кадр записал R13 (перезапуск огибающей).
struct ChipRegs {
    uint8_t r[kRegs] = {};
    bool env         = false;
};

class Pt3 {
public:
    static constexpr uint32_t kMaxSize     = 0xC000;
    static constexpr uint32_t kMaxPatterns = 85;
    static constexpr uint32_t kMaxRows     = 256;

    // Заголовок и список позиций по проверкам ZXTune, без разбора паттернов.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data - модуль, живёт дольше объекта; зовётся один раз на свежем
    // объекте. false - не PT3 или модуль битый (смещение паттерна вне
    // данных, ни одного сэмпла, номер паттерна > 84).
    bool open(const uint8_t* data, uint32_t size);
    // 2 - TurboSound по полю Mode.
    uint32_t chips() const { return ts_base_ != 0 ? 2u : 1u; }
    // Кадр: регистры чипов, out[1] - только у двух чипов.
    void frame(ChipRegs out[2]);
    // Сколько раз позиции дошли до конца и вернулись на петлю.
    uint32_t loops() const { return loops_; }
    // Название (author = false) или автор из заголовка без пробелов по
    // краям; пустая строка - поля нет.
    void text(bool author, char* out, uint32_t cap) const;

private:
    struct Slider {
        uint32_t period  = 0;
        uint32_t counter = 0;
        int32_t value    = 0;
        int32_t delta    = 0;
        bool update();
    };
    struct Chan {
        bool enabled        = false;
        bool envelope       = false;
        int32_t note        = 0;
        int32_t prev_note   = 0; // звучащая нота, пока портаменто не дошло
        uint32_t sample     = 1;
        uint32_t pos_sample = 0;
        uint32_t orn        = 0;
        uint32_t pos_orn    = 0;
        uint32_t volume     = 15;
        int32_t vol_slide   = 0;
        Slider tone;
        int32_t target        = -1; // нота цели портаменто, -1 - нет
        int32_t slide_delta   = 0;
        int32_t tone_acc      = 0;
        int32_t env_sliding   = 0;
        int32_t noise_sliding = 0;
        uint32_t vib_counter  = 0;
        uint32_t vib_on       = 0;
        uint32_t vib_off      = 0;
    };
    struct Chip {
        Chan ch[3];
        uint32_t env_base = 0;
        Slider env_slider;
        uint32_t noise_base  = 0;
        uint32_t noise_addon = 0;
        ChipRegs regs;
    };
    // Строки паттерна: начало ячейки в файле по каналам (0 - ячейки нет) и
    // скорость строки (0 - не задана).
    struct Rows {
        uint32_t size = 0;
        uint16_t cell[kMaxRows][3];
        uint8_t tempo[kMaxRows];
    };
    // Сэмпл и орнамент: строки в файле, разобрано строк, длина и петля.
    struct Object {
        const uint8_t* lines = nullptr;
        uint32_t parsed      = 0;
        uint32_t size        = 0;
        uint32_t loop        = 0;
    };
    struct Cell;

    int32_t scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns) const;
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period) const;
    Object object(uint32_t offset, uint32_t line_bytes) const;
    void enter(uint32_t pos);
    void load_tempo();
    void new_line(Chip& chip, const Rows& rows);
    void new_cell(Chip& chip, Chan& c, const Cell& cell);
    void synth(Chip& chip);
    void synth_channel(Chip& chip, uint32_t index, int32_t& env_addon);
    uint8_t byte(uint32_t at) const { return at < size_ ? data_[at] : 0u; }

    const uint8_t* data_    = nullptr;
    uint32_t size_          = 0;
    uint32_t version_       = 6;
    const FreqTable* table_ = nullptr;
    uint32_t tempo0_        = 1;
    uint32_t loop_pos_      = 0;
    uint32_t positions_     = 0; // число позиций, сами - с байта 201
    uint32_t pat_off_       = 0;
    uint32_t min_cell_      = 0; // ячейки не раньше конца таблицы паттернов
    uint32_t ts_base_       = 0; // Mode у TurboSound, иначе 0
    Object samples_[32];
    Object orns_[16];

    uint32_t pos_       = 0;
    uint32_t line_      = 0;
    uint32_t quirk_     = 0;
    uint32_t tempo_     = 1;
    uint32_t loop_temp_ = 0; // скорость на входе в позицию петли; 0 - ещё не входили
    uint32_t loops_     = 0;
    Rows rows_[2];
    Chip chips_[2];
};

} // namespace soundsinth::chiptune
