// SPDX-License-Identifier: MIT
#pragma once

// NSF и NSFe: код 6502 игры NES, пишущий звук 2A03 и чипов картриджа.
// INIT с номером песни, затем PLAY с периодом из файла. Окна 8000-FFFF
// переключаются записью в 5FF8-5FFF: процессор читает банк 4 КБ прямо из
// файла. Плеер читает отсчёты DMC из памяти машины: их банки копируются в неё,
// когда канал запущен. Смен банка бывает до сотни за кадр (Castlevania III), а
// копия 4 КБ в PSRAM занимает 0.5 мс.

#include <cstdint>

#include "core/chiptune/cmd_sink.h"
#include "core/chips/nes_cart.h"
#include "core/cpu/m6502.h"

namespace soundsinth::chiptune {

class Nsf {
public:
    static constexpr uint32_t kMemBytes    = 65536;
    static constexpr uint32_t kDefaultSecs = 180; // без длины в NSFe
    static constexpr uint32_t kTextBytes   = 72;
    // Чипы картриджа: разряды байта 0x7B заголовка.
    static constexpr uint8_t kVrc6 = 0x01, kVrc7 = 0x02, kFds = 0x04, kMmc5 = 0x08, kN163 = 0x10, k5b = 0x20;
    static constexpr uint8_t kCart = kVrc6 | kMmc5 | kN163; // одним чипом chips::NesCart

    static bool sniff(const uint8_t* d, uint32_t size);
    // Разбор заголовка; song < 0 - песня по умолчанию. false - файл повреждён.
    bool open(const uint8_t* d, uint32_t size, int32_t song = -1);
    // Память машины (kMemBytes) к первому кадру; файл из open читается и
    // дальше - банки.
    void start(uint8_t* mem);
    // Период PLAY: записи в чипы - в sink. INIT исполняется в первых периодах.
    void frame(const CmdSink& sink);
    uint32_t period_samples() const { return chiptune::period_samples(base_, period_, clock()); }

    uint8_t chips() const { return ext_; }
    // Громкость N163 против прямоугольника 2A03, 1/16: кусок mixe.
    uint8_t n163_level() const { return n163_level_; }
    uint32_t clock() const { return pal_ ? 1662607u : 1789773u; }
    uint32_t period_cycles() const { return period_; }
    uint32_t rate() const { return (clock() + period_ / 2u) / period_; }
    uint32_t periods() const { return periods_; }
    uint32_t song() const { return song_; }
    uint32_t songs() const { return songs_; }
    // Название песни (NSFe), без него - игры.
    const char* title() const { return label_[0] != '\0' ? label_ : name_; }
    const char* author() const { return author_; }

private:
    static uint8_t read(void* self, uint16_t addr);
    static void write(void* self, uint16_t addr, uint8_t v);
    bool header(const uint8_t* d, uint32_t size);
    bool chunks(const uint8_t* d, uint32_t size);
    void map(uint32_t slot, uint32_t bank);
    void copy_bank(uint32_t slot);
    void copy_dmc();
    void apu(uint32_t reg, uint8_t v);
    void cart(uint8_t reg, uint8_t v);
    void mmc5(uint16_t addr, uint8_t v);
    uint8_t status() const;
    uint8_t mmc5_read(uint16_t addr) const;
    // Обращение к ОЗУ N163 прошло: следующий адрес, если шаг включён.
    void n163_next() {
        if (n163_port_ >= 0x80 && n163_port_ != 0xff) ++n163_port_;
    }
    void put(uint8_t cmd, uint8_t reg, uint8_t v);
    void enter_play();
    void leave_play();
    uint64_t now() const { return base_ + cpu_.t; }

    // Регистры процессора, прерванного PLAY посреди INIT.
    struct Saved {
        uint16_t pc;
        uint8_t a, x, y, s, p;
    };

    cpu::M6502 cpu_;
    const CmdSink* sink_                 = nullptr;
    const uint8_t* prog_                 = nullptr; // программа в файле
    uint8_t* mem_                        = nullptr;
    uint64_t base_                       = 0; // тактов до начала периода
    uint64_t s0_                         = 0; // отсчёт журнала начала периода
    uint32_t lim_                        = 0; // отсчётов журнала в периоде
    uint32_t prog_bytes_                 = 0;
    uint32_t period_                     = 0; // тактов между PLAY
    uint32_t periods_                    = 0;
    uint32_t wait_                       = 0; // периодов, пока INIT не вернулся
    uint32_t song_                       = 0;
    uint32_t songs_                      = 1;
    uint32_t start_                      = 0;
    uint32_t time_ms_                    = 0;
    uint32_t ntsc_us_                    = 0;
    uint32_t pal_us_                     = 0;
    uint16_t load_                       = 0;
    uint16_t init_                       = 0;
    uint16_t play_                       = 0;
    uint8_t banks_[8]                    = {};
    uint8_t ext_                         = 0;
    uint8_t latch_                       = 0; // выбранный регистр VRC7 или 5B
    bool banked_                         = false;
    bool pal_                            = false;
    bool begun_                          = false; // INIT начат
    bool inited_                         = false; // и вернулся
    bool late_                           = false; // PLAY пропустил свой период
    bool nested_                         = false; // PLAY поверх невернувшегося INIT
    Saved saved_                         = {};
    uint16_t mapped_[10]                 = {}; // банк в окне 6000 + 4 КБ * n, с 1; 0 - нет
    uint16_t copied_[10]                 = {}; // банк, лежащий в памяти машины на месте окна
    uint8_t regs_[0x18]                  = {}; // 4000-4017
    uint64_t length_[4]                  = {}; // такт конца счётчика длины канала
    uint64_t dmc_                        = 0;  // и образца DMC
    uint64_t mmc5_length_[2]             = {};
    uint8_t cart_[chips::NesCart::kRegs] = {}; // регистры чипов картриджа, ОЗУ N163 - первым
    uint8_t n163_port_                   = 0;  // адрес ОЗУ N163, разряд 7 - с шагом
    uint8_t n163_level_                  = 90; // 15 дБ: у игр от 11 до 19
    char name_[kTextBytes]               = {};
    char author_[kTextBytes]             = {};
    char label_[kTextBytes]              = {};
};

} // namespace soundsinth::chiptune
