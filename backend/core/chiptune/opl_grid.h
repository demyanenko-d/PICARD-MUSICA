// SPDX-License-Identifier: MIT
#pragma once

// Трекеры AdLib с сеткой "нота, инструмент, эффект" на девяти каналах OPL2:
// Surprise! Adlib Tracker 1 и 2 (SAT, SA2), AMusic (AMD, XMS), BoomTracker 4
// (CFF), DeFy Adlib Tracker (DTM), Mlat (MAD), Digital-FM (DFM), Master
// Tracker (MTR), Faust Music Creator (FMC). Загрузчик приводит паттерны к
// общим ячейкам и командам, играет один проигрыватель. Каналы с десятого -
// на втором OPL2.

#include <cstdint>

#include "core/chiptune/opl_log.h"

namespace soundsinth::chiptune {

class OplGrid {
public:
    // Команды ячейки, общие для форматов. x и y - половины параметра.
    enum Fx : uint8_t {
        kArpeggio,     // полутоны x и y
        kSlideUp,      // каждый тик
        kSlideDown,    //
        kToNote,       // скольжение к ноте
        kVibrato,      // скорость x, глубина y
        kToNoteVolume, // скольжение к ноте и kVolumeSlide
        kVibratoVolume,
        kVolumeSlide, // раз в 4 тика: x - громче, y - тише
        kFastVolume,  // то же каждый тик
        kSlideCount,  // x раз вверх и y раз вниз, по единице в тик
        kRetrigger,   // нота заново каждые y + 1 тиков
        // На строке.
        kTempo,
        kRelease,
        kOneVolume, // x - несущая, y - модулятор, шаг 7
        kJump,
        kVolume,
        kBreak,
        kTremoloDepth,
        kVibratoDepth,
        kVolumeUp,
        kVolumeDown,
        kFineUp,
        kFineDown,
        kRowDelay,     // y строк
        kSpeedTempo,   // до 31 (при постоянной частоте - любая) - скорость, от 50 - темп, 0 - конец
        kLoudness,     // несущая, у параллельного включения и модулятор
        kSpeedOrTempo, // 1-31 - скорость, иначе темп
        kSpeed,        // 0 - это 1
        kModulatorVolume,
        kCarrierVolume,
        kWaves,  // волны несущей и модулятора, 15 - прежняя
        kDepths, // глубина тремоло и вибрато
        kNone,
    };
    struct Cell {
        uint8_t note, inst, fx, x, y;
    };
    static constexpr uint8_t kNoteOff = 127;
    // Регистры операторов: пара - модулятор, несущая.
    struct Instrument {
        uint8_t connection, mode[2], attack[2], sustain[2], wave[2], level[2];
        uint8_t arp_start, arp_speed;
        int8_t slide;
    };
    // Память под паттерны на время перевода модуля в журнал.
    struct Room {
        void* (*take)(void* self, uint32_t bytes);
        void* self;
        template <class T>
        T* get(uint32_t count) const {
            return static_cast<T*>(take(self, count * static_cast<uint32_t>(sizeof(T))));
        }
    };

    static bool sniff(const uint8_t* d, uint32_t avail);
    // Причина отказа или nullptr.
    const char* open(const uint8_t* d, uint32_t size, const Room& room);
    void start(OplLog& log);
    void tick();

    OplLog::Chip chip() const { return channels_ > kChipChannels ? OplLog::Chip::DualOpl2 : OplLog::Chip::Opl2; }
    uint32_t period() const { return period_; } // тик, отсчёты в 1/65536
    uint32_t loops() const { return loops_; }
    const char* format() const { return format_; }
    uint32_t version() const { return version_; }
    const char* title() const { return title_; }
    const char* author() const { return author_; }

private:
    static constexpr uint32_t kChipChannels = 9, kChannels = 18, kTextBytes = 48;
    static constexpr uint8_t kJumpMark = 0x80; // разряд перехода в списке позиций
    enum class Clock : uint8_t { Bpm, Hertz, Fixed };
    static constexpr uint32_t kMaxHertz = 1000; // чаще тиков не бывает: испорченный файл

    struct Channel {
        Cell cell; // команда, действующая до следующей ячейки
        uint16_t freq, to_freq;
        uint8_t oct, to_oct, note, inst;
        uint8_t carrier, modulator; // громкость
        uint8_t to_speed, vib_speed, vib_depth, phase;
        uint8_t arp_at, arp_left;
        bool key;
    };
    // Чтение файла: за концом - нули.
    struct Reader {
        const uint8_t* p;
        const uint8_t* end;
        bool done() const { return p >= end; }
        uint32_t left() const { return static_cast<uint32_t>(end - p); }
        uint8_t get() { return p < end ? *p++ : uint8_t{0}; }
        uint32_t word() {
            const uint32_t lo = get();
            return lo | static_cast<uint32_t>(get()) << 8;
        }
        void skip(uint32_t n) { p = n < left() ? p + n : end; }
        // n байт на месте; nullptr - столько нет, чтение кончено.
        const uint8_t* take(uint32_t n) {
            const uint8_t* const at = p;
            const bool enough       = left() >= n;
            skip(n);
            return enough ? at : nullptr;
        }
    };
    // Порядок регистров инструмента в файле.
    using InstrumentOrder = uint8_t[11];

    const char* open_sat(Reader& r, const Room& room);
    const char* open_amd(Reader& r, const Room& room);
    const char* open_cff(Reader& r, const Room& room);
    const char* open_dtm(Reader& r, const Room& room);
    const char* open_mad(Reader& r, const Room& room);
    const char* open_dfm(Reader& r, const Room& room);
    const char* open_mtr(Reader& r, const Room& room);
    const char* open_fmc(Reader& r, const Room& room);
    // Пустые паттерны и инструменты; дорожек rows строк - patterns * channels.
    bool make(const Room& room, uint32_t patterns, uint32_t rows, uint32_t channels, uint32_t instruments);
    void read_instrument(Instrument& i, const uint8_t* p, const InstrumentOrder& order);
    static void text(char (&out)[kTextBytes], const uint8_t* p, uint32_t n);
    static void extended(Cell& c);
    Cell& cell(uint32_t track, uint32_t row) { return cells_[track * rows_ + row]; }

    const Instrument& instrument(const Channel& c) const;
    void set_tempo(uint32_t tempo);
    void resolve();
    void row();
    void play_cell(uint32_t ch, const Cell& now, uint32_t& delay, bool& moved);
    void each_tick(uint32_t ch);
    void special_arpeggio(uint32_t ch);
    void set_note(uint32_t ch, uint32_t note);
    void strike(uint32_t ch);
    void write_freq(uint32_t ch);
    void write_volume(uint32_t ch);
    void depth(uint8_t bit, bool on);
    void volume(uint32_t ch, int32_t by, bool both);
    void slide_up(uint32_t ch, uint32_t by);
    void slide_down(uint32_t ch, uint32_t by);
    void to_note(uint32_t ch);
    void vibrato(uint32_t ch);

    OplLog* log_            = nullptr;
    Cell* cells_            = nullptr;
    Instrument* inst_       = nullptr;
    const uint8_t* order_   = nullptr;
    const uint8_t* arps_    = nullptr; // особое арпеджио: ноты, за ними команды
    const uint16_t* notes_  = nullptr;
    uint16_t* tracks_       = nullptr; // дорожка + 1 каналам паттернов
    uint32_t patterns_      = 0;
    uint32_t rows_          = 0;
    uint32_t channels_      = 0;
    uint32_t insts_         = 0;
    uint32_t length_        = 0;
    uint32_t restart_       = 0;
    uint32_t active_        = 0; // разряд на канал
    uint32_t version_       = 0;
    uint32_t period_        = 0;
    uint32_t loops_         = 0;
    uint32_t pos_           = 0;
    uint32_t line_          = 0;
    uint32_t left_          = 0; // тиков до строки
    uint16_t tempo_         = 0;
    uint8_t speed_          = 6;
    uint8_t depth_          = 0; // регистр 0xBD
    Clock clock_            = Clock::Bpm;
    bool decimal_           = false; // параметр - x * 10 + y
    bool own_               = false; // каналу N - инструмент N
    bool faust_             = false; // громкость поверх громкости инструмента
    const char* format_     = "";
    char title_[kTextBytes] = {}, author_[kTextBytes] = {};
    Channel ch_[kChannels] = {};
};

} // namespace soundsinth::chiptune
