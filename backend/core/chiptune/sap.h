// SPDX-License-Identifier: MIT
#pragma once

// SAP (Slight Atari Player): код 6502 Atari XL/XE с адресами INIT и
// PLAYER, звук - POKEY (два при STEREO). Текстовый заголовок до байтов
// FF FF, за ним блоки DOS: FF FF (не у каждого), начало, конец, данные.
//
// Машина - как у ASAP: 6502 1773447 Гц PAL (1789772 NTSC), строка 114
// тактов, кадр 312 строк (262 NTSC); PLAYER - каждые FASTPLAY строк.
// Типы: B - INIT с A = номер песни, PLAYER - подпрограмма; C - CMC: INIT
// по PLAYER+3 (A = 0x70, X/Y - адрес MUSIC), затем PLAYER+3 с A = 0 и X =
// песня, PLAYER+6 - каждый период. D и S - программа со своим циклом: INIT
// с A = песня не возвращается; у D PLAYER входит каждый период как
// прерывание, у S вместо него $45 -= 1 (при нуле $B07B += 1).
//
// Регистры: POKEY 0xD200-0xD20F (второй - 0xD210-0xD21F, без STEREO -
// зеркало первого), RANDOM 0xD20A, VCOUNT 0xD40B, WSYNC 0xD40A, PAL 0xD014.

#include <cstdint>

#include "util/service.h"

#include "core/chiptune/cmd_sink.h"
#include "core/cpu/m6502.h"

namespace soundsinth::chiptune {

class Sap {
public:
    static constexpr uint32_t kMemBytes    = 65536;
    static constexpr uint32_t kLineCycles  = 114;
    static constexpr uint32_t kDefaultSecs = 180; // без TIME
    static constexpr uint32_t kTextBytes   = 72;
    static constexpr uint32_t kMaxSongs    = 32;

    static bool sniff(const uint8_t* d, uint32_t size);
    // mem - kMemBytes байт; song < 0 - DEFSONG. false - не SAP, тип не
    // поддержан или INIT не вернулся.
    bool open(const uint8_t* d, uint32_t size, uint8_t* mem, int32_t song = -1, util::ServiceFn service = nullptr, void* user = nullptr);
    // Период PLAYER: записи POKEY в sink; начальное состояние регистров -
    // в первом периоде.
    void frame(const CmdSink& sink);
    // Отсчётов 44100 Гц в следующем периоде (дробь копится).
    uint32_t period_samples() const;

    bool stereo() const { return stereo_; }
    bool ntsc() const { return ntsc_; }
    char type() const { return type_; }
    uint32_t song() const { return song_; }
    uint32_t songs() const { return songs_; }
    uint32_t clock() const { return ntsc_ ? 1789772u : 1773447u; }
    uint32_t frame_lines() const { return ntsc_ ? 262u : 312u; }
    // Периодов PLAYER в песне (TIME или kDefaultSecs) и в секунде.
    uint32_t periods() const { return periods_; }
    uint32_t rate() const { return clock() / period_ != 0 ? clock() / period_ : 1u; }
    uint32_t period_cycles() const { return period_; }
    bool looped() const { return loop_; }
    const char* name() const { return name_; }
    const char* author() const { return author_; }
    const char* date() const { return date_; }

private:
    static uint8_t read(void* self, uint16_t addr);
    static void write(void* self, uint16_t addr, uint8_t v);
    bool header(const uint8_t* d, uint32_t size, uint32_t& body);
    bool load(const uint8_t* d, uint32_t size, uint32_t at);
    bool call(uint16_t addr, uint8_t a, uint8_t x, uint8_t y, uint32_t budget, util::ServiceFn service, void* user);
    void run_to(uint32_t until);
    void enter_player();
    void leave_player();
    void push(uint8_t v) { mem_[0x100u | cpu_.s--] = v; }
    uint8_t pull() { return mem_[0x100u | ++cpu_.s]; }
    bool program() const { return type_ == 'D' || type_ == 'S'; }
    // Таймеры POKEY 1, 2 и 4 первого чипа: тики каналов и разовые запросы IRQ,
    // как у ASAP (pokey.fu: TickCycle, TimerCycle, Irqst).
    void sync_ticks();
    void set_periods();
    void set_mutes();
    void irqen(uint8_t v);
    void fire_timers();
    uint64_t next_fire() const;
    void emit(uint32_t chip, uint8_t reg, uint8_t v);
    uint64_t now() const { return base_ + cpu_.t; }

    cpu::M6502 cpu_;
    const CmdSink* sink_             = nullptr;
    uint8_t* mem_                    = nullptr;
    uint64_t base_                   = 0; // тактов машины до начала периода
    uint64_t periods_done_           = 0;
    uint32_t period_                 = 0; // тактов в периоде
    uint64_t s0_                     = 0; // отсчёт журнала начала периода
    uint32_t lim_                    = 0; // отсчётов журнала в периоде
    uint32_t fastplay_               = 0; // 0 - не задан
    uint32_t periods_                = 0;
    uint32_t song_                   = 0;
    uint32_t songs_                  = 1;
    uint32_t defsong_                = 0;
    uint32_t time_ms_[kMaxSongs]     = {};
    bool loop_flags_[kMaxSongs]      = {};
    uint16_t init_                   = 0;
    uint16_t music_                  = 0;
    uint16_t player_                 = 0;
    char type_                       = 'B';
    bool stereo_                     = false;
    bool ntsc_                       = false;
    bool loop_                       = false;
    bool have_init_                  = false;
    bool have_player_                = false;
    bool have_music_                 = false;
    bool primed_                     = false; // начальные регистры отданы
    uint32_t random_                 = 0x1ffff;
    static constexpr uint64_t kNever = ~uint64_t{0};
    uint64_t tick_[4]                = {kNever, kNever, kNever, kNever}; // ближайший тик канала
    uint64_t fire_[4]                = {kNever, kNever, kNever, kNever}; // запрос IRQ таймера
    uint32_t tick_period_[4]         = {28, 28, 28, 28};
    uint8_t irqst_                   = 0xff;  // 0 в разряде - запрос
    bool skctl_set_                  = false; // до записи SKCTL - 3, как после ОС
    // NMIST ANTIC, как у ASAP: состояние и число обработанных начал кадра.
    enum class Nmi : uint8_t { Reset, OnVBlank, WasVBlank };
    Nmi nmist_            = Nmi::OnVBlank;
    uint64_t nmist_frame_ = 0;
    uint8_t consol_       = 8; // последняя запись GTIA CONSOL
    void nmist_sync();
    uint32_t frame_cycle() const { return static_cast<uint32_t>(now() % (frame_lines() * kLineCycles)); }
    uint8_t regs_[2][16]     = {};
    char name_[kTextBytes]   = {};
    char author_[kTextBytes] = {};
    char date_[kTextBytes]   = {};
};

} // namespace soundsinth::chiptune
