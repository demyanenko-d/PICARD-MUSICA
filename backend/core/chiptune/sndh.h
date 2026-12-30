// SPDX-License-Identifier: MIT
#pragma once

// SNDH: код 68000 Atari ST, входы +0 INIT (D0 - подпесня с 1), +4 EXIT,
// +8 PLAY; теги от смещения 12 ("SNDH") до "HDNS".
// Машина - Atari STe, частоты и порядок вызовов как у psgplay (эталон
// сверки): YM2149, MFP 68901, VBL, звук DMA 8 бит, громкость LMC1992 по
// Microwire. PLAY - из прерывания таймера тега (TA-TD) или VBL; вызовы TOS -
// только те, что зовут драйверы музыки. Файлы, сжатые ICE, распаковывает
// загрузчик (chiptune_track.cpp).

#include <cstdint>

#include "util/service.h"
#include "core/chiptune/cmd_sink.h"
#include "core/cpu/m68k.h"

namespace soundsinth::chiptune {

class Sndh {
public:
    static constexpr uint32_t kCpuHz       = 8021247;
    static constexpr uint32_t kYmHz        = 2002653;
    static constexpr uint32_t kLoad        = 0x40000; // адрес загрузки файла, как у psgplay
    static constexpr uint32_t kDefaultSecs = 180;
    static constexpr uint32_t kTextBytes   = 72;
    static constexpr uint32_t kMaxSongs    = 32;       // песен с длительностью в TIME и FRMS
    static constexpr uint32_t kRamMax      = 0x400000; // 4 МБ, как у psgplay: So_Watt_Loader берёт сэмплы с 2.3 МБ

    static bool sniff(const uint8_t* d, uint32_t size);
    // Наименьшее ОЗУ машины под файл этой длины (от 1 МБ, не больше kRamMax);
    // 0 - файл не поместится. Плеер берёт kRamMax, если PSRAM хватает.
    static uint32_t ram_need(uint32_t size);
    // ram - ram_need(size) байт. sub < 1 - подпесня по умолчанию. false - не
    // SNDH, упакован или INIT не вернулся. service - между кусками заливки
    // ОЗУ: 1 МБ PSRAM пишется 75 мс.
    bool open(const uint8_t* d, uint32_t size, uint8_t* ram, uint32_t ram_bytes, int32_t sub = 0, util::ServiceFn service = nullptr, void* user = nullptr);
    // Кусок игры длиной в период PLAY (сам PLAY зовёт прерывание): записи
    // YM в sink; начальное состояние - в первом куске.
    void frame(const CmdSink& sink);
    uint32_t period_samples() const;

    uint32_t rate() const { return rate_; }
    uint32_t periods() const { return periods_; }
    uint32_t sub() const { return sub_; }
    uint32_t subs() const { return subs_; }
    uint32_t period_cycles() const { return period_; }
    const char* title() const { return title_; }
    const char* composer() const { return composer_; }
    const char* year() const { return year_; }
    // Замер: тактов 68000 с открытия (без простоя), обращений к DMA STE.
    uint64_t busy_cycles() const { return cpu_.executed; }
    uint32_t dma_touches() const { return dma_touch_; }
    bool dead() const { return cpu_.dead; }
    uint32_t pc() const { return cpu_.pc; }

private:
    struct Timer {
        uint8_t ctrl     = 0;
        uint8_t data     = 0;   // перезагрузка
        uint32_t count   = 256; // счёт на остановке
        uint64_t next    = 0;   // срабатывание: такт 68000 * kMfpHz
        uint64_t step    = 0;   // единиц на отсчёт счётчика; 0 - стоит
        uint32_t channel = 0;   // канал MFP: A 13, B 8, C 5, D 4

        // Перезагрузка счётчика: 0 в регистре данных - 256.
        uint32_t reload() const { return data != 0 ? data : 256u; }
    };

    static uint8_t read8(void* self, uint32_t addr);
    static void write8(void* self, uint32_t addr, uint8_t v);
    static void write16(void* self, uint32_t addr, uint16_t v);
    void ym_write(uint32_t addr, uint8_t v);
    static uint32_t ack(void* self, uint32_t level);
    static void tos(void* self, uint32_t pc);
    void header(const uint8_t* d, uint32_t size);
    uint64_t units() const { return (base_ + cpu_.t) * static_cast<uint64_t>(kMfpHz); }
    void timer_ctrl(Timer& tm, uint8_t ctrl);
    void timer_fire(Timer& tm);
    void set_ier(uint16_t ier);
    void timers_due();
    uint8_t timer_count(const Timer& tm) const;
    void update_irq();
    uint32_t next_event() const;
    void events();
    void run_to(uint32_t until);
    bool call(uint32_t addr, uint32_t budget, util::ServiceFn service, void* user);
    void play_timer(uint32_t which, uint32_t hz);
    void emit(uint8_t reg, uint8_t v);
    void boot_tos(uint32_t ram_bytes, uint32_t size);
    bool run_init(util::ServiceFn service, void* user);
    void setup_play();
    uint32_t gemdos(uint16_t fn, uint32_t args);
    uint32_t bios(uint16_t fn, uint32_t args);
    bool xbios(uint16_t fn, uint32_t args, uint16_t saved, uint32_t& d0);
    void ret_trap(uint32_t d0);
    void rte();
    void play_gate();
    void eoi(uint32_t i);
    void dosound_tick();
    void ds_write(uint8_t reg, uint8_t v);
    // DMA: догнать отсчёты до текущего такта; регистр; старт и остановка
    // кадра; сигнал кадра в MFP; такт, раньше которого кадр не кончится.
    static void dma_watch(void* self);
    void dma_run();
    void dma_tick();
    uint8_t dma_read(uint32_t reg);
    void dma_write(uint32_t reg, uint8_t v);
    void dma_start();
    void dma_stop();
    void dma_active(bool on);
    uint64_t dma_deadline() const;
    void log_ste(uint8_t kind, int8_t l, int8_t r, uint8_t psg, uint64_t when);
    void log_dma_sample(int8_t l, int8_t r, uint64_t when);
    void log_lmc(int8_t l, int8_t r, uint64_t when);
    void microwire();
    void microwire_logged();

    static constexpr uint32_t kMfpHz = 2457600;

    cpu::M68k cpu_;
    const CmdSink* sink_        = nullptr;
    uint8_t* ram_               = nullptr;
    uint64_t base_              = 0;      // тактов до начала периода
    uint32_t period_            = 160256; // тактов в куске (период PLAY)
    uint32_t rate_              = 50;
    uint32_t periods_           = 0;
    uint32_t sub_               = 1;
    uint32_t subs_              = 1;
    uint32_t def_sub_           = 1;
    uint32_t time_s_[kMaxSongs] = {};
    uint32_t frames_[kMaxSongs] = {};
    Timer timer_[4];
    // как у MFP после сброса
    uint16_t ier_ = 0;
    uint16_t ipr_ = 0;
    uint16_t isr_ = 0;
    uint16_t imr_ = 0;
    uint8_t vr_   = 0x40;
    uint8_t gpip_ = 0xff;
    // PLAY: таймер тега (0 A .. 3 D, 4 - VBL) и делитель частоты прерываний.
    uint32_t play_on_  = 4;
    uint32_t play_div_ = 1;
    uint32_t play_cnt_ = 0;
    // в тактах от начала
    uint64_t vbl_next_  = 0;
    uint64_t hz_next_   = 0;
    bool vbl_pending_   = false;
    uint32_t heap_      = 0; // Malloc: следующий свободный адрес
    uint8_t sel_        = 0;
    uint8_t ym_[16]     = {};
    bool primed_        = false;
    uint32_t dma_touch_ = 0;
    // DMA: регистры по номеру (0xFF8901 + 2 * номер): действующие и записанные
    // машиной (действуют со старта или повтора кадра).
    uint8_t dma_regs_[17] = {};
    uint8_t dma_hold_[17] = {};
    uint32_t dma_base_    = 0;
    uint32_t dma_counter_ = 0;
    uint32_t dma_end_     = 0;
    uint64_t dma_next_    = 0; // следующий отсчёт: такт от начала, Q16
    uint32_t dma_f0_      = 0; // доля отсчёта выхода в начале периода, 1/32
    uint32_t dma_lim_     = 0; // отсчётов выхода в периоде
    uint64_t s0_          = 0; // отсчёт выхода начала периода
    int8_t dma_fifo_[8]   = {};
    uint8_t dma_fifo_at_  = 0;
    uint8_t dma_fifo_n_   = 0;
    // выход и записанное в журнал
    int8_t dma_out_[2]     = {};
    int8_t dma_logged_[2]  = {};
    bool dma_on_           = false; // кадр играет (TAI, GPIP7)
    uint8_t aer_           = 0;
    uint8_t ddr_           = 0;
    uint8_t lmc_[6]        = {1, 6, 6, 40, 20, 20}; // LMC1992: смеситель (YM слышен), тембр, громкости 0 дБ
    uint8_t lmc_logged_[3] = {0, 0, 1};             // в журнале: ослабление слева и справа (дБ), YM в смеси
    // Microwire STE (громкость LMC1992): данные 0xFF8922, маска 0xFF8924.
    uint16_t mw_data_ = 0;
    uint16_t mw_mask_ = 0;
    int64_t mw_now() const;
    uint32_t mw_shift() const;
    // Dosound: адрес сценария (0 - стоит), ожидание в тиках, рабочий байт.
    uint32_t ds_ptr_   = 0;
    uint32_t ds_wait_  = 0;
    uint32_t hz_ticks_ = 0;
    uint8_t ds_temp_   = 0;
    // Такт Microwire (1 МГц) начала передачи: 16 мкс маска и данные
    // читаются повёрнутыми, записи не принимаются (как у psgplay).
    int64_t mw_at_             = -100;
    char title_[kTextBytes]    = {};
    char composer_[kTextBytes] = {};
    char year_[kTextBytes]     = {};
};

} // namespace soundsinth::chiptune
