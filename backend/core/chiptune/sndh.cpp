// SPDX-License-Identifier: MIT
#include "core/chiptune/sndh.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kRate = 44100;
// Входы ПЗУ TOS: адреса - как у psgplay (драйверы читают таблицу векторов
// как данные); исполнение по ним перехватывает машина (tos). BIOS у psgplay
// нет: его вектор - общая заглушка RTE, а вызов BIOS машина узнаёт по
// команде TRAP #13 перед адресом возврата.
constexpr uint32_t kGemdos = 0xE000BA, kXbios = 0xE000C8, kVbl = 0xE002F2;
constexpr uint32_t kTimerVec[4]     = {0xE00318, 0xE00380, 0xE003E8, 0xE00450}; // A, B, C, D
constexpr uint32_t kTimerChannel[4] = {13, 8, 5, 4};
constexpr uint32_t kStop            = 0xFA0100; // адрес возврата INIT и PLAY
constexpr uint32_t kRte             = 0xE000B8; // заглушка векторов в ПЗУ: RTE (адрес - как у psgplay)
constexpr uint32_t kRom             = 0xE00000; // ПЗУ TOS: заголовок ОС
// Начало заголовка ОС (OSHEADER): bra.s, версия TOS 1.62 (как у psgplay),
// адрес сброса, начало ОС. Первые 8 байт ST видит и с адреса 0.
constexpr uint8_t kRomHead[16] = {0x60, 0x2E, 0x01, 0x62, 0x00, 0xE0, 0x00, 0x30, 0x00, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
constexpr uint32_t kScreen     = 0xF8000;
constexpr uint32_t kSsp        = Sndh::kLoad - 0x10;
constexpr uint32_t kUsp        = Sndh::kLoad - 0x2000;
constexpr uint32_t kInitSecs   = 4;      // INIT дольше - файл не играется
constexpr uint32_t kVblCycles  = 160256; // 313 строк по 512 тактов
constexpr uint32_t kPlayStub   = 0x780;  // обработчик прерывания PLAY в ОЗУ
constexpr uint32_t kCookies    = 0x900;  // cookie jar на 16 записей
constexpr uint32_t kVblQueue   = 0x980;  // очередь VBL на 4 записи (пустая)
constexpr uint32_t kHzCycles   = Sndh::kCpuHz / 200;
constexpr uint8_t kCmdAy       = 0xA0;
constexpr uint8_t kCmdSteDma   = 0xE2; // отсчёт DMA или громкость LMC1992
// Отсчёт DMA на частоте r (0 - 6258 Гц .. 3 - 50066 Гц): 8 * 5 * 2^(3-r)
// тактов звука 2002653 Гц (кварц 8010613 / 4, как у psgplay) - в тактах
// 68000, Q16.
constexpr uint64_t dma_step(uint32_t r) {
    return ((8ull * (5u << (3u - r)) * Sndh::kCpuHz) << 16) / Sndh::kYmHz;
}
constexpr uint64_t kDmaStep[4] = {dma_step(0), dma_step(1), dma_step(2), dma_step(3)};
// Такты Q16 от начала периода - в 1/32 отсчёта выхода: множитель, сдвиг 40.
constexpr uint64_t kDmaToOut = (static_cast<uint64_t>(kRate) * 32u << 40) / (static_cast<uint64_t>(Sndh::kCpuHz) << 16);
constexpr uint32_t kDmaMask  = 0x3FFFFF; // адрес DMA: 22 разряда
// Предделители MFP по коду 1-7.
constexpr uint32_t kPre[8] = {0, 4, 10, 16, 50, 64, 100, 200};
// Разряды регистров YM, как у AY.
constexpr uint8_t kYmMask[14] = {0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF, 0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F};

bool is(const uint8_t* p, const char* tag) {
    return std::memcmp(p, tag, std::strlen(tag)) == 0;
}

bool digit(uint8_t c) {
    return c >= '0' && c <= '9';
}

uint32_t number(const uint8_t* p, const uint8_t* end) {
    uint32_t v = 0;
    for (; p < end && digit(*p); ++p) {
        v = v * 10u + static_cast<uint32_t>(*p - '0');
    }
    return v;
}

// Строка тега до нуля; позиция - за нулём.
uint32_t text(const uint8_t* d, uint32_t at, uint32_t end, char* out, uint32_t cap) {
    uint32_t n = 0;
    while (at < end && d[at] != 0) {
        if (out != nullptr && n + 1u < cap) out[n++] = static_cast<char>(d[at]);
        ++at;
    }
    if (out != nullptr) out[n] = '\0';
    return at + 1u;
}

} // namespace

bool Sndh::sniff(const uint8_t* d, uint32_t size) {
    return size >= 20 && std::memcmp(d + 12, "SNDH", 4) == 0;
}

uint32_t Sndh::ram_need(uint32_t size) {
    const uint32_t need = (kLoad + size + 0x40000u + 0xFFFFu) & ~0xFFFFu;
    if (need > 0x400000u) return 0;
    return need < 0x100000u ? 0x100000u : need;
}

void Sndh::header(const uint8_t* d, uint32_t size) {
    const uint32_t end = size < 0x1000u ? size : 0x1000u;
    uint32_t at        = 16;
    while (at + 4u <= end) {
        const uint8_t* p = d + at;
        if (is(p, "HDNS")) break;
        if (is(p, "TITL")) {
            at = text(d, at + 4u, end, title_, kTextBytes);
        } else if (is(p, "COMM")) {
            at = text(d, at + 4u, end, composer_, kTextBytes);
        } else if (is(p, "YEAR")) {
            at = text(d, at + 4u, end, year_, kTextBytes);
        } else if (is(p, "RIPP") || is(p, "CONV") || is(p, "FLAG")) {
            at = text(d, at + 4u, end, nullptr, 0);
        } else if (is(p, "##") && digit(p[2]) && digit(p[3])) {
            subs_  = number(p + 2, p + 4);
            at    += 4;
        } else if (is(p, "!#") && digit(p[2])) {
            def_sub_ = number(p + 2, d + end);
            at       = text(d, at, end, nullptr, 0);
        } else if ((is(p, "TA") || is(p, "TB") || is(p, "TC") || is(p, "TD") || is(p, "!V")) && digit(p[2])) {
            rate_    = number(p + 2, d + end);
            play_on_ = p[0] == '!' ? 4u : static_cast<uint32_t>(p[1] - 'A');
            at       = text(d, at, end, nullptr, 0);
        } else if (is(p, "TIME")) {
            at += 4;
            for (uint32_t i = 0; i < subs_ && at + 2u <= end; ++i, at += 2) {
                if (i < 32) time_s_[i] = static_cast<uint32_t>(d[at] << 8 | d[at + 1u]);
            }
        } else if (is(p, "FRMS")) {
            at += 4;
            for (uint32_t i = 0; i < subs_ && at + 4u <= end; ++i, at += 4) {
                if (i < 32) frames_[i] = static_cast<uint32_t>(d[at] << 24 | d[at + 1u] << 16 | d[at + 2u] << 8 | d[at + 3u]);
            }
        } else {
            ++at;
        }
    }
}

bool Sndh::open(const uint8_t* d, uint32_t size, uint8_t* ram, uint32_t ram_bytes, int32_t sub) {
    *this = Sndh();
    if (!sniff(d, size) || ram_bytes < ram_need(size) || ram_need(size) == 0) return false;
    ram_ = ram;
    std::memset(ram, 0, ram_bytes);
    std::memcpy(ram + kLoad, d, size);
    header(d, size);
    if (subs_ == 0 || subs_ > 99) subs_ = 1;
    sub_ = sub >= 1 ? static_cast<uint32_t>(sub) : def_sub_;
    if (sub_ == 0 || sub_ > subs_) sub_ = 1;
    if (rate_ == 0 || rate_ > 1000) rate_ = 50;

    cpu_.reset();
    cpu_.ram       = ram;
    cpu_.ram_bytes = ram_bytes;
    cpu_.bus       = {this, &Sndh::read8, &Sndh::write8, &Sndh::write16, &Sndh::ack};
    cpu_.stop_pc   = kStop;
    cpu_.hook_from = kRom;
    cpu_.hook_to   = kRom + 0x40000u;
    cpu_.hook      = &Sndh::tos;
    cpu_.watch     = &Sndh::dma_watch;
    // Векторы - на RTE, ловушки TOS - на вызовы машины.
    for (uint32_t v = 2; v < 0x13Cu / 4u; ++v) { // 0x8-0x138, как у psgplay; выше - нули
        cpu_.w32(v * 4u, kRte);
    }
    cpu_.w32(33u * 4u, kGemdos);
    cpu_.w32(46u * 4u, kXbios);
    cpu_.w32(0x70, kVbl);
    for (uint32_t i = 0; i < 4; ++i) {
        cpu_.w32((0x40u | kTimerChannel[i]) * 4u, kTimerVec[i]);
    }
    // Обработчик PLAY: маска 2 (прерывания эффектов проходят), регистры
    // сохранены, jsr PLAY, RTE.
    static constexpr uint16_t kStub[] = {0x46FC, 0x2200, 0x48E7, 0xFFFE, 0x4EB9, (kLoad + 8u) >> 16, (kLoad + 8u) & 0xFFFFu, 0x4CDF, 0x7FFF, 0x4E73};
    for (uint32_t i = 0; i < sizeof(kStub) / sizeof(kStub[0]); ++i) {
        cpu_.w16(kPlayStub + 2u * i, kStub[i]);
    }
    // Системные переменные TOS, которые читают драйверы.
    cpu_.w32(0x42E, ram_bytes); // phystop
    cpu_.w32(0x44E, kScreen);   // _v_bas_ad
    cpu_.w32(0x4F2, kRom);      // _sysbase
    std::memcpy(ram, kRomHead, 8);
    // Cookie jar и переменные - как у TOS psgplay: машина STe, звук PSG и
    // DMA 8 бит. По ним драйверы выбирают ветку.
    static constexpr uint32_t kJar[][2] = {{0x5F435055, 0}, {0x5F56444F, 0x10000}, {0x5F4D4348, 0x10000}, {0x5F535749, 0xFF}, {0x5F534E44, 3}, {0x5F465055, 0},
                                           {0, 16}};
    for (uint32_t i = 0; i < sizeof(kJar) / sizeof(kJar[0]); ++i) {
        cpu_.w32(kCookies + 8u * i, kJar[i][0]);
        cpu_.w32(kCookies + 8u * i + 4u, kJar[i][1]);
    }
    cpu_.w32(0x5A0, kCookies);             // _p_cookies
    cpu_.w32(0x432, kLoad + size + 1024u); // _membot
    cpu_.w16(0x454, 4);                    // nvbls
    cpu_.w32(0x456, kVblQueue);            // _vblqueue
    cpu_.sr                    = 0x2700;   // INIT - без прерываний
    cpu_.a[7]                  = kSsp;
    cpu_.osp                   = kUsp;
    const uint32_t channels[4] = {13, 8, 5, 4};
    for (uint32_t i = 0; i < 4; ++i) {
        timer_[i].channel = channels[i];
    }
    heap_     = (kLoad + size + 0x100u + 0xFFu) & ~0xFFu;
    vbl_next_ = kVblCycles;
    hz_next_  = kHzCycles;

    cpu_.d[0] = sub_;
    if (!call(kLoad, kCpuHz * kInitSecs)) return false;
    base_  += cpu_.t;
    cpu_.t  = 0;
    // PLAY - из прерывания: таймер тега или VBL; в простое маска 2.
    if (play_on_ < 4) {
        play_timer(play_on_, rate_);
    } else {
        period_ = kVblCycles;
        rate_   = (kCpuHz + kVblCycles / 2u) / kVblCycles;
    }
    cpu_.sr          = 0x2200;
    const uint32_t i = sub_ - 1u < 32u ? sub_ - 1u : 0u;
    if (frames_[i] != 0) {
        periods_ = frames_[i];
    } else {
        periods_ = (time_s_[i] != 0 ? time_s_[i] : kDefaultSecs) * rate_;
    }
    return true;
}

bool Sndh::call(uint32_t addr, uint32_t budget) {
    cpu_.call(addr);
    const uint32_t end = cpu_.t + budget;
    while (cpu_.pc != kStop && cpu_.t < end && !cpu_.dead) {
        uint32_t nx = next_event();
        if (nx > end) nx = end;
        if (nx <= cpu_.t) nx = cpu_.t + 1u;
        // Короткими кусками: вернувшийся INIT виден сразу, а не в конце куска.
        if (nx > cpu_.t + 4096u) nx = cpu_.t + 4096u;
        cpu_.run(nx);
        events();
    }
    return cpu_.pc == kStop && !cpu_.dead;
}

// Таймер PLAY с частотой hz: предделитель, счёт и делитель прерываний - с
// наименьшей ошибкой частоты, при равенстве - меньший делитель (как у
// psgplay).
void Sndh::play_timer(uint32_t which, uint32_t hz) {
    uint64_t best = ~0ull;
    uint32_t ctrl = 1, count = 1;
    for (uint32_t div = 1; div <= 8; ++div) {
        for (uint32_t i = 1; i < 8; ++i) {
            const uint64_t dv = static_cast<uint64_t>(kPre[i]) * div;
            uint64_t c        = (kMfpHz + dv * hz / 2u) / (dv * hz);
            c                 = c < 1 ? 1 : c > 255 ? 255 : c;
            const uint64_t e  = dv * c * hz;
            const uint64_t er = 10u * (e > kMfpHz ? e - kMfpHz : kMfpHz - e) + div;
            if (er >= best) continue;
            best      = er;
            ctrl      = i;
            count     = static_cast<uint32_t>(c);
            play_div_ = div;
        }
    }
    Timer& tm      = timer_[which];
    const auto bit = static_cast<uint16_t>(1u << tm.channel);
    tm.data        = static_cast<uint8_t>(count);
    tm.count       = count;
    tm.step        = 0;
    timer_ctrl(tm, static_cast<uint8_t>(ctrl));
    set_ier(static_cast<uint16_t>(ier_ | bit));
    ipr_                          = static_cast<uint16_t>(ipr_ & ~bit);
    isr_                          = static_cast<uint16_t>(isr_ & ~bit);
    imr_                          = static_cast<uint16_t>(imr_ | bit);
    const uint64_t units_per_play = static_cast<uint64_t>(kPre[ctrl]) * count * play_div_ * kCpuHz;
    period_                       = static_cast<uint32_t>((units_per_play + kMfpHz / 2u) / kMfpHz);
    rate_ = static_cast<uint32_t>((static_cast<uint64_t>(kMfpHz) + kPre[ctrl] * count * play_div_ / 2u) / (kPre[ctrl] * count * play_div_));
}

// Вход прерывания PLAY: каждое play_div_-е - в обработчик PLAY, остальные -
// сразу RTE.
void Sndh::play_gate() {
    if (play_cnt_ >= play_div_) play_cnt_ = 0;
    if (play_cnt_++ == 0) {
        cpu_.pc = kPlayStub;
        return;
    }
    rte();
}

void Sndh::rte() {
    const uint16_t s   = cpu_.r16(cpu_.a[7]);
    cpu_.a[7]         += 2;
    const uint32_t to  = cpu_.pop32();
    cpu_.set_sr(s);
    cpu_.pc = to;
}

void Sndh::run_to(uint32_t until) {
    while (cpu_.t < until && !cpu_.dead) {
        uint32_t nx = next_event();
        if (nx > until) nx = until;
        if (nx <= cpu_.t) nx = cpu_.t + 1u;
        cpu_.run(nx);
        events();
    }
}

uint32_t Sndh::period_samples() const {
    return static_cast<uint32_t>((base_ + period_) * kRate / kCpuHz - base_ * kRate / kCpuHz);
}

void Sndh::frame(const SndhSink& sink) {
    sink_    = &sink;
    dma_lim_ = period_samples();
    dma_f0_  = static_cast<uint32_t>(base_ * kRate * 32u / kCpuHz - base_ * kRate / kCpuHz * 32u);
    if (!primed_) {
        primed_ = true;
        for (uint32_t r = 0; r < 14; ++r) {
            const uint8_t b[3] = {kCmdAy, static_cast<uint8_t>(r), ym_[r]};
            sink.write(sink.self, 0, b, 3);
        }
        // DMA, начатый в INIT: его уровень и громкость.
        microwire_said();
        if (dma_out_[0] != 0 || dma_out_[1] != 0) dma_emit(0, dma_out_[0], dma_out_[1], base_ << 16);
    }
    run_to(period_);
    base_  += period_;
    cpu_.t  = cpu_.t > period_ ? cpu_.t - period_ : 0u;
}

void Sndh::emit(uint8_t reg, uint8_t v) {
    if (reg >= 14) {
        ym_[reg & 15u] = v;
        return;
    }
    v = static_cast<uint8_t>(v & kYmMask[reg]);
    if (primed_ && reg != 13 && ym_[reg] == v) return;
    ym_[reg] = v;
    if (!primed_ || sink_ == nullptr) return;
    dma_run(); // отсчёты DMA до этой записи - раньше неё в журнале
    const uint64_t s0  = base_ * kRate / kCpuHz;
    const uint32_t lim = period_samples();
    auto at            = static_cast<uint32_t>((base_ + cpu_.t) * kRate / kCpuHz - s0);
    if (at >= lim) at = lim - 1u;
    const uint8_t b[3] = {kCmdAy, reg, v};
    sink_->write(sink_->self, at, b, 3);
}

// ---- MFP ----

void Sndh::timer_ctrl(Timer& tm, uint8_t ctrl) {
    timers_due();
    if (tm.step != 0) tm.count = timer_count(tm) != 0 ? timer_count(tm) : 256u;
    tm.ctrl          = ctrl;
    const uint32_t m = ctrl & 0x0Fu;
    if (m >= 1 && m <= 15 && m != 8) {
        tm.step = static_cast<uint64_t>(kPre[m & 7u]) * kCpuHz; // 9-15: ширина импульса, счёт - как задержка
    } else if (m == 8 && &tm == &timer_[1]) {
        tm.step = 512ull * kMfpHz; // счёт событий B - строки, 512 тактов
    } else {
        tm.step = 0;
    }
    if (tm.step != 0) tm.next = units() + tm.count * tm.step;
}

uint8_t Sndh::timer_count(const Timer& tm) const {
    if (tm.step == 0) return static_cast<uint8_t>(tm.count);
    // У таймера без прерывания срабатывания не отмечаются: место в круге -
    // остатком от деления.
    const uint64_t now    = units();
    const uint64_t period = (tm.data != 0 ? tm.data : 256u) * tm.step;
    const uint64_t left   = tm.next > now ? tm.next - now : period - (now - tm.next) % period;
    return static_cast<uint8_t>((left + tm.step - 1u) / tm.step);
}

void Sndh::timer_fire(Timer& tm) {
    const uint64_t period = (tm.data != 0 ? tm.data : 256u) * tm.step;
    const uint64_t now    = units();
    if (tm.next <= now) tm.next += ((now - tm.next) / period + 1u) * period;
    const uint16_t bit = static_cast<uint16_t>(1u << tm.channel);
    if ((ier_ & bit) != 0) ipr_ = static_cast<uint16_t>(ipr_ | bit);
}

// Срабатывания, наступившие до записи в регистр посреди команды, - по
// прежней настройке: на MFP прерывание к этому такту уже ждёт.
void Sndh::timers_due() {
    const uint64_t now = units();
    for (Timer& tm : timer_) {
        if (tm.step != 0 && tm.next <= now) timer_fire(tm);
    }
}

// IER: срабатывания при выключенном прерывании теряются - включённый
// таймер сперва молча догоняет время, иначе просроченное срабатывание дало
// бы ложное прерывание.
void Sndh::set_ier(uint16_t ier) {
    timers_due();
    const uint64_t now = units();
    for (Timer& tm : timer_) {
        const uint32_t bit = 1u << tm.channel;
        if (tm.step == 0 || (ier_ & bit) != 0 || (ier & bit) == 0 || tm.next > now) continue;
        const uint64_t period  = (tm.data != 0 ? tm.data : 256u) * tm.step;
        tm.next               += ((now - tm.next) / period + 1u) * period;
    }
    ier_  = ier;
    ipr_ &= ier_;
}

void Sndh::update_irq() {
    const uint16_t pend = static_cast<uint16_t>(ipr_ & imr_);
    bool mfp            = false;
    if (pend != 0) {
        uint32_t top = 15;
        while ((pend >> top & 1u) == 0) {
            --top;
        }
        mfp = (vr_ & 8u) == 0 || (isr_ >> top) == 0;
    }
    cpu_.irq(mfp ? 6u : vbl_pending_ ? 4u : 0u);
}

uint32_t Sndh::ack(void* self, uint32_t level) {
    auto* me = static_cast<Sndh*>(self);
    if (level == 4) {
        me->vbl_pending_ = false;
        me->update_irq();
        return 0;
    }
    const uint16_t pend = static_cast<uint16_t>(me->ipr_ & me->imr_);
    if (pend == 0) {
        me->update_irq();
        return 24u; // запроса нет: ложное прерывание, как у psgplay (CF68901_INT_ACK_SPURIOUS)
    }
    uint32_t ch = 15;
    while ((pend >> ch & 1u) == 0) {
        --ch;
    }
    const auto bit = static_cast<uint16_t>(1u << ch);
    me->ipr_       = static_cast<uint16_t>(me->ipr_ & ~bit);
    if ((me->vr_ & 8u) != 0) me->isr_ = static_cast<uint16_t>(me->isr_ | bit);
    me->update_irq();
    return (me->vr_ & 0xF0u) | ch;
}

uint32_t Sndh::next_event() const {
    uint64_t nx = vbl_next_ < hz_next_ ? vbl_next_ : hz_next_;
    // Только таймеры с разрешённым прерыванием: таймер на сотни килогерц без
    // него (скорость порта) иначе дробил бы исполнение на каждом срабатывании.
    for (const Timer& tm : timer_) {
        if (tm.step == 0 || (ier_ >> tm.channel & 1u) == 0) continue;
        const uint64_t c = (tm.next + kMfpHz - 1u) / kMfpHz;
        if (c < nx) nx = c;
    }
    const uint64_t d = dma_deadline();
    if (d < nx) nx = d;
    return nx > base_ ? static_cast<uint32_t>(nx - base_ < 0xFFFFFFFFu ? nx - base_ : 0xFFFFFFFFu) : 0u;
}

void Sndh::events() {
    dma_run();
    const uint64_t now = base_ + cpu_.t;
    const uint64_t u   = units();
    for (Timer& tm : timer_) {
        if (tm.step != 0 && tm.next <= u) timer_fire(tm);
    }
    if (now >= vbl_next_) {
        vbl_pending_  = true;
        vbl_next_    += kVblCycles;
        cpu_.w32(0x466, cpu_.r32(0x466) + 1u); // frclock
    }
    while (now >= hz_next_) {
        hz_next_ += kHzCycles;
        cpu_.w32(0x4BA, cpu_.r32(0x4BA) + 1u);       // _hz_200
        if ((++hz_ticks_ & 3u) == 0) dosound_tick(); // TOS: звук на каждом четвёртом тике таймера C
    }
    update_irq();
}

// ---- Регистры машины ----

uint8_t Sndh::read8(void* self, uint32_t addr) {
    auto* me = static_cast<Sndh*>(self);
    if (addr >= 0xFF8800u && addr < 0xFF8900u) {
        if ((addr & 1u) != 0) return 0xFF;
        return me->sel_ < 16 ? me->ym_[me->sel_] : 0xFF;
    }
    if (addr >= 0xFFFA00u && addr < 0xFFFA40u) {
        if ((addr & 1u) == 0) return 0xFF;
        const uint32_t r = (addr - 0xFFFA01u) / 2u;
        switch (r) {
            case 0: // GPIP7 - монитор цветной, в нуле - кадр DMA играет
                return static_cast<uint8_t>((me->gpip_ & 0x7Fu) | (me->dma_on_ ? 0u : 0x80u));
            case 1:
                return me->aer_;
            case 2:
                return me->ddr_;
            case 3:
                return static_cast<uint8_t>(me->ier_ >> 8);
            case 4:
                return static_cast<uint8_t>(me->ier_);
            case 5:
                return static_cast<uint8_t>(me->ipr_ >> 8);
            case 6:
                return static_cast<uint8_t>(me->ipr_);
            case 7:
                return static_cast<uint8_t>(me->isr_ >> 8);
            case 8:
                return static_cast<uint8_t>(me->isr_);
            case 9:
                return static_cast<uint8_t>(me->imr_ >> 8);
            case 10:
                return static_cast<uint8_t>(me->imr_);
            case 11:
                return me->vr_;
            case 12:
                return me->timer_[0].ctrl;
            case 13:
                return me->timer_[1].ctrl;
            case 14:
                return static_cast<uint8_t>(me->timer_[2].ctrl << 4 | me->timer_[3].ctrl);
            case 15:
            case 16:
            case 17:
            case 18:
                return me->timer_count(me->timer_[r - 15u]);
            case 22:
                return 0x80; // TSR: буфер передачи пуст
            default:
                return 0;
        }
    }
    if (addr >= 0xFF8922u && addr < 0xFF8926u) {
        // Передача: данные и маска повёрнуты на 1 + прошедшие такты 1 МГц,
        // 15 тактов; драйвер ждёт начала и конца сдвига по маске.
        const uint32_t sh = me->mw_shift();
        uint16_t v        = addr < 0xFF8924u ? me->mw_data_ : me->mw_mask_;
        if (sh != 0) v = static_cast<uint16_t>(v << sh | v >> (16u - sh));
        return static_cast<uint8_t>(v >> ((addr & 1u) != 0 ? 0 : 8));
    }
    if (addr >= 0xFF8900u && addr < 0xFF8922u) return (addr & 1u) != 0 ? me->dma_read((addr - 0xFF8900u) >> 1) : 0;
    if (addr == 0xFFFC00u) return 0x02; // ACIA клавиатуры: передача готова
    if (addr >= 0xFF8200u && addr < 0xFF8300u) return 0;
    if (addr >= kRom && addr < kRom + sizeof(kRomHead)) return kRomHead[addr - kRom];
    // Остальное ПЗУ - RTE: вектор, прочитанный драйвером как данные, тот
    // же, что у psgplay, а переход по нему возвращает из прерывания.
    if (addr >= kRom && addr < kRom + 0x40000u) return (addr & 1u) != 0 ? 0x73 : 0x4E;
    return 0xFF;
}

void Sndh::write8(void* self, uint32_t addr, uint8_t v) {
    auto* me = static_cast<Sndh*>(self);
    if (addr >= 0xFF8800u && addr < 0xFF8900u) {
        // Байт 68000 идёт на обе половины шины: YM слышит и нечётный адрес.
        me->ym_write(addr, v);
        return;
    }
    if (addr >= 0xFFFA00u && addr < 0xFFFA40u) {
        if ((addr & 1u) == 0) return;
        const uint32_t r = (addr - 0xFFFA01u) / 2u;
        switch (r) {
            case 0:
                me->gpip_ = v;
                break;
            case 1:
                me->aer_ = v;
                break;
            case 2:
                me->ddr_ = v;
                break;
            case 3:
                me->set_ier(static_cast<uint16_t>((me->ier_ & 0x00FFu) | v << 8));
                break;
            case 4:
                me->set_ier(static_cast<uint16_t>((me->ier_ & 0xFF00u) | v));
                break;
            case 5:
                me->ipr_ = static_cast<uint16_t>(me->ipr_ & (v << 8 | 0x00FFu));
                break;
            case 6:
                me->ipr_ = static_cast<uint16_t>(me->ipr_ & (0xFF00u | v));
                break;
            case 7:
                me->isr_ = static_cast<uint16_t>(me->isr_ & (v << 8 | 0x00FFu));
                break;
            case 8:
                me->isr_ = static_cast<uint16_t>(me->isr_ & (0xFF00u | v));
                break;
            case 9:
                me->imr_ = static_cast<uint16_t>((me->imr_ & 0x00FFu) | v << 8);
                break;
            case 10:
                me->imr_ = static_cast<uint16_t>((me->imr_ & 0xFF00u) | v);
                break;
            case 11:
                me->vr_ = v;
                if ((v & 8u) == 0) me->isr_ = 0;
                break;
            case 12:
                me->timer_ctrl(me->timer_[0], v & 0x0Fu);
                break;
            case 13:
                me->timer_ctrl(me->timer_[1], v & 0x0Fu);
                break;
            case 14:
                me->timer_ctrl(me->timer_[2], (v >> 4) & 7u);
                me->timer_ctrl(me->timer_[3], v & 7u);
                break;
            case 15:
            case 16:
            case 17:
            case 18: {
                me->timers_due();
                Timer& tm = me->timer_[r - 15u];
                tm.data   = v;
                if (tm.step == 0) tm.count = v != 0 ? v : 256u;
                break;
            }
            default:
                break;
        }
        // Таймер или его прерывание сменились: следующее событие - заново.
        if (r == 3 || r == 4 || (r >= 12 && r <= 18)) me->cpu_.yield = true;
        me->update_irq();
        return;
    }
    if (addr >= 0xFF8922u && addr < 0xFF8926u) {
        if (me->mw_shift() != 0) return; // во время передачи запись не принимается
        uint16_t& r = addr < 0xFF8924u ? me->mw_data_ : me->mw_mask_;
        r           = (addr & 1u) != 0 ? static_cast<uint16_t>((r & 0xFF00u) | v) : static_cast<uint16_t>((r & 0x00FFu) | v << 8);
        if (addr == 0xFF8923u) {
            me->mw_at_ = me->mw_now();
            me->microwire();
        }
        return;
    }
    if (addr >= 0xFF8900u && addr < 0xFF8922u && (addr & 1u) != 0) me->dma_write((addr - 0xFF8900u) >> 1, v);
}

// YM на старшей половине шины: 0 - выбор, 2 - данные, с зеркалами.
void Sndh::ym_write(uint32_t addr, uint8_t v) {
    if ((addr & 2u) == 0) {
        sel_ = v;
    } else if (sel_ < 16) {
        emit(sel_, v);
    }
}

// Слово: YM получает старший байт, остальное - побайтно.
void Sndh::write16(void* self, uint32_t addr, uint16_t v) {
    auto* me = static_cast<Sndh*>(self);
    if (addr >= 0xFF8800u && addr < 0xFF8900u) {
        me->ym_write(addr, static_cast<uint8_t>(v >> 8));
        return;
    }
    write8(self, addr, static_cast<uint8_t>(v >> 8));
    write8(self, addr + 1u, static_cast<uint8_t>(v));
}

// Сценарий Dosound: 0x00-0x7F рег (младшие 4 бита), значение; 0x80 x -
// рабочий байт; 0x81 рег, шаг, предел - шаг к рабочему байту и запись, по
// тику до предела; 0x82-0xFF n - ждать n тиков (0 - конец).
void Sndh::dosound_tick() {
    if (ds_ptr_ == 0) return;
    if (ds_wait_ != 0) {
        --ds_wait_;
        return;
    }
    for (uint32_t guard = 0; guard < 256 && ds_ptr_ != 0; ++guard) {
        const uint8_t cmd = cpu_.r8(ds_ptr_);
        if (cmd < 0x80) {
            emit(cmd & 15u, cpu_.r8(ds_ptr_ + 1u));
            ds_ptr_ += 2;
        } else if (cmd == 0x80) {
            ds_temp_  = cpu_.r8(ds_ptr_ + 1u);
            ds_ptr_  += 2;
        } else if (cmd == 0x81) {
            const uint8_t reg = cpu_.r8(ds_ptr_ + 1u);
            const auto inc    = static_cast<int8_t>(cpu_.r8(ds_ptr_ + 2u));
            const uint8_t end = cpu_.r8(ds_ptr_ + 3u);
            emit(reg & 15u, ds_temp_);
            ds_temp_ = static_cast<uint8_t>(ds_temp_ + inc);
            if (ds_temp_ == end) ds_ptr_ += 4;
            return;
        } else {
            const uint8_t n = cpu_.r8(ds_ptr_ + 1u);
            ds_ptr_         = n == 0 ? 0u : ds_ptr_ + 2u;
            ds_wait_        = n != 0 ? n - 1u : 0u;
            return;
        }
    }
}

// ---- Звук DMA STE ----

void Sndh::dma_watch(void* self) {
    static_cast<Sndh*>(self)->dma_run();
}

// Отсчёты DMA, наступившие к текущему такту.
void Sndh::dma_run() {
    const uint64_t now = (base_ + cpu_.t) << 16;
    while (dma_next_ <= now && ((dma_regs_[0] & 1u) != 0 || dma_fifo_n_ != 0)) {
        dma_tick();
    }
}

// Отсчёт: FIFO дополняется парами байтов, пока есть место и кадр не
// кончился (конец - остановка, при повторе - старт с записанных
// регистров); затем из FIFO - байт моно или пара стерео. Пустой FIFO -
// прежний отсчёт.
void Sndh::dma_tick() {
    while ((dma_regs_[0] & 1u) != 0 && dma_fifo_n_ <= 6 && dma_counter_ != dma_end_) {
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t a                               = dma_counter_++ & kDmaMask;
            dma_fifo_[(dma_fifo_at_ + dma_fifo_n_++) & 7u] = static_cast<int8_t>(a < cpu_.ram_bytes ? ram_[a] : 0u);
        }
        dma_counter_ &= kDmaMask;
        if (dma_counter_ == dma_end_) {
            const bool repeat = (dma_regs_[0] & 2u) != 0;
            dma_stop();
            if (repeat) {
                dma_hold_[0] |= 1u;
                dma_start();
            }
        }
    }
    if (dma_fifo_n_ != 0) {
        auto pop = [this]() {
            const int8_t s = dma_fifo_[dma_fifo_at_];
            dma_fifo_at_   = static_cast<uint8_t>((dma_fifo_at_ + 1u) & 7u);
            --dma_fifo_n_;
            return s;
        };
        dma_out_[0] = pop();
        dma_out_[1] = (dma_regs_[16] & 0x80u) != 0 ? dma_out_[0] : dma_fifo_n_ != 0 ? pop() : dma_out_[0];
    }
    const uint64_t at  = dma_next_;
    dma_next_         += kDmaStep[dma_regs_[16] & 3u];
    if (dma_out_[0] != dma_said_[0] || dma_out_[1] != dma_said_[1]) dma_emit(0, dma_out_[0], dma_out_[1], at);
}

void Sndh::dma_start() {
    std::memcpy(dma_regs_, dma_hold_, sizeof(dma_regs_));
    dma_base_    = static_cast<uint32_t>(dma_regs_[1] << 16 | dma_regs_[2] << 8 | dma_regs_[3]);
    dma_counter_ = dma_base_;
    dma_end_     = static_cast<uint32_t>(dma_regs_[7] << 16 | dma_regs_[8] << 8 | dma_regs_[9]);
    // Запись машины в кадр - после чтения DMA до её такта (как у psgplay).
    cpu_.watch_from = dma_base_;
    cpu_.watch_span = (dma_end_ - dma_base_) & kDmaMask;
    dma_active(true);
}

void Sndh::dma_stop() {
    dma_hold_[0] &= 2u;
    std::memcpy(dma_regs_, dma_hold_, sizeof(dma_regs_));
    dma_base_ = dma_counter_ = dma_end_ = 0;
    cpu_.watch_from = cpu_.watch_span = 0;
    dma_active(false);
}

// Сигнал "кадр играет": TAI - счёт событий таймера A по фронту, который
// выбирает AER (разряд 4); GPIP7 - инверсия сигнала, прерывание канала 15
// по фронту AER (разряд 7).
void Sndh::dma_active(bool on) {
    if (on == dma_on_) return;
    dma_on_  = on;
    Timer& a = timer_[0];
    if (a.ctrl == 8 && on == ((aer_ & 0x10u) != 0) && --a.count == 0) {
        a.count = a.data != 0 ? a.data : 256u;
        if ((ier_ & 0x2000u) != 0) ipr_ = static_cast<uint16_t>(ipr_ | 0x2000u);
    }
    if ((ddr_ & 0x80u) == 0 && !on == ((aer_ & 0x80u) != 0) && (ier_ & 0x8000u) != 0) ipr_ = static_cast<uint16_t>(ipr_ | 0x8000u);
}

// Такт (от начала, не Q16), раньше которого кадр не кончится: до конца
// осталось left байт, FIFO забирает вперёд не больше своего свободного места.
// Без прерывания по концу кадра - никогда.
uint64_t Sndh::dma_deadline() const {
    if ((dma_regs_[0] & 1u) == 0 || ((ier_ & 0x8000u) == 0 && (timer_[0].ctrl != 8 || (ier_ & 0x2000u) == 0))) return ~0ull;
    const uint32_t left  = (dma_end_ - dma_counter_) & kDmaMask;
    const uint32_t slack = 8u - dma_fifo_n_;
    const uint32_t per   = (dma_regs_[16] & 0x80u) != 0 ? 1u : 2u;
    const uint32_t ticks = left > slack + per ? (left - slack) / per - 1u : 0u;
    return (dma_next_ + ticks * kDmaStep[dma_regs_[16] & 3u] + 0xFFFFu) >> 16;
}

uint8_t Sndh::dma_read(uint32_t reg) {
    dma_run();
    update_irq();
    ++dma_touch_;
    if (reg >= 4 && reg <= 6) return static_cast<uint8_t>((dma_counter_ >> (8u * (6u - reg))) & (reg == 4 ? 0x3Fu : reg == 6 ? 0xFEu : 0xFFu));
    return reg < sizeof(dma_regs_) ? dma_regs_[reg] : 0u;
}

// Запись - в записанные регистры; в действующие - сразу, если кадр не
// играет или запись его запускает/останавливает.
void Sndh::dma_write(uint32_t reg, uint8_t v) {
    static constexpr uint8_t kMask[17] = {0x03, 0x3F, 0xFF, 0xFE, 0, 0, 0, 0x3F, 0xFF, 0xFE, 0, 0, 0, 0, 0, 0, 0x83};
    if (reg >= sizeof(dma_regs_)) return;
    dma_run();
    ++dma_touch_;
    dma_hold_[reg]    = static_cast<uint8_t>(v & kMask[reg]);
    const bool toggle = ((dma_hold_[0] ^ dma_regs_[0]) & 1u) != 0;
    if (toggle || (dma_regs_[0] & 1u) == 0) dma_regs_[reg] = dma_hold_[reg];
    if (toggle) {
        if ((dma_regs_[0] & 1u) != 0) {
            const uint64_t now = (base_ + cpu_.t) << 16;
            if (dma_next_ < now) dma_next_ = now;
            dma_start();
        } else {
            dma_stop();
        }
    }
    update_irq();
    cpu_.yield = true; // конец кадра сдвинулся
}

// Отсчёт (flags 0) или LMC1992 (0x80: ослабление и YM в смеси) в журнал; when - такт от
// начала, Q16.
void Sndh::dma_emit(uint8_t flags, int8_t l, int8_t r, uint64_t when) {
    if (!primed_ || sink_ == nullptr) return;
    if (flags == 0) {
        dma_said_[0] = l;
        dma_said_[1] = r;
    }
    const uint64_t rel = when > (base_ << 16) ? when - (base_ << 16) : 0u;
    uint32_t at32      = static_cast<uint32_t>((rel * kDmaToOut) >> 40) + dma_f0_;
    if ((at32 >> 5) >= dma_lim_) at32 = dma_lim_ * 32u - 1u;
    const uint8_t b[5] = {kCmdSteDma, static_cast<uint8_t>(flags | (flags == 0 ? at32 & 31u : 0u)), static_cast<uint8_t>(l), static_cast<uint8_t>(r),
                          flags != 0 ? lmc_said_[2] : uint8_t{0}};
    sink_->write(sink_->self, at32 >> 5, b, sizeof(b));
}

int64_t Sndh::mw_now() const {
    return static_cast<int64_t>((base_ + cpu_.t) * 1000000u / kCpuHz);
}

uint32_t Sndh::mw_shift() const {
    const int64_t c = mw_now();
    return c < mw_at_ + 15 ? static_cast<uint32_t>(1 + c - mw_at_) : 0u;
}

// Команда Microwire: разряды данных под маской по порядку; адрес 2 -
// LMC1992: регистр (разряды 6-8) и данные (0-5).
void Sndh::microwire() {
    uint32_t cmd = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((mw_mask_ & (0x8000u >> i)) != 0) cmd = cmd << 1 | ((mw_data_ & (0x8000u >> i)) != 0 ? 1u : 0u);
    }
    const uint32_t reg = (cmd >> 6) & 7u;
    if ((cmd >> 9) != 2 || reg >= sizeof(lmc_)) return;
    lmc_[reg] = static_cast<uint8_t>(cmd & 0x3Fu);
    microwire_said();
}

// Ослабление слева и справа, дБ: общее (-80..0) плюс своё (-40..0); YM в
// смеси - смеситель 1 (как у psgplay).
void Sndh::microwire_said() {
    auto att = [](uint32_t d, uint32_t top) {
        const int32_t db = 2 * static_cast<int32_t>(d) - static_cast<int32_t>(top);
        return db > 0 ? 0 : -db;
    };
    const int32_t main = att(lmc_[3] & 0x3Fu, 80);
    const auto l       = static_cast<int8_t>(main + att(lmc_[5] & 0x1Fu, 40));
    const auto r       = static_cast<int8_t>(main + att(lmc_[4] & 0x1Fu, 40));
    const uint8_t psg  = (lmc_[0] & 3u) == 1u ? 1u : 0u;
    if (l == static_cast<int8_t>(lmc_said_[0]) && r == static_cast<int8_t>(lmc_said_[1]) && psg == lmc_said_[2]) return;
    if (!primed_ || sink_ == nullptr) return;
    dma_run();
    lmc_said_[0] = static_cast<uint8_t>(l);
    lmc_said_[1] = static_cast<uint8_t>(r);
    lmc_said_[2] = psg;
    dma_emit(0x80, l, r, (base_ + cpu_.t) << 16);
}

// ---- Вызовы TOS ----

void Sndh::ret_trap(uint32_t d0) {
    cpu_.d[0] = d0;
    rte();
    cpu_.t += 100; // условная цена вызова TOS: ПЗУ не исполняется, ответ готов сразу
}

void Sndh::tos(void* self, uint32_t pc) {
    auto* me = static_cast<Sndh*>(self);
    // Прерывания: VBL и таймеры - вход PLAY, если это его источник; прочее ПЗУ - RTE.
    if (pc == kVbl || (pc >= kTimerVec[0] && pc <= kTimerVec[3])) {
        const uint32_t src = pc == kVbl ? 4u : pc == kTimerVec[0] ? 0u : pc == kTimerVec[1] ? 1u : pc == kTimerVec[2] ? 2u : 3u;
        if (src == me->play_on_) {
            me->play_gate();
        } else {
            me->rte();
        }
        return;
    }
    const bool bios = pc == kRte && me->cpu_.r16(me->cpu_.r32(me->cpu_.a[7] + 2u) - 2u) == 0x4E4D;
    if (pc != kGemdos && pc != kXbios && !bios) {
        me->rte();
        return;
    }
    cpu::M68k& c         = me->cpu_;
    const uint16_t saved = c.r16(c.a[7]);
    // Аргументы - на стеке вызывавшего: в супервизоре над кадром, иначе на USP.
    const uint32_t args = (saved & cpu::M68k::kS) != 0 ? c.a[7] + 6u : c.osp;
    const uint16_t fn   = c.r16(args);
    uint32_t d0         = 0;
    switch (pc == kGemdos ? 0u : bios ? 2u : 4u) {
        case 0:                               // GEMDOS
            if (fn == 0x20) d0 = c.a[7] + 6u; // Super: режим уже супервизор
            if (fn == 0x30) d0 = 0x1500;      // Sversion
            if (fn == 0x48) {                 // Malloc
                const uint32_t n = c.r32(args + 2u);
                if (n == 0xFFFFFFFFu) {
                    d0 = c.ram_bytes > me->heap_ + 0x10000u ? c.ram_bytes - me->heap_ - 0x10000u : 0u;
                } else if (me->heap_ + n + 0x10000u <= c.ram_bytes) {
                    d0        = me->heap_;
                    me->heap_ = (me->heap_ + n + 15u) & ~15u;
                }
            }
            break;
        case 2:            // BIOS
            if (fn == 5) { // Setexc
                const uint32_t n = c.r16(args + 2u) & 0xFFu, vec = c.r32(args + 4u);
                d0 = c.r32(n * 4u);
                if (vec != 0xFFFFFFFFu) c.w32(n * 4u, vec);
            }
            break;
        default: { // XBIOS
            const uint32_t a1 = c.r16(args + 2u);
            switch (fn) {
                case 38: { // Supexec: подпрограмма в супервизоре, её RTS - к вызвавшему
                    const uint32_t func  = c.r32(args + 2u);
                    c.a[7]              += 2;
                    const uint32_t to    = c.pop32();
                    c.set_sr(static_cast<uint16_t>(saved | cpu::M68k::kS));
                    c.push32(to);
                    c.pc = func;
                    return;
                }
                case 31: { // Xbtimer(timer, ctrl, data, vector)
                    if (a1 > 3) break;
                    Timer& tm      = me->timer_[a1];
                    const auto bit = static_cast<uint16_t>(1u << tm.channel);
                    tm.data        = static_cast<uint8_t>(c.r16(args + 6u));
                    tm.count       = tm.data != 0 ? tm.data : 256u;
                    tm.step        = 0;
                    c.w32(((me->vr_ & 0xF0u) | tm.channel) * 4u, c.r32(args + 8u));
                    me->set_ier(static_cast<uint16_t>(me->ier_ | bit));
                    me->imr_ = static_cast<uint16_t>(me->imr_ | bit);
                    me->timer_ctrl(tm, static_cast<uint8_t>(c.r16(args + 4u) & (a1 < 2 ? 0x0Fu : 7u)));
                    break;
                }
                case 26:   // Jdisint
                case 27: { // Jenabint
                    const auto bit = static_cast<uint16_t>(1u << (a1 & 15u));
                    if (fn == 26) {
                        me->set_ier(static_cast<uint16_t>(me->ier_ & ~bit));
                        me->imr_ = static_cast<uint16_t>(me->imr_ & ~bit);
                    } else {
                        me->set_ier(static_cast<uint16_t>(me->ier_ | bit));
                        me->imr_ = static_cast<uint16_t>(me->imr_ | bit);
                    }
                    break;
                }
                case 13: // Mfpint(intno, vector)
                    c.w32(((me->vr_ & 0xF0u) | (a1 & 15u)) * 4u, c.r32(args + 4u));
                    break;
                case 28: { // Giaccess(data, regno)
                    const uint32_t reg = c.r16(args + 4u);
                    if ((reg & 0x80u) != 0) {
                        me->emit(static_cast<uint8_t>(reg & 15u), static_cast<uint8_t>(a1));
                        d0 = a1 & 0xFFu;
                    } else {
                        d0 = me->ym_[reg & 15u];
                    }
                    break;
                }
                case 29:
                    me->ym_[14] = static_cast<uint8_t>(me->ym_[14] & a1);
                    break; // Offgibit
                case 30:
                    me->ym_[14] = static_cast<uint8_t>(me->ym_[14] | a1);
                    break; // Ongibit
                case 2:
                case 3:
                    d0 = kScreen;
                    break; // Physbase, Logbase
                case 32: { // Dosound(сценарий): прежний адрес
                    const uint32_t p = c.r32(args + 2u);
                    d0               = me->ds_ptr_;
                    if ((p & 0x80000000u) == 0) {
                        me->ds_ptr_  = p;
                        me->ds_wait_ = 0;
                    }
                    break;
                }
                default:
                    break;
            }
            me->update_irq();
            me->cpu_.yield = true;
            break;
        }
    }
    me->ret_trap(d0);
}

} // namespace soundsinth::chiptune
