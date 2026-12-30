// SPDX-License-Identifier: MIT
#pragma once

// PSID и RSID: код 6510 Commodore 64, звук - один, два или три SID.
//
// Машина: 6510 985248 Гц PAL (312 строк по 63 такта) или 1022727 Гц NTSC
// (263 по 65), два CIA 6526 (таймеры, прерывания, часы), растровое прерывание
// и плохие строки VIC, порт 0001 и банки памяти. ПЗУ C64 нет: на месте
// KERNAL и BASIC - страница своих заглушек с точками входа, которыми
// пользуются мелодии.
//
// PSID с PLAY: INIT с номером песни, PLAY - по прерыванию таймера CIA 1 или
// кадра; остальные ставят прерывания сами. Записи SID уходят с номером такта
// внутри отсчёта журнала.

#include <cstdint>

#include "core/chips/sid_voice.h"
#include "core/chiptune/cmd_sink.h"
#include "core/cpu/m6502.h"

namespace soundsinth::chiptune {

// Таймеры, часы и прерывания 6526. Время - такт кадра машины; счёт ленивый:
// состояние догоняет такт при обращении.
class Cia {
public:
    static constexpr int32_t kNever = 0x3fffffff;

    void reset() { *this = Cia(); }
    uint8_t read(uint8_t reg, int32_t now);
    void write(uint8_t reg, uint8_t v, int32_t now);
    void sync(int32_t now);
    // Такт, с которого линия запроса активна: прошедший или будущий.
    int32_t due() const;
    bool pending() const { return (flags_ & mask_) != 0; }
    // Линия опускается на такт позже флага.
    bool active(int32_t now) const { return pending() && now > raised_; }
    // Кадр длиной n тактов кончился.
    void rebase(int32_t n);

private:
    struct Timer {
        uint16_t latch = 0xffff;
        uint16_t value = 0xffff; // счёт: стоящего или загруженный последним
        int32_t zero   = kNever; // такт опустошения, когда считает такты
        uint8_t ctrl   = 0;
        int32_t period() const { return latch + 1; }
        uint16_t count(int32_t now) const;
        // Опустошения к такту now; одиночный запуск останавливает таймер.
        uint32_t underflows(int32_t now);
        uint32_t clocked(uint32_t pulses);
        void stop_one_shot();
    };
    void control(Timer& t, uint8_t v, uint8_t source, int32_t now);
    bool cascade() const { return (b_.ctrl & 0x41u) == 0x41u; }
    int32_t b_due() const;

    Timer a_, b_;
    int32_t raised_  = 0; // такт, с которого линия активна
    uint8_t flags_   = 0; // ICR: запросы
    uint8_t mask_    = 0;
    uint8_t sdr_     = 0;
    uint8_t port_[4] = {0xff, 0xff, 0, 0};
    uint32_t tod_    = 0; // тактов с начала десятой секунды
    uint32_t tenths_ = 0;
};

class Sid {
public:
    static constexpr uint32_t kMemBytes    = 65536 + 2 * 4096; // ОЗУ, страница заглушек, регистры как команды
    static constexpr uint32_t kDefaultSecs = 180;              // длины в файле нет
    static constexpr uint32_t kQuietSecs   = 7;                // паузы внутри музыки бывают до 6 с
    static constexpr uint32_t kStartSecs   = 15;
    static constexpr uint32_t kTextBytes   = 72;
    static constexpr uint32_t kMaxChips    = 3;
    static constexpr uint32_t kParts       = 4;

    static bool sniff(const uint8_t* d, uint32_t size);
    // Разбор заголовка; song < 0 - песня по умолчанию. nullptr - годится,
    // иначе причина отказа.
    const char* open(const uint8_t* d, uint32_t size, int32_t song = -1);
    // Память машины (kMemBytes) к первому кадру; файл дальше не нужен.
    void start(uint8_t* mem);
    // Кадр машины: записи чипов - в sink, отсчёт - от начала кадра.
    void frame(const CmdSink& sink);
    // Кадр по частям, чтобы его счёт не задерживал звук: отсчёт записи - от
    // начала части. Возвращает отсчётов в части.
    uint32_t part(const CmdSink& sink);
    bool whole() const { return part_ == 0; } // последняя часть кадра сделана
    uint32_t period_samples() const { return chiptune::period_samples(base_, frame_, clock()); }

    uint32_t clock() const { return ntsc_ ? 1022727u : 985248u; }
    uint32_t period_cycles() const { return frame_; }
    uint32_t rate() const { return (clock() + frame_ / 2u) / frame_; }
    uint32_t periods() const { return kDefaultSecs * rate(); }
    // Кадров до последнего слышного; мелодия кончилась - тишина после него
    // длится kQuietSecs (до первого звука - kStartSecs).
    uint32_t heard_to() const { return heard_to_; }
    bool over() const { return frames_ >= heard_to_ + (heard_to_ != 0 ? kQuietSecs : kStartSecs) * rate(); }
    uint32_t song() const { return song_; }
    uint32_t songs() const { return songs_; }
    uint32_t chips() const { return chips_; }
    // Разряд на чип: 6581, иначе 8580.
    uint8_t old_chips() const { return old_; }
    const char* title() const { return name_; }
    const char* author() const { return author_; }

private:
    enum class Mode : uint8_t { Init, Idle, Play };

    uint32_t lines() const { return ntsc_ ? 263u : 312u; }
    // Номер чипа по адресу, не меньше chips_ - чипа нет.
    uint32_t sid_at(uint16_t addr) const;
    static uint8_t read(void* self, uint16_t addr);
    static void write(void* self, uint16_t addr, uint8_t v);
    uint8_t vic_read(uint8_t reg);
    void vic_write(uint8_t reg, uint8_t v);
    void sid_write(uint32_t chip, uint8_t reg, uint8_t v);
    uint8_t sid_read(uint32_t chip, uint8_t reg);
    void voice3_to(int32_t now);
    uint32_t envelope_frames(uint8_t rate, uint32_t scale) const;
    void gate_changed(uint32_t chip, uint32_t voice, bool on);
    bool sounds(uint32_t chip, uint32_t voice);
    void run_to(int32_t end);
    void end_frame();
    void listen();
    void bank();
    void stubs();
    // Прерывания могли сместиться: команда кончится - пересчёт событий.
    void reschedule() { cpu_.stop_at(cpu_.t); }
    void raster_sync(int32_t now);
    void raster_compare(uint16_t line);
    int32_t raster_due() const;
    void next_badline(int32_t now);
    void returned();
    void enter_play();
    // Такт обращения текущей команды: последний у неё.
    int32_t at() const { return static_cast<int32_t>(cpu_.t) - 1; }

    cpu::M6502 cpu_;
    Cia cia_[2];
    const CmdSink* sink_ = nullptr;
    const uint8_t* prog_ = nullptr;
    uint8_t* mem_        = nullptr;
    uint32_t prog_bytes_ = 0;
    uint64_t base_       = 0; // тактов до начала кадра
    uint64_t s0_         = 0; // отсчёт журнала начала кадра или его части
    uint32_t lim_        = 0; // и отсчётов в ней
    uint32_t part_       = 0;
    uint32_t frame_      = 0; // тактов в кадре
    uint32_t line_       = 63;
    uint32_t song_       = 0;
    uint32_t songs_      = 1;
    uint32_t chips_      = 1;
    uint32_t speed_      = 0;
    uint16_t load_       = 0;
    uint16_t init_       = 0;
    uint16_t play_       = 0;
    uint16_t extra_[2]   = {}; // адреса второго и третьего SID
    uint8_t old_         = 0;
    bool ntsc_           = false;
    bool rsid_           = false;
    Mode mode_           = Mode::Init;
    uint8_t saved_port_  = 0; // порт 0001 и стек до вызова PLAY
    uint8_t saved_s_     = 0;
    // VIC: сравнение строки, запросы и ближайшие события.
    uint16_t compare_   = 0;
    uint8_t vic_[0x2f]  = {}; // записанное в регистры
    uint8_t d011_       = 0x1b;
    uint8_t vic_flags_  = 0;
    uint8_t vic_mask_   = 0;
    int32_t raster_at_  = Cia::kNever; // следующее совпадение строки
    int32_t raised_     = 0;           // такт, с которого запрос VIC активен
    int32_t badline_at_ = Cia::kNever;
    bool nmi_           = false; // запрос CIA 2 уже принят
    bool nmi_edge_      = false; // фронт NMI ждёт конца команды
    // Третий голос первого SID для чтения OSC3 и ENV3: фазы трёх голосов.
    chips::SidOsc osc_[3];
    chips::SidEnvelope env3_;
    int32_t voice3_at_           = 0;
    uint8_t bus_                 = 0; // последнее значение на шине SID
    uint8_t regs_[kMaxChips][32] = {};
    // Конец мелодии: кадр, в котором голос дозвучит, записей и смен громкости за кадр.
    uint32_t ends_[kMaxChips][3] = {};
    uint32_t frames_             = 0;
    uint32_t heard_to_           = 0;
    uint32_t writes_             = 0;
    uint32_t steps_              = 0;
    char name_[kTextBytes]       = {};
    char author_[kTextBytes]     = {};
};

} // namespace soundsinth::chiptune
