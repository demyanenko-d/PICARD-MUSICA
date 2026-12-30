// SPDX-License-Identifier: MIT
#include "core/chiptune/sid.h"

#include <algorithm>
#include <cstring>
#include <new>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

using vgm::fmt::kCmdSid;
using vgm::fmt::kLogRate;

constexpr uint32_t kRam       = 65536;
constexpr uint32_t kIoPage    = kRam + cpu::M6502::kWindow; // чем процессор видит D000-DFFF командами
constexpr uint32_t kHeaderMin = 0x76;                       // версия 1
constexpr uint32_t kHeader2   = 0x7c;
constexpr uint16_t kStop      = 0xdffe; // адрес возврата INIT и PLAY: порты расширения, кода там нет
// Прерывание идёт после команды, чей предпоследний такт застал линию. CIA
// опускает её через такт после опустошения таймера.
constexpr int32_t kVicLatency = 2;
constexpr int32_t kCiaLatency = 3;
// Такт первого отсчёта таймера после записи START.
constexpr int32_t kTimerStart = 2;
constexpr uint8_t kIcr        = 0x0d;
constexpr uint8_t kSourceA = 0x20, kSourceB = 0x60; // разряды источника счёта, 0 - такты
constexpr uint16_t kPal60Hz      = 0x4025;          // таймер CIA 1, 60 Гц
constexpr uint16_t kNtsc60Hz     = 0x4295;
constexpr uint32_t kDisplayFirst = 0x30, kDisplayLast = 0xf7; // строки растра с плохими
constexpr int32_t kBadFirst = 12, kBadEnd = 54;               // процессор стоит на этих тактах строки

void text(char (&out)[Sid::kTextBytes], const uint8_t* s, uint32_t n) {
    uint32_t k = 0;
    for (; k < n && s[k] != 0; ++k) {
        out[k] = static_cast<char>(s[k]);
    }
    out[k] = '\0';
}

// Порт 0001 для вызова подпрограммы по адресу: её память не закрыта ПЗУ.
uint8_t port_for(uint16_t addr) {
    return addr < 0xa000 ? 0x37 : addr < 0xd000 ? 0x36 : addr < 0xe000 ? 0x34 : 0x35;
}

} // namespace

// --- Cia

uint16_t Cia::Timer::count(int32_t now) const {
    return zero == kNever ? value : static_cast<uint16_t>(std::min<int32_t>(zero - now, value));
}

uint32_t Cia::Timer::underflows(int32_t now) {
    if (now < zero) return 0;
    uint32_t n = 1;
    if ((ctrl & 8u) == 0) {
        n     += static_cast<uint32_t>((now - zero) / period());
        zero  += static_cast<int32_t>(n) * period();
        value  = latch;
    } else {
        stop_one_shot();
    }
    return n;
}

// pulses переходов другого таймера через ноль; возвращает свои.
uint32_t Cia::Timer::clocked(uint32_t pulses) {
    if (pulses <= value) {
        value = static_cast<uint16_t>(value - pulses);
        return 0;
    }
    if ((ctrl & 8u) != 0) {
        stop_one_shot();
        return 1;
    }
    const uint32_t over  = pulses - value - 1u;
    const uint32_t every = latch + 1u;
    value                = static_cast<uint16_t>(latch - over % every);
    return 1u + over / every;
}

void Cia::Timer::stop_one_shot() {
    ctrl  &= 0xfeu;
    value  = latch;
    zero   = kNever;
}

int32_t Cia::b_due() const {
    if (!cascade()) return b_.zero;
    if (a_.zero == kNever) return kNever;
    if ((a_.ctrl & 8u) != 0) return b_.value == 0 ? a_.zero : kNever;
    const int64_t at = a_.zero + static_cast<int64_t>(b_.value) * a_.period();
    return at < kNever ? static_cast<int32_t>(at) : kNever;
}

int32_t Cia::due() const {
    if (pending()) return raised_;
    return std::min((mask_ & 1u) != 0 ? a_.zero : kNever, (mask_ & 2u) != 0 ? b_due() : kNever);
}

void Cia::sync(int32_t now) {
    const bool was    = pending();
    const int32_t at  = due();
    const uint32_t a  = a_.underflows(now);
    const uint32_t b  = cascade() ? (a != 0 ? b_.clocked(a) : 0u) : b_.underflows(now);
    flags_           |= static_cast<uint8_t>((a != 0 ? 1u : 0u) | (b != 0 ? 2u : 0u));
    if (!was && pending()) raised_ = std::min(at, now);
}

uint8_t Cia::read(uint8_t reg, int32_t now) {
    sync(now);
    switch (reg) {
        case 0x00:
        case 0x01:
            return static_cast<uint8_t>(port_[reg] | static_cast<uint8_t>(~port_[reg + 2u]));
        case 0x04:
            return static_cast<uint8_t>(a_.count(now));
        case 0x05:
            return static_cast<uint8_t>(a_.count(now) >> 8);
        case 0x06:
            return static_cast<uint8_t>(b_.count(now));
        case 0x07:
            return static_cast<uint8_t>(b_.count(now) >> 8);
        case 0x08:
            return static_cast<uint8_t>(tenths_ % 10u);
        case 0x09:
        case 0x0a: {
            const uint32_t v = tenths_ / (reg == 0x09 ? 10u : 600u) % 60u;
            return static_cast<uint8_t>(v / 10u << 4 | v % 10u);
        }
        case 0x0b:
            return 0x01;
        case kIcr: {
            const uint8_t v = static_cast<uint8_t>(flags_ | (active(now) ? 0x80u : 0u));
            flags_          = 0;
            return v;
        }
        case 0x0e:
            return a_.ctrl;
        case 0x0f:
            return b_.ctrl;
        default:
            return reg < 4 ? port_[reg] : sdr_;
    }
}

void Cia::write(uint8_t reg, uint8_t v, int32_t now) {
    sync(now);
    if (reg < 4) {
        port_[reg] = v;
        return;
    }
    if (reg < 8) {
        Timer& t = reg < 6 ? a_ : b_;
        if ((reg & 1u) == 0) {
            t.latch = static_cast<uint16_t>((t.latch & 0xff00u) | v);
        } else {
            t.latch = static_cast<uint16_t>((t.latch & 0x00ffu) | v << 8);
            if ((t.ctrl & 1u) == 0) t.value = t.latch;
        }
        return;
    }
    switch (reg) {
        case kIcr:
            if ((v & 0x80u) != 0) {
                const bool was = pending();
                mask_          = static_cast<uint8_t>(mask_ | (v & 0x1fu));
                if (!was) raised_ = now;
            } else {
                mask_ = static_cast<uint8_t>(mask_ & ~v);
            }
            break;
        case 0x0c:
            sdr_ = v;
            break;
        case 0x0e:
            control(a_, v, kSourceA, now);
            break;
        case 0x0f:
            control(b_, v, kSourceB, now);
            break;
        default:
            break;
    }
}

// source - разряды выбора источника счёта: 0 - такты.
void Cia::control(Timer& t, uint8_t v, uint8_t source, int32_t now) {
    const bool was = t.zero != kNever;
    const bool on  = (v & 1u) != 0 && (v & source) == 0;
    if ((v & 0x10u) != 0) {
        t.value = t.latch;
    } else if (was) {
        if (on) {
            t.ctrl = v & 0xefu;
            return;
        }
        t.value = t.count(now);
    }
    t.ctrl = v & 0xefu;
    t.zero = on ? now + kTimerStart + t.value : kNever;
}

void Cia::rebase(int32_t n) {
    sync(n);
    for (Timer* t : {&a_, &b_}) {
        if (t->zero != kNever) t->zero -= n;
    }
    raised_ -= n;
    // Десятая секунды - 98304 такта, четверть процента к обеим частотам.
    for (tod_ += static_cast<uint32_t>(n); tod_ >= 98304u; tod_ -= 98304u) {
        ++tenths_;
    }
}

// --- Sid

bool Sid::sniff(const uint8_t* d, uint32_t size) {
    return size >= 4 && (std::memcmp(d, "PSID", 4) == 0 || std::memcmp(d, "RSID", 4) == 0);
}

const char* Sid::open(const uint8_t* d, uint32_t size, int32_t song) {
    new (this) Sid();
    if (!sniff(d, size) || size <= kHeaderMin) return "not a PSID or RSID file";
    const uint32_t version = util::be16(d + 4);
    uint32_t body          = util::be16(d + 6);
    if (body < kHeaderMin || body + 2u >= size) return "damaged SID header";
    rsid_                = d[0] == 'R';
    load_                = util::be16(d + 8);
    init_                = util::be16(d + 0x0a);
    play_                = util::be16(d + 0x0c);
    songs_               = std::max<uint32_t>(util::be16(d + 0x0e), 1u);
    const uint32_t start = util::be16(d + 0x10);
    speed_               = static_cast<uint32_t>(util::be16(d + 0x12)) << 16 | util::be16(d + 0x14);
    text(name_, d + 0x16, 32);
    text(author_, d + 0x36, 32);
    song_ = song >= 0 && static_cast<uint32_t>(song) < songs_ ? static_cast<uint32_t>(song) : start != 0 && start <= songs_ ? start - 1u : 0u;
    if (version >= 2 && body >= kHeader2) {
        const uint32_t flags = util::be16(d + 0x76);
        if ((flags & 1u) != 0) return "Compute! MUS data is not supported";
        if (rsid_ && (flags & 2u) != 0) return "SID tunes in BASIC are not supported";
        // v5: разряды 6-9 и байты 7A, 7B значат другое, 7A не 0 - больше трёх SID.
        if (version >= 5 && (flags & 0x800u) != 0) return "SID tunes with the FM expander are not supported";
        if (version >= 5 && d[0x7a] != 0) return "more than 3 SID chips are not supported";
        ntsc_         = (flags >> 2 & 3u) == 2u;
        uint32_t kind = flags >> 4 & 3u;
        old_          = kind == 2u ? 0 : 1;
        for (uint32_t i = 0; i < 2 && version >= 3u + i; ++i) {
            const uint8_t b = d[0x7a + i];
            if ((b & 1u) != 0 || !((b >= 0x42 && b < 0x80) || b >= 0xe0)) break;
            const uint32_t own = flags >> (6u + 2u * i) & 3u;
            if (own != 0) kind = own; // не указан - как у первого
            extra_[i] = static_cast<uint16_t>(0xd000u | b << 4);
            if (kind != 2u) old_ = static_cast<uint8_t>(old_ | 2u << i);
            ++chips_;
        }
    } else {
        old_ = 1;
    }
    if (load_ == 0) {
        load_  = util::le16(d + body);
        body  += 2;
    }
    if (init_ == 0) init_ = load_;
    prog_       = d + body;
    prog_bytes_ = std::min(size - body, kRam - load_);
    line_       = ntsc_ ? 65 : 63;
    frame_      = line_ * lines();
    return nullptr;
}

// ПЗУ: точки входа, на которые опираются мелодии, остальное - RTS. Одна
// страница 4 КБ на всех окнах ПЗУ.
void Sid::stubs() {
    uint8_t* const rom = mem_ + kRam;
    std::memset(rom, 0x60, cpu::M6502::kWindow);
    auto put = [rom](uint32_t at, std::initializer_list<uint8_t> code) { std::copy(code.begin(), code.end(), rom + (at & 0xfffu)); };
    // FF48: вход IRQ и BRK.
    put(0xff48, {0x48, 0x8a, 0x48, 0x98, 0x48, 0xba, 0xbd, 0x04, 0x01, 0x29, 0x10, 0xf0, 0x03, 0x6c, 0x16, 0x03, 0x6c, 0x14, 0x03});
    // EA31: счётчик 1/60 с, дальше до EA7E: ответ CIA 1 и выход. Входят и в
    // середину.
    std::memset(rom + 0xa31, 0xea, 0x4d);
    put(0xea31, {0x20, 0xea, 0xff});
    put(0xea61, {0xa5, 0x01});
    put(0xea7b, {0x20, 0x87, 0xea});
    put(0xffea, {0x4c, 0x9b, 0xf6});
    put(0xf69b, {0xe6, 0xa2, 0xd0, 0x06, 0xe6, 0xa1, 0xd0, 0x02, 0xe6, 0xa0, 0x60});
    put(0xea7e, {0xad, 0x0d, 0xdc, 0x68, 0xa8, 0x68, 0xaa, 0x68, 0x40});
    put(0xeeb3, {0x8a, 0xa2, 0xb8, 0xca, 0xd0, 0xfd, 0xaa, 0x60}); // пауза 1 мс
    put(0xfe43, {0x78, 0x6c, 0x18, 0x03});                         // вход NMI
    put(0xfebc, {0x68, 0xa8, 0x68, 0xaa, 0x68, 0x40});             // выход NMI
    put(0xfffa, {0x43, 0xfe, 0xe2, 0xfc, 0x48, 0xff});
}

void Sid::start(uint8_t* mem) {
    mem_ = mem;
    std::memset(mem, 0, kMemBytes);
    stubs();
    // Старшие байты строк экрана, как после включения: мелодии ходят через них
    // как через указатели.
    for (uint32_t i = 0; i < 25; ++i) {
        mem[0xd9 + i] = static_cast<uint8_t>(0x84u + (i * 40u >> 8));
    }
    std::memcpy(mem + load_, prog_, prog_bytes_);
    mem[0x0000] = 0x2f;
    mem[0x02a6] = ntsc_ ? 0 : 1;
    util::put_le16(mem + 0x0314, 0xea31);
    util::put_le16(mem + 0x0316, 0xea81);
    util::put_le16(mem + 0x0318, 0xfec1);

    cpu_.set_mem(mem);
    cpu_.bus        = {this, &Sid::read, &Sid::write};
    cpu_.io_first   = 0xd0;
    cpu_.io_code    = mem + kIoPage;
    cpu_.port       = true;
    cpu_.stop_pc    = kStop;
    cpu_.stop_idles = false;
    cpu_.reset();
    cpu_.t = 0;

    cia_[0].reset();
    cia_[1].reset();
    const uint16_t latch = ntsc_ ? kNtsc60Hz : kPal60Hz;
    cia_[0].write(4, static_cast<uint8_t>(latch), 0);
    cia_[0].write(5, static_cast<uint8_t>(latch >> 8), 0);
    cia_[0].write(0x0e, 0x11, 0);
    cia_[1].write(2, 0x3f, 0);
    const bool by_timer = play_ == 0 || (speed_ >> std::min<uint32_t>(song_, 31u) & 1u) != 0;
    if (by_timer) cia_[0].write(kIcr, 0x81, 0);
    vic_mask_  = by_timer ? 0 : 1;
    compare_   = 0x137 % lines();
    raster_at_ = static_cast<int32_t>(compare_ * line_);
    next_badline(-1);

    // Мелодия с INIT в ОЗУ под ПЗУ видит его; RSID - всегда с ПЗУ.
    mem[0x0001] = rsid_ ? 0x37 : port_for(init_);
    bank();
    if (play_ == 0) cpu_.p &= static_cast<uint8_t>(~cpu::M6502::kI);
    cpu_.a = static_cast<uint8_t>(song_);
    cpu_.call(init_);
    mode_ = Mode::Init;
}

// Память по порту 0001.
void Sid::bank() {
    const uint32_t v         = (mem_[1] | ~mem_[0]) & 7u;
    const uint8_t* const rom = mem_ + kRam;
    auto map                 = [this, rom](uint32_t first, bool on) {
        for (uint32_t i = first; i < first + 2u; ++i) {
            cpu_.window[i] = on ? rom : mem_ + i * cpu::M6502::kWindow;
        }
    };
    map(10, (v & 3u) == 3u);
    map(14, (v & 2u) != 0);
    const bool io   = (v & 3u) != 0 && (v & 4u) != 0;
    cpu_.io_pages   = io ? 16 : 0;
    cpu_.window[13] = mem_ + (io ? kIoPage : 0xd000u);
}

// --- VIC

void Sid::raster_sync(int32_t now) {
    while (raster_at_ <= now) {
        if ((vic_flags_ & vic_mask_) == 0) raised_ = raster_at_;
        vic_flags_ |= 1u;
        raster_at_ += static_cast<int32_t>(frame_);
    }
}

void Sid::raster_compare(uint16_t line) {
    if (line == compare_) return;
    const int32_t now = at();
    raster_sync(now);
    compare_           = line;
    const auto current = static_cast<int32_t>(static_cast<uint32_t>(now) / line_ % lines());
    raster_at_         = line < lines() ? static_cast<int32_t>(line * line_) : Cia::kNever;
    if (line == current) {
        if ((vic_flags_ & vic_mask_) == 0) raised_ = now;
        vic_flags_ |= 1u;
    }
    if (raster_at_ <= now) raster_at_ += static_cast<int32_t>(frame_);
    reschedule();
}

int32_t Sid::raster_due() const {
    if ((vic_flags_ & vic_mask_) != 0) return raised_;
    return (vic_mask_ & 1u) != 0 ? raster_at_ : Cia::kNever;
}

// Первая плохая строка после такта now этого кадра.
void Sid::next_badline(int32_t now) {
    badline_at_ = Cia::kNever;
    if ((d011_ & 0x10u) == 0) return;
    uint32_t line  = std::max(now < 0 ? 0u : static_cast<uint32_t>(now) / line_, kDisplayFirst);
    line          += (d011_ - line) & 7u;
    if (static_cast<int32_t>(line * line_) + kBadFirst <= now) line += 8;
    if (line <= kDisplayLast) badline_at_ = static_cast<int32_t>(line * line_) + kBadFirst;
}

uint8_t Sid::vic_read(uint8_t reg) {
    const uint32_t line = static_cast<uint32_t>(at()) / line_ % lines();
    switch (reg) {
        case 0x11:
            return static_cast<uint8_t>((d011_ & 0x7fu) | (line >> 1 & 0x80u));
        case 0x12:
            return static_cast<uint8_t>(line);
        case 0x19:
            raster_sync(at());
            return static_cast<uint8_t>(vic_flags_ | 0x70u | ((vic_flags_ & vic_mask_) != 0 ? 0x80u : 0u));
        case 0x1a:
            return static_cast<uint8_t>(vic_mask_ | 0xf0u);
        case 0x16:
            return vic_[reg] | 0xc0u;
        case 0x18:
            return vic_[reg] | 0x01u;
        case 0x1e:
        case 0x1f:
            return 0; // столкновений спрайтов нет
        default:
            if (reg >= sizeof(vic_)) return 0xff;
            return reg >= 0x20 ? vic_[reg] | 0xf0u : vic_[reg];
    }
}

void Sid::vic_write(uint8_t reg, uint8_t v) {
    if (reg < sizeof(vic_)) vic_[reg] = v;
    switch (reg) {
        case 0x11:
            raster_compare(static_cast<uint16_t>((compare_ & 0xffu) | (v & 0x80u) << 1));
            if (((d011_ ^ v) & 0x17u) != 0) {
                d011_ = v;
                next_badline(at());
                reschedule();
            }
            d011_ = v;
            break;
        case 0x12:
            raster_compare(static_cast<uint16_t>((compare_ & 0x100u) | v));
            break;
        case 0x19:
            raster_sync(at());
            vic_flags_ &= static_cast<uint8_t>(~v);
            reschedule();
            break;
        case 0x1a:
            raster_sync(at());
            if ((vic_flags_ & vic_mask_) == 0) raised_ = at();
            vic_mask_ = v & 0x0fu;
            reschedule();
            break;
        default:
            break;
    }
}

// --- SID

// Фазы трёх голосов к такту now: до ближайшего фронта, который сбросит
// другой голос.
void Sid::voice3_to(int32_t now) {
    using chips::SidOsc;
    int32_t left = now - voice3_at_;
    if (left <= 0) return;
    voice3_at_ = now;
    env3_.advance(left);
    while (left > 0) {
        uint32_t inc[3];
        uint32_t step = static_cast<uint32_t>(left);
        for (uint32_t v = 0; v < 3; ++v) {
            inc[v] = (osc_[v].ctrl & chips::kSidTest) != 0 ? 0 : osc_[v].freq;
            if (inc[v] == 0 || (osc_[(v + 1u) % 3u].ctrl & chips::kSidSync) == 0) continue;
            const uint32_t to = (osc_[v].acc < SidOsc::kMsb ? 0u : SidOsc::kMask + 1u) + SidOsc::kMsb - osc_[v].acc;
            step              = std::min(step, (to + inc[v] - 1u) / inc[v]);
        }
        bool rise[3];
        for (uint32_t v = 0; v < 3; ++v) {
            const uint32_t was = osc_[v].acc;
            const uint32_t end = was + inc[v] * step;
            osc_[v].acc        = end & SidOsc::kMask;
            rise[v]            = (~was & osc_[v].acc & SidOsc::kMsb) != 0;
            if (v != 2) continue;
            for (uint32_t n = ((end + SidOsc::kClock) >> 20) - ((was + SidOsc::kClock) >> 20); n != 0; --n) {
                osc_[v].shift(false);
            }
        }
        for (uint32_t v = 0; v < 3; ++v) {
            const uint32_t to = (v + 1u) % 3u;
            if (!rise[v] || (osc_[to].ctrl & chips::kSidSync) == 0) continue;
            if ((osc_[v].ctrl & chips::kSidSync) != 0 && rise[(v + 2u) % 3u]) continue;
            osc_[to].acc = 0;
        }
        left -= static_cast<int32_t>(step);
    }
}

uint8_t Sid::sid_read(uint32_t chip, uint8_t reg) {
    if (reg == 0x19 || reg == 0x1a) return 0xff; // потенциометры
    if (chip != 0 || reg < 0x1b || reg > 0x1c) return bus_;
    voice3_to(at());
    return reg == 0x1b ? static_cast<uint8_t>(osc_[2].wave(osc_[1].acc, (old_ & 1u) != 0) >> 4) : env3_.level();
}

void Sid::sid_write(uint32_t chip, uint8_t reg, uint8_t v) {
    bus_ = v;
    if (reg > 0x18 || regs_[chip][reg] == v) return;
    if (chip == 0 && reg < 0x15) {
        voice3_to(at());
        chips::SidOsc& o = osc_[reg / 7u];
        switch (reg % 7u) {
            case 0:
                o.freq = (o.freq & 0xff00u) | v;
                break;
            case 1:
                o.freq = (o.freq & 0x00ffu) | static_cast<uint32_t>(v) << 8;
                break;
            case 2:
                o.pw = (o.pw & 0xf00u) | v;
                break;
            case 3:
                o.pw = (o.pw & 0x0ffu) | (v & 15u) << 8;
                break;
            case 4:
                if (reg == 0x12 && ((o.ctrl ^ v) & chips::kSidGate) != 0) env3_.gate((v & chips::kSidGate) != 0);
                if ((v & chips::kSidTest) != 0) {
                    o.acc = 0;
                } else if ((o.ctrl & chips::kSidTest) != 0) {
                    o.shift(true);
                }
                o.ctrl = v;
                break;
            case 5:
                if (reg == 0x13) env3_.set_ad(v);
                break;
            default:
                if (reg == 0x14) env3_.set_sr(v);
                break;
        }
    }
    ++writes_;
    if (reg == 0x18) ++steps_;
    if (reg < 0x15 && reg % 7u == 4 && ((regs_[chip][reg] ^ v) & chips::kSidGate) != 0) gate_changed(chip, reg / 7u, (v & chips::kSidGate) != 0);
    regs_[chip][reg]      = v;
    const uint64_t now    = base_ + static_cast<uint64_t>(std::max<int32_t>(at(), 0));
    const uint32_t sample = sample_in_period(now, clock(), s0_, lim_);
    const auto into       = static_cast<uint32_t>(now - (s0_ + sample) * clock() / kLogRate);
    const uint8_t b[4]    = {kCmdSid, static_cast<uint8_t>(chip << 5 | reg), v, static_cast<uint8_t>(std::min<uint32_t>(into, 255u))};
    sink_->write(sink_->self, sample, b, sizeof(b));
}

// --- конец мелодии

// Кадров на ход огибающей: attack - scale 1, decay и release - 3.
uint32_t Sid::envelope_frames(uint8_t rate_code, uint32_t scale) const {
    static constexpr uint16_t kAttackMs[16] = {2, 8, 16, 24, 38, 56, 68, 80, 100, 250, 500, 800, 1000, 3000, 5000, 8000};
    return kAttackMs[rate_code & 15u] * scale * rate() / 1000u + 2u;
}

void Sid::gate_changed(uint32_t chip, uint32_t voice, bool on) {
    const uint8_t* const r = regs_[chip] + 7u * voice;
    uint32_t& ends         = ends_[chip][voice];
    if (on) {
        ends = frames_ + envelope_frames(r[5] >> 4, 1) + envelope_frames(r[5], 3);
    } else if (ends > frames_) {
        ends = frames_ + envelope_frames(r[6], 3);
    }
}

bool Sid::sounds(uint32_t chip, uint32_t voice) {
    const uint8_t* const r = regs_[chip] + 7u * voice;
    const uint8_t ctrl     = r[4];
    if ((ctrl & chips::kSidGate) != 0 && (r[6] >> 4) != 0) ends_[chip][voice] = std::max(ends_[chip][voice], frames_ + 1u);
    if ((ctrl & 0xf0u) == 0 || (ctrl & chips::kSidTest) != 0 || (r[0] | r[1]) == 0) return false;
    // Третий голос отключён от выхода и не в фильтре.
    if (voice == 2 && (regs_[chip][0x18] & 0x80u) != 0 && (regs_[chip][0x17] & 4u) == 0) return false;
    return ends_[chip][voice] > frames_;
}

// Раз в кадр: слышно ли мелодию по голосам, громкости и частым записям
// (цифра).
void Sid::listen() {
    constexpr uint32_t kDigiWrites = 60, kDigiSteps = 8;
    ++frames_;
    bool heard = writes_ > kDigiWrites || steps_ > kDigiSteps;
    writes_ = steps_ = 0;
    for (uint32_t c = 0; c < chips_; ++c) {
        bool any = false;
        for (uint32_t v = 0; v < 3; ++v) {
            any |= sounds(c, v);
        }
        heard |= any && (regs_[c][0x18] & 15u) != 0;
    }
    if (heard) heard_to_ = frames_;
}

// --- шина

uint32_t Sid::sid_at(uint16_t addr) const {
    for (uint32_t i = 1; i < chips_; ++i) {
        if ((addr & 0xffe0u) == extra_[i - 1u]) return i;
    }
    return addr < 0xd800 ? 0 : kMaxChips;
}

uint8_t Sid::read(void* self, uint16_t addr) {
    Sid& s = *static_cast<Sid*>(self);
    if (addr < 0xd400) return s.vic_read(addr & 0x3fu);
    if ((addr & 0xfe00u) == 0xdc00) {
        Cia& cia        = s.cia_[addr >> 8 & 1u];
        const uint8_t v = cia.read(addr & 15u, s.at());
        if ((addr & 15u) == kIcr) {
            // Линия отпущена: следующий запрос - новый фронт, даже сразу. Фронт
            // до чтения процессор уже запомнил.
            if ((addr & 0x100u) != 0) {
                s.nmi_edge_ |= (v & 0x80u) != 0 && !s.nmi_;
                s.nmi_       = false;
            }
            s.reschedule();
        }
        return v;
    }
    const uint32_t chip = s.sid_at(addr);
    return chip < s.chips_ ? s.sid_read(chip, addr & 31u) : 0xff;
}

void Sid::write(void* self, uint16_t addr, uint8_t v) {
    Sid& s = *static_cast<Sid*>(self);
    if (addr < 2) {
        s.bank();
    } else if (addr < 0xd400) {
        s.vic_write(addr & 0x3fu, v);
    } else if ((addr & 0xfe00u) == 0xdc00) {
        s.cia_[addr >> 8 & 1u].write(addr & 15u, v, s.at());
        if ((addr & 15u) > 3) s.reschedule();
    } else if (const uint32_t chip = s.sid_at(addr); chip < s.chips_) {
        s.sid_write(chip, addr & 31u, v);
    }
}

// --- ход машины

// Подпрограмма вернулась.
void Sid::returned() {
    if (mode_ == Mode::Play) {
        mem_[1] = saved_port_;
        cpu_.s  = saved_s_;
        bank();
    } else if (play_ == 0) {
        cpu_.p &= static_cast<uint8_t>(~cpu::M6502::kI);
    }
    mode_ = Mode::Idle;
}

void Sid::enter_play() {
    cia_[0].read(kIcr, static_cast<int32_t>(cpu_.t));
    vic_flags_  = 0;
    saved_port_ = mem_[1];
    saved_s_    = cpu_.s;
    mem_[1]     = port_for(play_);
    bank();
    cpu_.p |= cpu::M6502::kI;
    cpu_.call(play_);
    mode_ = Mode::Play;
}

void Sid::frame(const CmdSink& sink) {
    sink_ = &sink;
    s0_   = base_ * kLogRate / clock();
    lim_  = period_samples();
    run_to(static_cast<int32_t>(frame_));
    end_frame();
}

uint32_t Sid::part(const CmdSink& sink) {
    const uint32_t end = (part_ + 1u) * frame_ / kParts;
    sink_              = &sink;
    s0_                = (base_ + part_ * frame_ / kParts) * kLogRate / clock();
    lim_               = static_cast<uint32_t>((base_ + end) * kLogRate / clock() - s0_);
    run_to(static_cast<int32_t>(end));
    if (++part_ == kParts) {
        part_ = 0;
        end_frame();
    }
    return lim_;
}

void Sid::run_to(int32_t end) {
    if (regs_[0][0x18] == 0 && base_ == 0 && part_ == 0) {
        for (uint32_t i = 0; i < chips_; ++i) {
            sid_write(i, 0x18, 0x0f);
        }
    }
    for (;;) {
        const auto now = static_cast<int32_t>(cpu_.t);
        cia_[0].sync(now);
        cia_[1].sync(now);
        raster_sync(now);
        if (now >= end) break;
        if (badline_at_ <= now) {
            // Команда, перешедшая начало стоянки, доиграет свои такты после неё.
            next_badline(badline_at_);
            cpu_.t = static_cast<uint32_t>(now + kBadEnd - kBadFirst);
            continue;
        }
        if (!cia_[1].pending()) nmi_ = false;
        // Вставший на KIL процессор NMI не берёт.
        if (cpu_.jammed) nmi_edge_ = false;
        const int32_t nmi_at = nmi_ || cpu_.jammed ? Cia::kNever : cia_[1].due() + kCiaLatency;
        if (nmi_edge_ || nmi_at <= now) {
            nmi_      = !nmi_edge_;
            nmi_edge_ = false;
            cpu_.nmi();
            continue;
        }
        const int32_t irq_at = std::min(cia_[0].due() + kCiaLatency, raster_due() + kVicLatency);
        const bool irq       = irq_at <= now;
        if (cpu_.pc == kStop) {
            if (mode_ != Mode::Idle) returned();
            if (irq && play_ != 0) enter_play();
        }
        cpu_.irq_line      = irq && play_ == 0;
        const int32_t stop = std::min({irq ? Cia::kNever : irq_at, nmi_at, badline_at_, end});
        const bool taken   = cpu_.irq_line && (cpu_.p & cpu::M6502::kI) == 0;
        if (cpu_.pc == kStop && !taken) {
            cpu_.t = static_cast<uint32_t>(stop);
        } else {
            cpu_.run(static_cast<uint32_t>(stop));
        }
    }
}

void Sid::end_frame() {
    const auto end = static_cast<int32_t>(frame_);
    voice3_to(end);
    voice3_at_ -= end;
    cia_[0].rebase(end);
    cia_[1].rebase(end);
    if (raster_at_ != Cia::kNever) raster_at_ -= end;
    raised_ -= end;
    base_   += frame_;
    cpu_.t  -= frame_;
    next_badline(-1);
    listen();
}

} // namespace soundsinth::chiptune
