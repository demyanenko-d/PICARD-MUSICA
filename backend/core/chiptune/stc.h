// SPDX-License-Identifier: MIT
#pragma once

// Sound Tracker 1.x, скомпилированный модуль (STC): кадр 1/50 с -> регистры
// AY. Поведение - как у проигрывателя ZXTune (module/players/aym/
// soundtracker.cpp). Паттерн хранится началами ячеек в файле.
//
// ST1 (несжатый файл редактора) и ST3 (компилятор ST 3.x) играет тот же
// проигрыватель ZXTune: они переводятся в образ с раскладкой STC в буфере
// kImageMax байт и открываются по нему.

#include <cstdint>
#include <new>
#include <type_traits>

#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

class Stc {
public:
    static constexpr uint32_t kMaxSize   = 0x2600; // дальше ZXTune не смотрит
    static constexpr uint32_t kScanLines = 4096;   // предел прохода по паттерну при открытии
    static constexpr int32_t kNoNote     = -128;   // в ячейке нет ноты (у ST1 бывает нота -1)
    // Образ ST1: таблицы STC (2877 байт) и до 32 паттернов по 3 потока из 64
    // ячеек до 4 байт (сэмпл, огибающая с периодом, нота) и 0xFF; образ ST3 -
    // таблицы и копия файла до 0x1800 байт.
    static constexpr uint32_t kImageMax = 2877 + 32 * 3 * (64 * 4 + 1);
    static_assert(kImageMax >= 2877 + 0x1800, "the ST3 image must fit too");

    enum class Variant : uint8_t { Stc, St1, St3, Count };

    // Заголовок и раскладка областей по проверкам ZXTune.
    static bool sniff(const uint8_t* data, uint32_t size);
    // data живёт дольше объекта; зовётся один раз на свежем объекте. false -
    // не STC или модуль битый.
    bool open(const uint8_t* data, uint32_t size);
    // ST1 и ST3: опознание по проверкам ZXTune и открытие через образ в buf
    // (kImageMax байт, живёт дольше объекта).
    static bool sniff_st1(const uint8_t* data, uint32_t size);
    static bool sniff_st3(const uint8_t* data, uint32_t size);
    bool open_st1(const uint8_t* data, uint32_t size, uint8_t* buf);
    bool open_st3(const uint8_t* data, uint32_t size, uint8_t* buf);
    Variant variant() const { return variant_; }
    // Образ ST1: код kLowNote - нота -1.
    bool low_note() const { return variant_ == Variant::St1; }
    // Образ (ST1, ST3): сэмпл и орнамент обязаны найтись в таблице.
    bool strict() const { return variant_ != Variant::Stc; }
    void frame(ChipRegs& out);
    uint32_t loops() const { return loops_; }
    // Название из поля идентификатора; пустая строка - поля нет или там имя программы.
    void text(bool author, char* out, uint32_t cap) const;
    // ST3 - 3.0, STC и ST1 - 1.0.
    uint16_t version() const { return bcd_version(variant_ == Variant::St3 ? 3 : 1, 0); }

private:
    void reset() { new (this) Stc(); }

    // Огибающая канала: нет, включена командой этой строки, держится дальше.
    enum Env : uint8_t { Off, ThisLine, Held };
    struct Chan {
        int32_t note       = 0;
        int32_t countdown  = -1; // строк сэмпла до петли или конца; -1 - молчит
        uint32_t position  = 0;
        const uint8_t* smp = nullptr; // 99 байт записи сэмпла, nullptr - пустой
        const uint8_t* orn = nullptr; // 33 байта записи орнамента
        Env env            = Off;
    };
    struct Cell {
        int32_t note   = kNoNote;
        int8_t enabled = -1;
        int8_t sample  = -1;
        int8_t orn     = -1;
        int8_t env     = -1; // тип огибающей, -1 - команды нет
        uint8_t period = 0;  // период огибающей
        bool env_off   = false;
        bool env_last  = false; // огибающая позже своего выключения
    };

    bool scan(const uint8_t* entry, ScanUse& use);
    bool pattern_end() const;
    void row();
    void advance();
    uint32_t decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const;
    bool table(uint32_t base, uint32_t bytes, uint32_t count, uint64_t used, bool patterns, const uint8_t** out);
    bool load(const uint8_t* data, uint32_t size);
    void enter(uint32_t pos);
    void new_cell(Chan& c, const Cell& cell);
    int32_t first_pass(const Chan& c) const;
    void next(Chan& c) const;

    const uint8_t* data_                = nullptr;
    uint32_t size_                      = 0;
    uint32_t end_                       = 0; // конец задействованных данных
    uint32_t positions_                 = 0;
    Variant variant_                    = Variant::Stc;
    const uint8_t* title_               = nullptr; // поле названия, у ST1 нет
    uint32_t title_len_                 = 0;
    uint32_t pos_off_                   = 0;
    static constexpr uint32_t kPatterns = 33; // номера 0..32
    const uint8_t* pattern_[kPatterns]  = {};
    const uint8_t* samples_[16]         = {};
    const uint8_t* orns_[16]            = {};

    uint32_t pos_  = 0;
    uint32_t line_ = 0;
    // Паттерн потоком, как у плеера Z80: ячейка канала, пропуск строк до
    // следующей и его длина; ended_ - канал A дошёл до конца.
    uint32_t at_[3]      = {};
    uint32_t counter_[3] = {};
    uint32_t period_[3]  = {};
    uint32_t min_lines_  = 0;
    bool ended_          = false;
    uint32_t tick_       = 0;
    uint32_t loops_      = 0;
    uint32_t env_type_   = 0;
    uint32_t env_tone_   = 0;
    Chan ch_[3];
    ChipRegs regs_;
};
static_assert(std::is_trivially_destructible_v<Stc>, "reset() constructs over the object without destroying it");

} // namespace soundsinth::chiptune
