// SPDX-License-Identifier: MIT
#pragma once

// Adlib Tracker II версий 1-14: модули A2M и A2T. До 20 дорожек OPL3 (две
// последние - только с ударными), два столбца эффектов, пары дорожек с
// четырьмя операторами, макросы регистров, арпеджио и вибрато инструментов.
// Описание - project_docs/formats/chiptune/opl/a2m.md.

#include <cstdint>

#include "util/service.h"
#include "core/chiptune/opl_grid.h"
#include "core/chiptune/opl_log.h"

namespace soundsinth::chiptune {

class A2m {
public:
    using Room = OplGrid::Room;

    static bool sniff(const uint8_t* d, uint32_t avail);
    // Причина отказа или nullptr. service - между блоками, блок - до 1.1 МБ.
    const char* open(const uint8_t* d, uint32_t size, const Room& room, util::ServiceFn service = nullptr, void* user = nullptr);
    void start(OplLog& log);
    void tick();

    OplLog::Chip chip() const { return OplLog::Chip::Opl3; }
    uint32_t period() const; // тик, отсчёты в 1/65536
    uint32_t loops() const { return loops_; }
    const char* format() const { return format_; }
    uint32_t version() const { return version_; }
    const char* title() const { return title_; }
    const char* author() const { return author_; }

private:
    static constexpr uint32_t kTracks = 20, kOrders = 128, kMaxRows = 256, kTextBytes = 43;
    static constexpr uint32_t kFmBytes = 11, kOldInstrument = 13, kInstrument = 14;
    static constexpr uint32_t kMacroBytes = 3831, kTableBytes = 521, kColumns = 28;
    static constexpr int32_t kKeep = -1; // громкость оператора не меняется

    struct Command {
        uint8_t fx, val;
        bool any() const { return (fx | val) != 0; }
        bool is(uint32_t f, uint32_t v) const { return fx == f && val == v; }
    };
    struct Event {
        uint8_t note, ins;
        Command cmd[2];
    };
    // Колебание частоты или громкости.
    struct Wave {
        uint8_t pos, speed, depth;
        bool fine;
    };
    // Столбец эффектов дорожки.
    struct Slot {
        Command now, last, global; // global - общий слайд с дорожки левее
        uint16_t to_freq;
        uint8_t to_speed;
        uint8_t slide; // последняя скорость слайда частоты
        uint8_t arp_state, arp_note, arp_up[2];
        Wave vibrato, tremolo;
        uint8_t retrig;
        int8_t tremor;
        uint8_t tremor_mod, tremor_car;
    };
    // Макросы инструмента: место в каждом и счётчики.
    struct Macro {
        uint16_t fm_pos, arp_pos, vib_pos, vib_freq;
        uint8_t ins, fm_left, arp_count, arp_table, arp_note, vib_count, vib_table, vib_delay;
    };
    struct Track {
        uint8_t fm[kFmBytes]; // байты инструмента с правками эффектов и макроса
        uint8_t pan;
        uint16_t freq, parked_freq; // разряд 13 - нота нажата
        uint8_t note, ins, voice;   // voice - последний инструмент, ins - 0 после заглушения
        uint8_t mod_loud, car_loud;
        int8_t tune;
        uint8_t cut, delay;
        uint8_t loop_row;
        uint8_t slide_type; // чья громкость: 0 - по соединению, 1 - несущая, 2 - модулятор, 3 - обе
        bool volume_lock, peak_lock, pan_lock, pair_lock;
        bool loop_after_release, restart_on_slide, reset;
        Command cmd[2]; // последние непустые эффекты
        Macro macro;
        Slot slot[2];
    };
    struct Cycle {
        uint8_t length, begin, size, release;
    };
    enum class Move : uint8_t { None, Loop, Jump, Break };
    struct Loader;

    // Инструмент n с единицы; чужой номер - нули.
    const uint8_t* instrument(uint32_t n) const;
    const uint8_t* macro(uint32_t n) const { return macros_ != nullptr && n - 1u < insts_ ? macros_ + (n - 1u) * kMacroBytes : nullptr; }
    const uint8_t* table(uint32_t n) const { return tables_ != nullptr && n != 0 ? tables_ + (n - 1u) * kTableBytes : nullptr; }
    bool blank(uint32_t n) const;
    int32_t fine_tune(uint32_t n) const { return static_cast<int8_t>(instrument(n)[12]); }
    uint32_t connection(uint32_t n) const { return instrument(n)[10] & 1u; }
    bool paired(uint32_t t) const;
    bool joined(uint32_t t) const { return paired(t) && ch_[t].pair_lock; }
    uint32_t sounding(uint32_t t) const { return ch_[t].ins != 0 ? ch_[t].ins : ch_[t].voice; }
    bool single(uint32_t t) const { return drums_ && t >= 16; }

    void put(uint32_t base, uint32_t offset, uint32_t v);
    void write_freq(uint32_t t, uint32_t freq);
    void set_freq(uint32_t t, uint32_t freq);
    void write_envelope(uint32_t t, uint32_t op);
    void write_voice(uint32_t t);
    void key_cut(uint32_t t);
    void key_off(uint32_t t);
    void silence(uint32_t t);

    void set_volume(uint32_t t, int32_t mod, int32_t car, bool pair = false);
    void set_pair_volume(uint32_t t, int32_t volume);
    void instrument_volume(uint32_t t);
    void command_volume(uint32_t t, uint32_t val, bool force);
    void global_volume(int32_t volume);
    void slide_operator(uint32_t t, uint32_t op, bool louder, int32_t by, uint32_t peak);
    void slide_volume(uint32_t t, bool louder, int32_t by);
    void slide_by(uint32_t t, uint32_t val);
    int32_t loudness(uint32_t t) const;

    void slide_freq(uint32_t t, uint32_t by, bool up, uint32_t limit);
    void slide_up(uint32_t t, uint32_t by);
    void slide_down(uint32_t t, uint32_t by);
    void to_note(uint32_t t, const Slot& s);
    void arpeggio(uint32_t t, Slot& s);
    uint32_t wave(Wave& w, bool& up) const;
    void vibrato(uint32_t t, Slot& s);
    void tremolo(uint32_t t, uint32_t column);
    void tremor(uint32_t t, Slot& s);
    void retrigger(uint32_t t, Slot& s, uint32_t every, uint32_t volume);

    void set_instrument(uint32_t t, uint32_t n);
    void strike(uint32_t t, uint32_t note, uint32_t ins, bool macros, bool envelope);
    void start_macros(uint32_t t, uint32_t note, uint32_t ins, uint32_t freq);
    void set_column(Track& c, uint32_t column, uint32_t v);

    void row();
    void prepare(uint32_t t, Event& e);
    void global_slide(uint32_t t, uint32_t column, const Event& e);
    void command(uint32_t t, uint32_t column, const Event& e);
    void start_arpeggio(uint32_t t, uint32_t column, const Event& e);
    void start_to_note(uint32_t t, Slot& s, const Event& e);
    void extended(uint32_t t, uint32_t val, Command other);
    void extended2(uint32_t t, Slot& s, uint32_t val);
    void loop(uint32_t t, uint32_t val);
    void note(uint32_t t, const Event& e);
    void swap_table(uint32_t t, Command cmd, Command other);
    bool outside_loops(uint32_t t) const;

    void each_tick(uint32_t t, uint32_t column);
    void once_a_row(uint32_t t, uint32_t column);
    void each_fourth(uint32_t t, uint32_t column);

    static uint16_t next_step(uint32_t pos, const Cycle& c, bool key, bool wait);
    void macros(uint32_t t);
    void fm_macro(uint32_t t, const uint8_t* m);
    void fm_step(uint32_t t, const uint8_t* step, bool first);
    void arp_macro(uint32_t t, const uint8_t* m);
    void vib_macro(uint32_t t, const uint8_t* m);

    void track_tick();
    void advance();
    bool set_order(uint32_t order);

    OplLog* log_             = nullptr;
    Event* events_           = nullptr;
    uint8_t* loops_left_     = nullptr; // повторы петель: дорожка, строка
    const uint8_t* insts_at_ = nullptr;
    const uint8_t* macros_   = nullptr;
    const uint8_t* tables_   = nullptr;
    const uint8_t* off_      = nullptr; // столбцы макроса, которые не действуют
    uint32_t inst_bytes_     = kInstrument;
    uint32_t insts_          = 0;
    uint32_t patterns_       = 0;
    uint32_t tracks_         = 0;
    uint32_t rows_           = 64;
    const char* format_      = "";
    uint32_t version_        = 0;
    uint32_t loops_          = 0;
    uint32_t order_at_       = 0;
    uint32_t first_order_    = 0;
    uint32_t row_            = 0;
    uint32_t move_to_        = 0; // строка, дорожка петли или позиция
    uint32_t since_row_      = 0; // тиков
    uint32_t delay_          = 0; // тиков задержки строки
    uint32_t macro_at_       = 0;
    uint32_t speedup_        = 1; // тиков макроса на тик трекера
    Move move_               = Move::None;
    uint8_t fourth_          = 0;
    uint8_t tempo_           = 0;
    uint8_t speed_           = 0;
    uint8_t song_tempo_      = 0;
    uint8_t song_speed_      = 0;
    uint8_t flags_           = 0;
    uint8_t pairs_           = 0; // разряд на пару дорожек
    uint8_t depths_          = 0; // регистр 0xBD
    uint8_t volume_          = 0;
    uint8_t wave_            = 0; // таблица колебаний
    uint8_t wave_speed_      = 1;
    bool drums_              = false;
    bool scaled_             = false; // громкость ноты - от громкости инструмента
    uint8_t locks_[kTracks]  = {};
    uint8_t order_[kOrders]  = {};
    char title_[kTextBytes] = {}, author_[kTextBytes] = {};
    Track ch_[kTracks] = {};
};

} // namespace soundsinth::chiptune
