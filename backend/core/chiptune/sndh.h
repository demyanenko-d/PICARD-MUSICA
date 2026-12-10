// SPDX-License-Identifier: MIT
#pragma once

// SNDH: код 68000 Atari ST, входы +0 INIT (D0 - подпесня с 1), +4 EXIT,
// +8 PLAY; теги от смещения 12 ("SNDH") до "HDNS".
// Машина - Atari STe, частоты и порядок вызовов как у psgplay (эталон
// сверки): YM2149, MFP 68901, VBL, звук DMA 8 бит, громкость LMC1992 по
// Microwire. PLAY - из прерывания таймера тега (TA-TD) или VBL; вызовы TOS -
// только те, что зовут драйверы музыки. Файлы, упакованные ICE, не поддержаны.

#include <cstdint>

#include "core/cpu/m68k.h"

namespace soundsinth::chiptune {

struct SndhSink {
    void* self;
    void (*write)(void* self, uint32_t sample, const uint8_t* bytes, uint32_t n);
};

class Sndh {
public:
    static constexpr uint32_t kCpuHz       = 8021247;
    static constexpr uint32_t kYmHz        = 2002653;
    static constexpr uint32_t kLoad        = 0x40000; // адрес загрузки файла, как у psgplay
    static constexpr uint32_t kDefaultSecs = 180;
    static constexpr uint32_t kTextBytes   = 72;

    static bool sniff(const uint8_t* d, uint32_t size);
    // Байт ОЗУ машины под файл этой длины (от 1 МБ, не больше 4 МБ); 0 -
    // файл не поместится.
    static uint32_t ram_need(uint32_t size);
    // ram - ram_need(size) байт. sub < 1 - подпесня по умолчанию. false - не
    // SNDH, упакован или INIT не вернулся.
    bool open(const uint8_t* d, uint32_t size, uint8_t* ram, uint32_t ram_bytes, int32_t sub = 0);
    // Кусок игры длиной в период PLAY (сам PLAY зовёт прерывание): записи
    // YM в sink; начальное состояние - в первом куске.
    void frame(const SndhSink& sink);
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
    bool call(uint32_t addr, uint32_t budget);
    void play_timer(uint32_t which, uint32_t hz);
    void emit(uint8_t reg, uint8_t v);
    void ret_trap(uint32_t d0);
    void rte();
    void play_gate();
    void dosound_tick();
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
    void dma_emit(uint8_t flags, int8_t l, int8_t r, uint64_t when);
    void microwire();
    void microwire_said();

    static constexpr uint32_t kMfpHz = 2457600;

    cpu::M68k cpu_;
    const SndhSink* sink_ = nullptr;
    uint8_t* ram_         = nullptr;
    uint64_t base_        = 0;      // тактов до начала периода
    uint32_t period_      = 160256; // тактов в куске (период PLAY)
    uint32_t rate_        = 50;
    uint32_t periods_     = 0;
    uint32_t sub_ = 1, subs_ = 1, def_sub_ = 1;
    uint32_t time_s_[32] = {}, frames_[32] = {};
    Timer timer_[4];
    uint16_t ier_ = 0, ipr_ = 0, isr_ = 0, imr_ = 0; // как у MFP после сброса
    uint8_t vr_ = 0x40, gpip_ = 0xFF;
    // PLAY: таймер тега (0 A .. 3 D, 4 - VBL) и делитель частоты прерываний.
    uint32_t play_on_ = 4, play_div_ = 1, play_cnt_ = 0;
    uint64_t vbl_next_ = 0, hz_next_ = 0; // в тактах от начала
    bool vbl_pending_   = false;
    uint32_t heap_      = 0; // Malloc: следующий свободный адрес
    uint8_t sel_        = 0;
    uint8_t ym_[16]     = {};
    bool primed_        = false;
    uint32_t dma_touch_ = 0;
    // DMA: регистры по номеру (0xFF8901 + 2 * номер): действующие и записанные
    // машиной (действуют со старта или повтора кадра).
    uint8_t dma_regs_[17] = {}, dma_hold_[17] = {};
    uint32_t dma_base_ = 0, dma_counter_ = 0, dma_end_ = 0;
    uint64_t dma_next_   = 0; // следующий отсчёт: такт от начала, Q16
    uint32_t dma_f0_     = 0; // доля отсчёта выхода в начале периода, 1/32
    uint32_t dma_lim_    = 0; // отсчётов выхода в периоде
    int8_t dma_fifo_[8]  = {};
    uint8_t dma_fifo_at_ = 0, dma_fifo_n_ = 0;
    int8_t dma_out_[2] = {}, dma_said_[2] = {}; // выход и записанное в журнал
    bool dma_on_ = false;                       // кадр играет (TAI, GPIP7)
    uint8_t aer_ = 0, ddr_ = 0;
    uint8_t lmc_[6]      = {1, 6, 6, 40, 20, 20}; // LMC1992: смеситель (YM слышен), тембр, громкости 0 дБ
    uint8_t lmc_said_[3] = {0, 0, 1};             // в журнале: ослабление слева и справа (дБ), YM в смеси
    // Microwire STE (громкость LMC1992): данные 0xFF8922, маска 0xFF8924.
    uint16_t mw_data_ = 0, mw_mask_ = 0;
    int64_t mw_now() const;
    uint32_t mw_shift() const;
    // Dosound: адрес сценария (0 - стоит), ожидание в тиках, рабочий байт.
    uint32_t ds_ptr_ = 0, ds_wait_ = 0, hz_ticks_ = 0;
    uint8_t ds_temp_ = 0;
    // Такт Microwire (1 МГц) начала передачи: 16 мкс маска и данные
    // читаются повёрнутыми, записи не принимаются (как у psgplay).
    int64_t mw_at_          = -100;
    char title_[kTextBytes] = {}, composer_[kTextBytes] = {}, year_[kTextBytes] = {};
};

} // namespace soundsinth::chiptune
