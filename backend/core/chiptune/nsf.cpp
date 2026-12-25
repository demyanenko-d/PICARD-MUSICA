// SPDX-License-Identifier: MIT
#include "core/chiptune/nsf.h"

#include <cstring>
#include <new>

#include "util/le_bytes.h"
#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

using namespace vgm::fmt;

constexpr uint32_t kHeader  = 0x80;
constexpr uint32_t kBank    = 0x1000;
constexpr uint16_t kStop    = 0x5fe0; // адрес возврата INIT и PLAY
constexpr uint32_t kNtscUs  = 16639;
constexpr uint32_t kPalUs   = 19997;
constexpr uint32_t kFdsSlot = 2; // первое окно 8000 после двух окон FDS
// INIT, не вернувшийся за столько периодов, прерывается вызовами PLAY.
constexpr uint32_t kInitPeriods = 60;
constexpr uint64_t kForever     = ~uint64_t{0};
// Регистры APU, где повтор значения ничего не меняет: громкости, младшие
// разряды периодов, шум, период, адрес и длина DMC.
constexpr uint32_t kPureRegs = 0x000d5555u;
// Счётчик длины: полукадров по 1/120 с по старшим 5 разрядам регистра.
constexpr uint8_t kLength[32] = {10, 254, 20, 2, 40, 4, 80, 6, 160, 8, 60, 10, 14, 12, 26, 14, 12, 16, 24, 18, 48, 20, 96, 22, 192, 24, 72, 26, 16, 28, 32, 30};
constexpr uint16_t kDmcNtsc[16] = {428, 380, 340, 320, 286, 254, 226, 214, 190, 160, 142, 128, 106, 84, 72, 54};

void text(char (&out)[Nsf::kTextBytes], const uint8_t* s, uint32_t n) {
    uint32_t k = 0;
    for (; k < n && k + 1u < Nsf::kTextBytes && s[k] != 0; ++k) {
        out[k] = static_cast<char>(s[k]);
    }
    out[k] = '\0';
}

// Строка номер index из строк с нулём в конце подряд; за последней - пусто.
void text_at(char (&out)[Nsf::kTextBytes], const uint8_t* s, uint32_t n, uint32_t index) {
    uint32_t at = 0;
    for (; index != 0 && at < n; ++at) {
        if (s[at] == 0) --index;
    }
    text(out, s + at, n - at);
}

} // namespace

bool Nsf::sniff(const uint8_t* d, uint32_t size) {
    return size >= 5 && (std::memcmp(d, "NESM\x1a", 5) == 0 || std::memcmp(d, "NSFE", 4) == 0);
}

bool Nsf::header(const uint8_t* d, uint32_t size) {
    if (d[1] == 'S') return chunks(d + 4, size - 4u);
    if (size <= kHeader) return false;
    songs_   = d[6];
    start_   = d[7] != 0 ? d[7] - 1u : 0u;
    load_    = util::le16(d + 0x08);
    init_    = util::le16(d + 0x0a);
    play_    = util::le16(d + 0x0c);
    ntsc_us_ = util::le16(d + 0x6e);
    pal_us_  = util::le16(d + 0x78);
    pal_     = (d[0x7a] & 3u) == 1u;
    ext_     = d[0x7b];
    std::memcpy(banks_, d + 0x70, sizeof(banks_));
    text(name_, d + 0x0e, 32);
    text(author_, d + 0x2e, 32);
    prog_       = d + kHeader;
    prog_bytes_ = size - kHeader;
    // NSF2: длина программы, за ней - куски NSFe.
    const uint32_t n = d[0x7d] | d[0x7e] << 8 | static_cast<uint32_t>(d[0x7f]) << 16;
    if (n != 0 && n < prog_bytes_) {
        prog_bytes_ = n;
        chunks(prog_ + n, size - kHeader - n);
    }
    return true;
}

// Куски NSFe: длина, вид, данные.
bool Nsf::chunks(const uint8_t* d, uint32_t size) {
    while (size >= 8) {
        const uint32_t n    = util::le32(d);
        const uint8_t* id   = d + 4;
        const uint8_t* body = d + 8;
        if (n > size - 8u) return false;
        auto is = [id](const char* name) { return std::memcmp(id, name, 4) == 0; };
        if (is("NEND")) return true;
        if (is("INFO") && n >= 8) {
            load_  = util::le16(body);
            init_  = util::le16(body + 2);
            play_  = util::le16(body + 4);
            pal_   = (body[6] & 3u) == 1u;
            ext_   = body[7];
            songs_ = n > 8 ? body[8] : 1u;
            start_ = n > 9 ? body[9] : 0u;
        } else if (is("DATA")) {
            prog_       = body;
            prog_bytes_ = n;
        } else if (is("BANK")) {
            std::memcpy(banks_, body, n < sizeof(banks_) ? n : sizeof(banks_));
        } else if (is("RATE") && n >= 2) {
            ntsc_us_ = util::le16(body);
            pal_us_  = n >= 4 ? util::le16(body + 2) : 0u;
        } else if (is("plst") && n != 0) {
            start_ = body[0]; // первая песня списка
        } else if (is("auth")) {
            text_at(name_, body, n, 0);
            text_at(author_, body, n, 1);
        } else if (is("tlbl")) {
            text_at(label_, body, n, song_);
        } else if (is("time") && n / 4u > song_) {
            const uint32_t ms = util::le32(body + 4u * song_);
            time_ms_          = ms < 0x80000000u ? ms : 0u; // отрицательное - длина по умолчанию
        }
        d    += 8u + n;
        size -= 8u + n;
    }
    return prog_ != nullptr;
}

bool Nsf::open(const uint8_t* d, uint32_t size, int32_t song) {
    new (this) Nsf();
    if (!sniff(d, size)) return false;
    // Номер песни нужен кускам time и tlbl: песня по умолчанию - вторым проходом.
    song_ = song >= 0 ? static_cast<uint32_t>(song) : 0u;
    if (!header(d, size)) return false;
    if (songs_ == 0) songs_ = 256;
    if (start_ >= songs_) start_ = 0;
    const uint32_t pick = song >= 0 && song_ < songs_ ? song_ : start_;
    if (pick != song_) {
        song_    = pick;
        time_ms_ = 0;
        header(d, size);
    }
    if (prog_ == nullptr || prog_bytes_ == 0 || load_ < ((ext_ & kFds) != 0 ? 0x6000u : 0x8000u)) return false;
    for (const uint8_t b : banks_) {
        banked_ |= b != 0;
    }
    const uint32_t us  = pal_ ? pal_us_ : ntsc_us_;
    const uint32_t use = us >= 1000 ? us : pal_ ? kPalUs : kNtscUs;
    period_            = static_cast<uint32_t>(static_cast<uint64_t>(use) * clock() / 1000000u);
    const uint64_t ms  = time_ms_ != 0 ? time_ms_ : kDefaultSecs * 1000u;
    periods_           = static_cast<uint32_t>(ms * clock() / (1000u * static_cast<uint64_t>(period_)));
    if (periods_ == 0) periods_ = 1;
    return true;
}

// Банк программы в окно 6000 + 4 КБ * slot; за концом программы - нули.
void Nsf::map(uint32_t slot, uint32_t bank) {
    // Окна FDS - ОЗУ: их содержимое программа меняет, поэтому копия - всегда.
    if (mapped_[slot] == bank + 1u && (ext_ & kFds) == 0) return;
    mapped_[slot]      = static_cast<uint16_t>(bank + 1u);
    uint8_t* const to  = mem_ + 0x6000 + slot * kBank;
    const uint32_t pad = load_ & (kBank - 1u);
    uint32_t skip      = bank == 0 ? pad : 0u;
    const uint32_t at  = bank * kBank + skip - pad;
    uint32_t n         = at < prog_bytes_ ? prog_bytes_ - at : 0u;
    if (n > kBank - skip) n = kBank - skip;
    std::memset(to, 0, skip);
    if (n != 0) std::memcpy(to + skip, prog_ + at, n);
    std::memset(to + skip + n, 0, kBank - skip - n);
}

void Nsf::start(uint8_t* mem) {
    mem_ = mem;
    std::memset(mem, 0, kMemBytes);
    if (banked_) {
        for (uint32_t i = 0; i < 8; ++i) {
            map(kFdsSlot + i, banks_[i]);
        }
        if ((ext_ & kFds) != 0) {
            map(0, banks_[6]);
            map(1, banks_[7]);
        }
    } else {
        const uint32_t room = kMemBytes - load_;
        std::memcpy(mem + load_, prog_, prog_bytes_ < room ? prog_bytes_ : room);
    }
    cpu_.mem        = mem;
    cpu_.io_first   = 0x40;
    cpu_.io_pages   = 0x20;
    cpu_.rom_first  = 0x80;
    cpu_.decimal    = false;
    cpu_.bus        = {this, &Nsf::read, &Nsf::write};
    cpu_.stop_pc    = kStop;
    cpu_.stop_idles = false;
    cpu_.reset();
}

void Nsf::enter_play() {
    if (!begun_) {
        begun_ = true;
        for (uint32_t r = 0; r < 0x14; ++r) {
            put(kCmdNes, static_cast<uint8_t>(r), 0);
        }
        put(kCmdNes, 0x15, 0x0f);
        put(kCmdNes, 0x17, 0x40);
        regs_[0x15] = 0x0f;
        if ((ext_ & kFds) != 0) put(kCmdNes, kNesFdsSpeed, 0xe8); // как после BIOS
        cpu_.a = static_cast<uint8_t>(song_);
        cpu_.x = pal_ ? 1 : 0;
        cpu_.call(init_);
        return;
    }
    if (cpu_.pc != kStop) {
        // PLAY длиннее периода: следующий - сразу за ним. INIT ещё идёт - ждать.
        late_ = inited_;
        if (nested_ || inited_ || ++wait_ < kInitPeriods) return;
        nested_ = true;
        saved_  = {cpu_.pc, cpu_.a, cpu_.x, cpu_.y, cpu_.s, cpu_.p};
    }
    cpu_.call(play_);
}

void Nsf::leave_play() {
    nested_ = false;
    cpu_.pc = saved_.pc;
    cpu_.a  = saved_.a;
    cpu_.x  = saved_.x;
    cpu_.y  = saved_.y;
    cpu_.s  = saved_.s;
    cpu_.p  = saved_.p;
}

void Nsf::frame(const CmdSink& sink) {
    sink_ = &sink;
    s0_   = base_ * kLogRate / clock();
    lim_  = period_samples();
    enter_play();
    while (cpu_.t < period_) {
        cpu_.run(period_);
        if (cpu_.pc != kStop) continue;
        if (nested_) {
            leave_play();
            continue;
        }
        inited_ = true;
        if (!late_) {
            cpu_.t = period_;
            break;
        }
        late_ = false;
        cpu_.call(play_);
    }
    base_  += period_;
    cpu_.t -= period_;
}

void Nsf::put(uint8_t cmd, uint8_t reg, uint8_t v) {
    const uint8_t b[3] = {cmd, reg, v};
    sink_->write(sink_->self, sample_in_period(now(), clock(), s0_, lim_), b, 3);
}

// Регистр 4000-4017. Счётчики длины и конец образца DMC - по времени записи:
// их видно чтением 4015.
void Nsf::apu(uint32_t reg, uint8_t v) {
    const bool same = regs_[reg] == v;
    regs_[reg]      = v;
    if (reg < 0x10 && (reg & 3u) == 3u) {
        const uint32_t ch = reg >> 2;
        // Останов счётчика: разряд 5 громкости, у треугольника - 7.
        const bool halt = (regs_[reg & 0x0cu] & (ch == 2 ? 0x80u : 0x20u)) != 0;
        if ((regs_[0x15] >> ch & 1u) != 0) length_[ch] = halt ? kForever : now() + kLength[v >> 3] * (clock() / 120u);
    } else if (reg == 0x15) {
        for (uint32_t ch = 0; ch < 4; ++ch) {
            if ((v >> ch & 1u) == 0) length_[ch] = 0;
        }
        if ((v & 0x10u) == 0) {
            dmc_ = 0;
        } else if (now() >= dmc_) {
            const uint32_t bits = (regs_[0x13] * 16u + 1u) * 8u;
            dmc_                = (regs_[0x10] & 0x40u) != 0 ? kForever : now() + bits * kDmcNtsc[regs_[0x10] & 15u];
        }
    }
    if (same && (kPureRegs >> reg & 1u) != 0) return;
    put(kCmdNes, static_cast<uint8_t>(reg), v);
}

uint8_t Nsf::status() const {
    uint8_t v = now() < dmc_ ? 0x10 : 0;
    for (uint32_t ch = 0; ch < 4; ++ch) {
        if (now() < length_[ch]) v = static_cast<uint8_t>(v | 1u << ch);
    }
    return v;
}

uint8_t Nsf::read(void* self, uint16_t addr) {
    const auto* me = static_cast<Nsf*>(self);
    if (addr == 0x4015) return me->status();
    if (addr >= 0x5000) return me->mem_[addr];
    // Волна FDS: 6 разрядов, старшие - шина.
    if ((addr & 0xffc0u) == 0x4040) return static_cast<uint8_t>(me->mem_[addr] | 0x40u);
    return 0x40;
}

void Nsf::write(void* self, uint16_t addr, uint8_t v) {
    auto* me       = static_cast<Nsf*>(self);
    const bool fds = (me->ext_ & kFds) != 0;
    if (addr < 0x4018) {
        me->apu(addr & 0x1fu, v);
    } else if (addr < 0x5000) {
        if (!fds) return;
        me->mem_[addr] = v & 0x3fu;
        if ((addr & 0xffc0u) == 0x4040) me->put(kCmdNes, static_cast<uint8_t>(0x40u | (addr & 0x3fu)), v);
        if (addr >= 0x4080 && addr <= 0x409e) me->put(kCmdNes, static_cast<uint8_t>(0x20u | (addr & 0x1fu)), v);
        if (addr == 0x4023) me->put(kCmdNes, 0x3f, v);
    } else if (addr < 0x6000) {
        me->mem_[addr] = v;
        if (addr >= 0x5ff8 || (fds && addr >= 0x5ff6)) me->map(addr - 0x5ff6u, v);
    } else {
        if (fds && addr < 0xe000) me->mem_[addr] = v;
        if ((me->ext_ & kVrc7) != 0) {
            if (addr == 0x9010) me->latch_ = v;
            if (addr == 0x9030) me->put(kCmdOpll, me->latch_, v);
        }
        if ((me->ext_ & k5b) != 0 && addr >= 0xc000) {
            if (addr < 0xe000) {
                me->latch_ = v & 0x0fu;
            } else {
                me->put(kCmdAy, me->latch_, v);
            }
        }
    }
}

} // namespace soundsinth::chiptune
