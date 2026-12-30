// SPDX-License-Identifier: MIT
#pragma once

// Reality Adlib Tracker: модули версий 1.0 (9 каналов OPL2) и 2.1 (9 каналов
// OPL3 до четырёх операторов, риффы каналов и инструментов). Поведение - по
// проигрывателю авторов трекера. Файл читается на месте.

#include <cstdint>

#include "core/chiptune/opl_log.h"

namespace soundsinth::chiptune {

class Rad {
public:
    static bool sniff(const uint8_t* d, uint32_t size);
    // false - файл повреждён.
    bool open(const uint8_t* d, uint32_t size);
    void start(OplLog& log);
    void tick();

    OplLog::Chip chip() const { return v2_ ? OplLog::Chip::Opl3 : OplLog::Chip::Opl2; }
    const char* format() const { return "RAD"; }
    uint32_t period() const { return period_; } // тик, отсчёты в 1/65536
    uint32_t loops() const { return loops_; }
    uint32_t version() const { return v2_ ? 0x210 : 0x100; }
    // Первая непустая строка описания.
    const char* title() const { return title_; }
    const char* author() const { return ""; }

private:
    static constexpr uint32_t kChannels = 9, kTracks = 100, kLines = 64, kRiffs = 10, kInstruments = 127;

    // Чтение файла: за концом - нули.
    struct Reader {
        const uint8_t* p;
        const uint8_t* end;
        bool done() const { return p >= end; }
        uint8_t peek() const { return p < end ? *p : uint8_t{0}; }
        uint8_t get() { return p < end ? *p++ : uint8_t{0}; }
        uint32_t word() {
            const uint32_t lo = get();
            return lo | static_cast<uint32_t>(get()) << 8;
        }
        void skip(uint32_t n) { p = n < static_cast<uint32_t>(end - p) ? p + n : end; }
    };
    struct Instrument {
        uint8_t alg = 0, pan[2] = {}, feedback[2] = {}, detune = 0, riff_speed = 0, volume = 0;
        const uint8_t* ops  = nullptr; // операторы в файле
        const uint8_t* riff = nullptr;
        uint8_t number      = 0; // 0 - инструмента нет
    };
    struct Effects {
        int8_t port = 0, volume = 0, tone = 0;
        uint8_t tone_oct = 0, tone_speed = 0;
        uint16_t tone_freq = 0;
    };
    struct Riff {
        Effects fx;
        const uint8_t* at    = nullptr; // nullptr - строк больше нет
        const uint8_t* begin = nullptr;
        uint8_t line = 0, speed = 0, left = 0; // left - тиков до строки, 0 - стоит
        int8_t octave = 0, note = 0;           // нота переноса
        uint8_t last = 0;                      // последний инструмент
        bool updated = false;
    };
    struct Channel {
        Instrument inst;
        Effects fx;
        Riff riff, inst_riff;
        uint8_t last = 0, volume = 0, detune_a = 0, detune_b = 0;
        bool key_on = false, key_off = false, keyed = false;
        uint16_t freq  = 0;
        uint8_t octave = 0;
    };
    struct Note {
        int8_t note = 0, octave = 0;
        uint8_t inst = 0, effect = 0, param = 0, column = 0;
        bool last = false;
    };
    enum class From : uint8_t { Track, Riff, InstRiff };

    void read_title();
    Reader reader(const uint8_t* p) const { return {p, end_}; }
    Instrument instrument(uint32_t number) const;
    uint8_t op(const Instrument& i, uint32_t n, uint32_t field) const;
    Note note(Reader& r, uint8_t& last) const;
    static void transpose(Note& n, int32_t note, int32_t octave);
    const uint8_t* track();
    const uint8_t* line_at(const uint8_t* p, uint32_t line, bool one_channel) const;
    void play_line();
    void play(uint32_t ch, const Note& n, From from, uint32_t op_index = 0);
    void effect(uint32_t ch, const Note& n, From from, uint32_t op_index, Effects& fx);
    void begin_riff(Riff& r, const uint8_t* at, uint32_t speed, const Note& n, bool transposed);
    void tick_riff(uint32_t ch, Riff& r, bool channel_riff);
    void load(uint32_t ch);
    void key(uint32_t ch, uint32_t octave, uint32_t note);
    void slides(uint32_t ch, Effects& fx);
    void slide(uint32_t ch, const Effects& fx, int32_t amount, bool to_tone);
    void aim(const Channel& c, Effects& fx) const;
    void set_volume(uint32_t ch, uint32_t volume);
    static void reset(Effects& fx) { fx.port = fx.volume = fx.tone = 0; }
    uint32_t op_reg(uint32_t ch, uint32_t n) const;
    uint32_t main_reg(uint32_t ch) const;

    OplLog* log_                             = nullptr;
    const uint8_t* file_                     = nullptr;
    const uint8_t* end_                      = nullptr;
    const uint8_t* text_                     = nullptr; // описание
    const uint8_t* inst_at_[kInstruments]    = {};      // за номером инструмента
    const uint8_t* order_                    = nullptr;
    const uint8_t* tracks_[kTracks]          = {};
    const uint8_t* riffs_[kRiffs][kChannels] = {};
    const uint8_t* at_                       = nullptr; // место в паттерне, nullptr - строк больше нет
    uint32_t period_                         = 0;
    uint32_t loops_                          = 0;
    uint32_t played_[4]                      = {}; // позиции, сыгранные в этом проходе
    uint32_t orders_                         = 0;
    uint32_t pos_                            = 0;
    uint8_t first_speed_ = 0, speed_ = 0, left_ = 0, line_ = 0;
    int8_t jump_                    = -1; // строка следующего паттерна
    uint8_t depth_                  = 0;  // вложенность риффов
    uint16_t notes_                 = 0;  // нот за тик
    bool v2_                        = false;
    char title_[detail::kTextBytes] = {};
    Channel ch_[kChannels];
};

} // namespace soundsinth::chiptune
