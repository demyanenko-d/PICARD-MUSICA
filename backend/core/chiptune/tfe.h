// SPDX-License-Identifier: MIT
#pragma once

// TFM Music Maker (TF0 - версии 0.1-1.2, TFE - 1.3+): кадр 1/50 с -> записи
// в пару YM2203. Поведение - как у проигрывателя ZXTune
// (module/players/tfm/tfmmusicmaker.cpp).
//
// Файл - образ памяти редактора (1981904 или 4341209 байт), сжатый RLE.
// Целиком он не распаковывается: заголовок и строки используемых паттернов
// (до их длины) кладутся в буфер need() байт, остальное распаковщик только
// отсчитывает.

#include <cstdint>

#include "core/chiptune/tfm.h"

namespace soundsinth::chiptune {

class Tfe {
public:
    // Шаблон начала сжатого файла.
    static bool sniff(const uint8_t* data, uint32_t size);
    // Байт буфера под open: заголовок и используемые паттерны; 0 - не TF0/TFE
    // или заголовок не распаковался.
    static uint32_t need(const uint8_t* data, uint32_t size);
    // buf - need() байт, живёт дольше объекта. false - не TF0/TFE или модуль
    // битый (распаковка не дала ровно образ, дата вне диапазона, нота ниже 12).
    bool open(const uint8_t* data, uint32_t size, uint8_t* buf, uint32_t cap);
    void frame(const TfmSink& sink);
    uint32_t loops() const { return loops_; }
    bool v13() const { return v13_; }
    void text(bool author, char* out, uint32_t cap) const;

private:
    static constexpr uint32_t kChannels = 6;
    static constexpr uint32_t kNoValue  = ~0u;

    // Курсор: позиция, строка, кадр строки, темпы.
    struct Cursor {
        uint32_t pos     = 0;
        uint32_t line    = 0;
        uint32_t tick    = 0;
        uint32_t even    = 0;
        uint32_t odd     = 0;
        uint32_t period  = 0;
        uint32_t counter = 0;
    };
    struct Chan {
        int32_t instrument   = -1; // номер инструмента, -1 - не загружен
        uint32_t algorithm   = kNoValue;
        uint32_t tl[4]       = {};
        int32_t note         = -1;   // в 1/32 полутона, -1 - нет
        int32_t volume       = 0xf8; // в 1/8
        bool tone_change     = false;
        bool volume_change   = false;
        uint32_t arp_pos     = 0;
        uint32_t arp[3]      = {};
        uint32_t arp_value   = 0;
        uint8_t slide_dir    = 0; // слайд строки: 1 - вверх (1xx), 2 - вниз (2xx), 0 - нет
        int32_t slide_up     = 0;
        int32_t slide_down   = 0;
        bool vib_on          = false;
        uint32_t vib_pos     = 0;
        uint32_t vib_speed   = 0;
        int32_t vib_depth    = 0;
        int32_t vib_value    = 0;
        bool vslide_on       = false;
        int32_t vslide_up    = 0;
        int32_t vslide_down  = 0;
        bool porta_on        = false;
        int32_t porta_step   = 0;
        int32_t porta_target = -1;
        uint32_t retrig      = kNoValue;
        uint32_t cut         = kNoValue;
        uint32_t delay       = kNoValue;
    };
    struct Cmd;
    struct Cell;

    bool cell(uint32_t pattern, uint32_t line, uint32_t chan, Cell& out) const;
    uint32_t rows(uint32_t pattern) const;
    bool used(uint32_t pattern) const { return pat_at_[pattern] != kNoValue; }
    // Курсор.
    void line_loaded(Cursor& c);
    bool advance_line(Cursor& c);
    void set_position(Cursor& c, uint32_t pos);
    void reset_cursor(Cursor& c);
    void next_frame();
    // Проигрыватель.
    void new_line(const TfmSink& sink);
    void new_channel(uint32_t index, const Cell& src, const TfmSink& sink);
    void load_instrument(const int32_t* multiplies, Chan& c, uint32_t index, const TfmSink& sink);
    void synth(uint32_t index, const TfmSink& sink);
    void set_tone(uint32_t index, const Chan& c, const TfmSink& sink) const;
    void set_level(const Chan& c, uint32_t index, const TfmSink& sink) const;

    const uint8_t* head_ = nullptr; // распакованный заголовок
    const uint8_t* pats_ = nullptr; // строки используемых паттернов
    bool v13_            = false;
    uint32_t positions_  = 0;
    uint32_t pat_at_[256]; // начало паттерна в pats_, kNoValue - не используется

    Cursor cur_;
    // Цикл 0xE6: снимок начала, счётчик повторов.
    bool loop_begin_ = false;
    Cursor loop_at_;
    uint32_t loop_count_ = 0;
    bool next_           = false; // после строки - переход на снимок
    Cursor next_at_;
    // Петля трека: снимок при первом входе.
    bool loop_saved_ = false;
    Cursor loop_saved_at_;
    uint32_t loops_ = 0;

    bool special_       = false;
    int32_t offsets_[4] = {};
    Chan ch_[kChannels];
};

} // namespace soundsinth::chiptune
