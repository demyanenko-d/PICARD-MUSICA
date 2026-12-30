// SPDX-License-Identifier: MIT
#include "core/chiptune/sap.h"

#include <cstring>
#include <new>

#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint16_t kStop = 0xd2ff; // адрес возврата вызовов: в нём процессор стоит
using namespace vgm::fmt;
constexpr uint32_t kInitSecs      = 2;         // INIT дольше - файл не играется
constexpr uint32_t kServiceCycles = 32768;     // тактов INIT между обслуживаниями шины
constexpr uint32_t kMaxFastplay   = 4u * 312u; // строк между вызовами PLAYER; больше - испорченный тег
// POKEY: страница 0xD2xx, регистры по младшим 4 разрядам; разряд 4 - второй
// POKEY стерео. Звук - AUDF/AUDC 0-7, AUDCTL 8, STIMER 9, SKCTL 15; чтение -
// RANDOM 10.
constexpr uint16_t kPokeyPage   = 0xd200;
constexpr uint32_t kPokeySound  = 9; // регистры 0..8 - AUDF, AUDC, AUDCTL
constexpr uint32_t kPokeyStimer = 9;
constexpr uint32_t kPokeyRandom = 10;
constexpr uint32_t kPokeySkctl  = 15;
constexpr uint32_t kPokeyIrq    = 14; // запись IRQEN, чтение IRQST
constexpr uint32_t kPokeyAudctl = 8;
// Таймеры: каналы 1, 2 и 4, разряды IRQ 1, 2 и 4.
constexpr uint32_t kTimerCh[3] = {0, 1, 3};
// ANTIC: VCOUNT и WSYNC; GTIA: PAL.
constexpr uint16_t kVcount = 0xd40b;
constexpr uint16_t kWsync  = 0xd40a;
// Граница строки, как у ASAP (HandleEvent): ANTIC берёт 9 тактов регенерации,
// если процессор не отпущен с WSYNC (отпуск - такт 106 строки).
constexpr uint32_t kAnticSteal = 9;
constexpr uint32_t kWsyncSlack = 50;
constexpr uint32_t kWsyncEnd   = 106;
constexpr uint16_t kPal        = 0xd014;
constexpr uint16_t kConsol     = 0xd01f; // GTIA: клавиши (чтение), динамик (разряд 3)
constexpr uint16_t kNmist      = 0xd40f; // ANTIC: NMIST (чтение), NMIRES (запись)
// Такт кадра, с которого NMIST показывает VBLANK (ASAP).
constexpr uint32_t kVblankCycle = 28291;
constexpr uint8_t kPalNtsc      = 0x0f;
constexpr uint8_t kPalPal       = 0x01;
// Проигрыватель CMC (тип C): INIT с A = 0x70 - адрес музыки, с A = 0 -
// песня; PLAY - с player + 6.
constexpr uint32_t kCmcInit    = 3;
constexpr uint32_t kCmcPlay    = 6;
constexpr uint8_t kCmcSetMusic = 0x70;
// Тип D: заглушка ASAP вокруг PLAYER - PHP PHA TXA PHA TYA PHA JSR (22 такта)
// и PLA TAY PLA TAX PLA RTI (22 такта). Тип S: FASTPLAY по умолчанию 78.
constexpr uint32_t kStubEnter    = 22;
constexpr uint32_t kStubLeave    = 22;
constexpr uint32_t kSFastplay    = 78;
constexpr uint16_t kSCounter     = 0x45;
constexpr uint16_t kSCounterHigh = 0xb07b;

bool tag(const char* line, uint32_t len, const char* name, const char** value) {
    const uint32_t n = static_cast<uint32_t>(std::strlen(name));
    if (len < n || std::memcmp(line, name, n) != 0 || (len > n && line[n] != ' ')) return false;
    *value = line + n + (len > n ? 1u : 0u);
    return true;
}

uint32_t hex(const char* s, const char* end) {
    uint32_t v = 0;
    for (; s < end; ++s) {
        const char c = *s;
        if (c >= '0' && c <= '9') {
            v = v << 4 | static_cast<uint32_t>(c - '0');
        } else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f') {
            v = v << 4 | static_cast<uint32_t>((c | 0x20) - 'a' + 10);
        } else {
            break;
        }
    }
    return v;
}

uint32_t dec(const char*& s, const char* end) {
    uint32_t v = 0;
    for (; s < end && *s >= '0' && *s <= '9'; ++s) {
        v = v * 10u + static_cast<uint32_t>(*s - '0');
    }
    return v;
}

// Текст в кавычках, не длиннее cap - 1.
void quoted(const char* s, const char* end, char* out, uint32_t cap) {
    if (s < end && *s == '"') ++s;
    uint32_t n = 0;
    while (s < end && *s != '"' && n + 1u < cap) {
        out[n++] = *s++;
    }
    out[n] = '\0';
}

// "mm:ss.xxx" -> мс; 0 - не разобрано.
uint32_t time_ms(const char* s, const char* end) {
    const uint32_t m = dec(s, end);
    if (s >= end || *s != ':') return 0;
    ++s;
    uint32_t ms = (m * 60u + dec(s, end)) * 1000u;
    if (s < end && *s == '.') {
        ++s;
        uint32_t scale = 100;
        for (; s < end && *s >= '0' && *s <= '9' && scale != 0; ++s, scale /= 10u) {
            ms += static_cast<uint32_t>(*s - '0') * scale;
        }
    }
    return ms;
}

} // namespace

bool Sap::sniff(const uint8_t* d, uint32_t size) {
    return size >= 6 && std::memcmp(d, "SAP", 3) == 0 && (d[3] == '\r' || d[3] == '\n');
}

bool Sap::header(const uint8_t* d, uint32_t size, uint32_t& body) {
    uint32_t at = 0, times = 0;
    while (at + 1u < size) {
        if (d[at] == 0xff && d[at + 1u] == 0xff) {
            body = at;
            return true;
        }
        uint32_t end = at;
        while (end < size && d[end] != '\n') {
            ++end;
        }
        uint32_t len = end - at;
        if (len != 0 && d[at + len - 1u] == '\r') --len;
        const char* line     = reinterpret_cast<const char*>(d + at);
        const char* line_end = line + len;
        const char* v        = nullptr;
        if (tag(line, len, "AUTHOR", &v)) {
            quoted(v, line_end, author_, kTextBytes);
        } else if (tag(line, len, "NAME", &v)) {
            quoted(v, line_end, name_, kTextBytes);
        } else if (tag(line, len, "DATE", &v)) {
            quoted(v, line_end, date_, kTextBytes);
        } else if (tag(line, len, "SONGS", &v)) {
            songs_ = dec(v, line_end);
        } else if (tag(line, len, "DEFSONG", &v)) {
            defsong_ = dec(v, line_end);
        } else if (tag(line, len, "STEREO", &v)) {
            stereo_ = true;
        } else if (tag(line, len, "NTSC", &v)) {
            ntsc_ = true;
        } else if (tag(line, len, "TYPE", &v)) {
            type_ = v < line_end ? *v : '?';
        } else if (tag(line, len, "FASTPLAY", &v)) {
            fastplay_ = dec(v, line_end);
        } else if (tag(line, len, "INIT", &v)) {
            init_      = static_cast<uint16_t>(hex(v, line_end));
            have_init_ = true;
        } else if (tag(line, len, "MUSIC", &v)) {
            music_      = static_cast<uint16_t>(hex(v, line_end));
            have_music_ = true;
        } else if (tag(line, len, "PLAYER", &v)) {
            player_      = static_cast<uint16_t>(hex(v, line_end));
            have_player_ = true;
        } else if (tag(line, len, "TIME", &v)) {
            if (times < kMaxSongs) {
                time_ms_[times]    = time_ms(v, line_end);
                loop_flags_[times] = len >= 5 && std::memcmp(line_end - 4, "LOOP", 4) == 0;
                ++times;
            }
        }
        at = end + 1u;
    }
    return false;
}

// Блоки DOS: FF FF у первого обязательно, у остальных - нет.
bool Sap::load(const uint8_t* d, uint32_t size, uint32_t at) {
    bool any = false;
    while (at + 4u <= size) {
        if (d[at] == 0xff && d[at + 1u] == 0xff) {
            at += 2;
            if (at + 4u > size) break;
        }
        const uint32_t from = d[at] | d[at + 1u] << 8, to = d[at + 2u] | d[at + 3u] << 8;
        at += 4;
        if (to < from) return false;
        const uint32_t n = to - from + 1u;
        if (n > size - at) return false;
        std::memcpy(mem_ + from, d + at, n);
        at  += n;
        any  = true;
    }
    return any;
}

bool Sap::call(uint16_t addr, uint8_t a, uint8_t x, uint8_t y, uint32_t budget, util::ServiceFn service, void* user) {
    cpu_.a = a;
    cpu_.x = x;
    cpu_.y = y;
    cpu_.call(addr);
    const uint32_t end = cpu_.t + budget;
    while (cpu_.t < end && cpu_.pc != kStop && !cpu_.jammed) {
        cpu_.run(end - cpu_.t > kServiceCycles ? cpu_.t + kServiceCycles : end);
        if (service != nullptr) service(user);
    }
    return cpu_.pc == kStop && !cpu_.jammed;
}

bool Sap::open(const uint8_t* d, uint32_t size, uint8_t* mem, int32_t song, util::ServiceFn service, void* user) {
    new (this) Sap();
    if (!sniff(d, size)) return false;
    mem_          = mem;
    uint32_t body = 0;
    std::memset(mem, 0, kMemBytes);
    if (!header(d, size, body) || !load(d, size, body)) return false;
    if (type_ != 'B' && type_ != 'C' && !program()) return false;
    if ((type_ == 'B' && (!have_player_ || !have_init_)) || (type_ == 'C' && (!have_player_ || !have_music_)) || (program() && !have_init_)) return false;
    if (songs_ == 0 || songs_ > kMaxSongs) songs_ = 1;
    song_ = song >= 0 ? static_cast<uint32_t>(song) : defsong_;
    if (song_ >= songs_) song_ = 0;
    if (fastplay_ == 0 || fastplay_ > kMaxFastplay) fastplay_ = type_ == 'S' ? kSFastplay : frame_lines();
    period_ = fastplay_ * kLineCycles;

    cpu_.set_mem(mem);
    cpu_.io_first = 0xd0;
    cpu_.io_pages = 5;
    cpu_.bus      = {this, &Sap::read, &Sap::write};
    cpu_.stop_pc  = kStop;
    cpu_.reset();
    const uint32_t budget = clock() * kInitSecs;
    const auto s          = static_cast<uint8_t>(song_);
    bool ok               = false;
    if (program()) {
        // Как ASAP: PC = INIT, A = песня, X = Y = 0, S = 0xFF; INIT идёт в
        // периодах, PLAYER типа D входит в него как прерывание.
        cpu_.pc         = init_;
        cpu_.a          = s;
        cpu_.x          = 0;
        cpu_.y          = 0;
        cpu_.s          = 0xff;
        cpu_.stop_idles = false;
        ok              = true;
    } else if (type_ == 'B') {
        ok = call(init_, s, s, s, budget, service, user);
    } else {
        ok = call(static_cast<uint16_t>(player_ + kCmcInit), kCmcSetMusic, static_cast<uint8_t>(music_), static_cast<uint8_t>(music_ >> 8), budget, service,
                  user) &&
             call(static_cast<uint16_t>(player_ + kCmcInit), 0x00, s, 0, budget, service, user);
    }
    if (!ok) return false;
    cpu_.t = 0;
    // Динамик GTIA выключен: CONSOL после сброса - 8.
    regs_[0][kPokeyRandom] = regs_[1][kPokeyRandom] = 8;
    // Каналы тикают с начала песни, как после MutePokeyChannels(0) у ASAP.
    for (uint64_t& t : tick_) {
        t = 0;
    }
    set_periods();
    set_mutes();
    loop_             = loop_flags_[song_];
    const uint64_t ms = time_ms_[song_] != 0 ? time_ms_[song_] : kDefaultSecs * 1000u;
    periods_          = static_cast<uint32_t>(ms * clock() / (1000u * static_cast<uint64_t>(period_)));
    return true;
}

uint32_t Sap::period_samples() const {
    return chiptune::period_samples(base_, period_, clock());
}

void Sap::frame(const CmdSink& sink) {
    sink_ = &sink;
    if (!primed_) {
        primed_ = true;
        for (uint32_t chip = 0; chip < (stereo_ ? 2u : 1u); ++chip) {
            for (uint32_t r = 0; r < kPokeySound; ++r) {
                const uint8_t b[3] = {kCmdPokey, static_cast<uint8_t>(r | chip << 7), regs_[chip][r]};
                sink.write(sink.self, 0, b, 3);
            }
            // SKCTL, записанный в INIT; не записанный (0) не отдаётся: POKEY
            // плеера не в сбросе, как после ОС Atari.
            if (regs_[chip][kPokeySkctl] != 0) {
                const uint8_t b[3] = {kCmdPokey, static_cast<uint8_t>(kPokeySkctl | chip << 7), regs_[chip][kPokeySkctl]};
                sink.write(sink.self, 0, b, 3);
            }
        }
    }
    s0_  = base_ * vgm::fmt::kLogRate / clock();
    lim_ = period_samples();
    for (uint32_t line = 0; line < period_; line += kLineCycles) {
        run_to(line);
        if (cpu_.t - line < kWsyncSlack) cpu_.t += kAnticSteal;
        if (line == 0) enter_player();
    }
    run_to(period_);
    base_  += period_;
    cpu_.t  = cpu_.t > period_ ? cpu_.t - period_ : 0u;
    ++periods_done_;
}

void Sap::run_to(uint32_t until) {
    while (cpu_.t < until) {
        const uint64_t f = next_fire();
        uint32_t stop    = until;
        if (f != kNever && f < base_ + until) stop = f > now() ? static_cast<uint32_t>(f - base_) : cpu_.t;
        if (stop > cpu_.t) cpu_.run(stop);
        fire_timers();
        if (program() && cpu_.pc == kStop) leave_player();
    }
}

// Ближайший тик каждого канала - не раньше now(); период мог смениться.
void Sap::sync_ticks() {
    const uint64_t at = now();
    for (uint32_t i = 0; i < 4; ++i) {
        if (tick_[i] == kNever || tick_[i] >= at) continue;
        const uint64_t p  = tick_period_[i];
        tick_[i]         += (at - tick_[i] + p - 1u) / p * p;
    }
}

// Периоды каналов в тактах по AUDF и AUDCTL (pokey.fu, Poke 0x08).
void Sap::set_periods() {
    const uint8_t* r   = regs_[0];
    const uint32_t ctl = r[kPokeyAudctl], div = (ctl & 1u) != 0 ? 114u : 28u;
    const uint32_t f0 = r[0], f1 = r[2], f2 = r[4], f3 = r[6];
    switch (ctl & 0x50u) {
        case 0x00:
            tick_period_[0] = div * (f0 + 1u);
            tick_period_[1] = div * (f1 + 1u);
            break;
        case 0x10:
            tick_period_[0] = div << 8;
            tick_period_[1] = div * (f0 + (f1 << 8) + 1u);
            break;
        case 0x40:
            tick_period_[0] = f0 + 4u;
            tick_period_[1] = div * (f1 + 1u);
            break;
        default:
            tick_period_[0] = 256;
            tick_period_[1] = f0 + (f1 << 8) + 7u;
            break;
    }
    switch (ctl & 0x28u) {
        case 0x00:
            tick_period_[2] = div * (f2 + 1u);
            tick_period_[3] = div * (f3 + 1u);
            break;
        case 0x08:
            tick_period_[2] = div << 8;
            tick_period_[3] = div * (f2 + (f3 << 8) + 1u);
            break;
        case 0x20:
            tick_period_[2] = f2 + 4u;
            tick_period_[3] = div * (f3 + 1u);
            break;
        default:
            tick_period_[2] = 256;
            tick_period_[3] = f2 + (f3 << 8) + 7u;
            break;
    }
}

// Канал в сбросе SKCTL (или ввод с последовательного порта) не тикает;
// снятие приглушения - тик сейчас (pokey.fu: InitMute, SetMute).
void Sap::set_mutes() {
    const uint8_t skctl = regs_[0][kPokeySkctl], ctl = regs_[0][kPokeyAudctl];
    const bool init    = skctl_set_ && (skctl & 3u) == 0;
    const bool serial  = skctl_set_ && (skctl & 0x10u) != 0;
    const bool mute[4] = {init && (ctl & 0x40u) == 0, init && (ctl & 0x50u) != 0x50u, (init && (ctl & 0x20u) == 0) || serial,
                          (init && (ctl & 0x28u) != 0x28u) || serial};
    for (uint32_t i = 0; i < 4; ++i) {
        if (mute[i]) {
            tick_[i] = kNever;
        } else if (tick_[i] == kNever) {
            tick_[i] = now();
        }
    }
}

// IRQEN: выключенные разряды снимают запрос; включённый без запроса ставит
// таймер на ближайший тик канала (pokey.fu, Poke 0x0E).
void Sap::irqen(uint8_t v) {
    sync_ticks();
    irqst_ = static_cast<uint8_t>(irqst_ | ~v);
    for (const uint32_t ch : kTimerCh) {
        const uint32_t bit = ch + 1u;
        if ((v & irqst_ & bit) == 0) {
            fire_[ch] = kNever;
        } else if (fire_[ch] == kNever) {
            fire_[ch] = tick_[ch];
        }
    }
    cpu_.irq_line = irqst_ != 0xff;
}

void Sap::fire_timers() {
    const uint64_t at = now();
    for (const uint32_t ch : kTimerCh) {
        if (fire_[ch] > at) continue;
        irqst_    = static_cast<uint8_t>(irqst_ & ~(ch + 1u));
        fire_[ch] = kNever;
    }
    cpu_.irq_line = irqst_ != 0xff;
}

// Начала кадров с прошлого обращения: Reset -> OnVBlank, иначе WasVBlank.
void Sap::nmist_sync() {
    const uint64_t starts = now() / (frame_lines() * kLineCycles) + 1u;
    if (starts == nmist_frame_) return;
    nmist_       = nmist_ == Nmi::Reset && starts - nmist_frame_ == 1u ? Nmi::OnVBlank : Nmi::WasVBlank;
    nmist_frame_ = starts;
}

uint64_t Sap::next_fire() const {
    uint64_t f = kNever;
    for (const uint32_t ch : kTimerCh) {
        f = fire_[ch] < f ? fire_[ch] : f;
    }
    return f;
}

// PLAYER - каждый период, вернулся прошлый вызов или нет (как у ASAP):
// проигрыватели под VBI ОС выходят через ПЗУ ОС, которого нет.
void Sap::enter_player() {
    if (type_ == 'S') {
        const auto n    = static_cast<uint8_t>(mem_[kSCounter] - 1u);
        mem_[kSCounter] = n;
        if (n == 0) ++mem_[kSCounterHigh];
        return;
    }
    if (type_ != 'D') {
        cpu_.call(type_ == 'C' ? static_cast<uint16_t>(player_ + kCmcPlay) : player_);
        return;
    }
    if (!have_player_) return;
    // Вход как в прерывание, без проверки флага I.
    push(static_cast<uint8_t>(cpu_.pc >> 8));
    push(static_cast<uint8_t>(cpu_.pc));
    push(static_cast<uint8_t>(cpu_.p | cpu::M6502::kB | cpu::M6502::kU));
    push(cpu_.a);
    push(cpu_.x);
    push(cpu_.y);
    cpu_.call(player_);
    cpu_.t += kStubEnter;
}

void Sap::leave_player() {
    cpu_.y   = pull();
    cpu_.x   = pull();
    cpu_.a   = pull();
    cpu_.p   = static_cast<uint8_t>((pull() & ~cpu::M6502::kB) | cpu::M6502::kU);
    cpu_.pc  = pull();
    cpu_.pc  = static_cast<uint16_t>(cpu_.pc | pull() << 8);
    cpu_.t  += kStubLeave;
}

void Sap::emit(uint32_t chip, uint8_t reg, uint8_t v) {
    // STIMER - всегда: запись перезапускает счётчики, значение не важно.
    if (regs_[chip][reg] == v && primed_ && reg != kPokeyStimer) return;
    regs_[chip][reg] = v;
    if (!primed_ || sink_ == nullptr) return;
    const uint8_t b[3] = {kCmdPokey, static_cast<uint8_t>(reg | chip << 7), v};
    sink_->write(sink_->self, sample_in_period(now(), clock(), s0_, lim_), b, 3);
}

uint8_t Sap::read(void* self, uint16_t addr) {
    auto* me = static_cast<Sap*>(self);
    if ((addr & 0xff00u) == kPokeyPage) {
        if ((addr & 0x0fu) == kPokeyRandom) {
            // RANDOM: старшие разряды poly17; здесь - перемешанный счёт тактов.
            me->random_ = me->random_ * 1103515245u + 12345u + static_cast<uint32_t>(me->now());
            return static_cast<uint8_t>(me->random_ >> 16);
        }
        if ((addr & 0x0fu) == kPokeyIrq) return me->irqst_;
        return 0xff; // SKSTAT: клавиш нет
    }
    if (addr == kVcount) {
        // Команда, кончившаяся ровно на границе кадра, видит строку за
        // последней (156 у PAL), как у ASAP: cycle / 228 до cycle == кадр.
        const uint32_t frame = me->frame_lines() * kLineCycles, pos = static_cast<uint32_t>(me->now() % frame);
        return static_cast<uint8_t>((pos != 0 ? pos : frame) / (2u * kLineCycles));
    }
    if ((addr & 0xff1fu) == kPal) return me->ntsc_ ? kPalNtsc : kPalPal;
    if ((addr & 0xff1fu) == kConsol) return static_cast<uint8_t>(~me->consol_ & 0x0fu);
    if ((addr & 0xff0fu) == kNmist) {
        me->nmist_sync();
        if (me->nmist_ == Nmi::Reset) return 0x1f;
        if (me->nmist_ == Nmi::WasVBlank) return 0x5f;
        return me->frame_cycle() < kVblankCycle ? 0x1f : 0x5f;
    }
    return 0xff;
}

void Sap::write(void* self, uint16_t addr, uint8_t v) {
    auto* me = static_cast<Sap*>(self);
    if ((addr & 0xff00u) == kPokeyPage) {
        const uint32_t reg  = addr & 0x0fu;
        const uint32_t chip = me->stereo_ ? (addr >> 4) & 1u : 0u;
        if (chip == 0 && reg == kPokeyIrq) me->irqen(v);
        if (reg > kPokeyStimer && reg != kPokeySkctl) return;
        // Тики первого чипа - по старому периоду до записи, затем новый.
        if (chip == 0) me->sync_ticks();
        me->emit(chip, static_cast<uint8_t>(reg), v);
        if (chip != 0) return;
        if (reg == kPokeyStimer) {
            for (uint32_t i = 0; i < 4; ++i) {
                if (me->tick_[i] != kNever) me->tick_[i] = me->now() + me->tick_period_[i];
            }
        } else {
            if (reg == kPokeySkctl) me->skctl_set_ = true;
            me->set_periods();
            me->set_mutes();
        }
        return;
    }
    if ((addr & 0xff1fu) == kConsol) {
        // Динамик - разряд 3, в выход обоих POKEY, как у ASAP.
        me->consol_ = v;
        for (uint32_t chip = 0; chip < (me->stereo_ ? 2u : 1u); ++chip) {
            me->emit(chip, kPokeyRandom, static_cast<uint8_t>(v & 8u));
        }
        return;
    }
    if ((addr & 0xff0fu) == kNmist) {
        me->nmist_sync();
        me->nmist_ = me->frame_cycle() < kVblankCycle + 1u ? Nmi::OnVBlank : Nmi::Reset;
        return;
    }
    if (addr == kWsync) {
        // WSYNC: процессор ждёт такта 106 строки (этой или следующей), как у ASAP.
        const auto pos  = static_cast<uint32_t>(me->now() % kLineCycles);
        me->cpu_.t     += (pos <= kWsyncEnd ? kWsyncEnd : kWsyncEnd + kLineCycles) - pos;
    }
}

} // namespace soundsinth::chiptune
