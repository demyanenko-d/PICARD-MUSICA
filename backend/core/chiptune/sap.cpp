// SPDX-License-Identifier: MIT
#include "core/chiptune/sap.h"

#include <cstring>

#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint16_t kStop = 0xd2ff; // адрес возврата вызовов: в нём процессор стоит
using namespace vgm::fmt;
constexpr uint32_t kInitSecs = 2; // INIT дольше - файл не играется
// POKEY: страница 0xD2xx, регистры по младшим 4 разрядам; разряд 4 - второй
// POKEY стерео. Звук - AUDF/AUDC 0-7, AUDCTL 8, STIMER 9, SKCTL 15; чтение -
// RANDOM 10.
constexpr uint16_t kPokeyPage   = 0xd200;
constexpr uint32_t kPokeySound  = 9; // регистры 0..8 - AUDF, AUDC, AUDCTL
constexpr uint32_t kPokeyStimer = 9;
constexpr uint32_t kPokeyRandom = 10;
constexpr uint32_t kPokeySkctl  = 15;
// ANTIC: VCOUNT и WSYNC; GTIA: PAL.
constexpr uint16_t kVcount = 0xd40b;
constexpr uint16_t kWsync  = 0xd40a;
constexpr uint16_t kPal    = 0xd014;
constexpr uint8_t kPalNtsc = 0x0f;
constexpr uint8_t kPalPal  = 0x01;
// Проигрыватель CMC (тип C): INIT с A = 0x70 - адрес музыки, с A = 0 -
// песня; PLAY - с player + 6.
constexpr uint32_t kCmcInit    = 3;
constexpr uint32_t kCmcPlay    = 6;
constexpr uint8_t kCmcSetMusic = 0x70;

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

bool Sap::call(uint16_t addr, uint8_t a, uint8_t x, uint8_t y, uint32_t budget) {
    cpu_.a = a;
    cpu_.x = x;
    cpu_.y = y;
    cpu_.call(addr);
    cpu_.run(cpu_.t + budget);
    return cpu_.pc == kStop && !cpu_.jammed;
}

bool Sap::open(const uint8_t* d, uint32_t size, uint8_t* mem, int32_t song) {
    *this = Sap();
    if (!sniff(d, size)) return false;
    mem_          = mem;
    uint32_t body = 0;
    std::memset(mem, 0, kMemBytes);
    if (!header(d, size, body) || !load(d, size, body)) return false;
    if (type_ != 'B' && type_ != 'C') return false;
    if (!have_player_ || (type_ == 'B' && !have_init_) || (type_ == 'C' && !have_music_)) return false;
    if (songs_ == 0 || songs_ > kMaxSongs) songs_ = 1;
    song_ = song >= 0 ? static_cast<uint32_t>(song) : defsong_;
    if (song_ >= songs_) song_ = 0;
    if (fastplay_ == 0 || fastplay_ > 32767) fastplay_ = frame_lines();
    period_ = fastplay_ * kLineCycles;

    cpu_.mem      = mem;
    cpu_.io_first = 0xd0;
    cpu_.io_pages = 5;
    cpu_.bus      = {this, &Sap::read, &Sap::write};
    cpu_.stop_pc  = kStop;
    cpu_.reset();
    const uint32_t budget = clock() * kInitSecs;
    const auto s          = static_cast<uint8_t>(song_);
    bool ok               = false;
    if (type_ == 'B') {
        ok = call(init_, s, s, s, budget);
    } else {
        ok = call(static_cast<uint16_t>(player_ + kCmcInit), kCmcSetMusic, static_cast<uint8_t>(music_), static_cast<uint8_t>(music_ >> 8), budget) &&
             call(static_cast<uint16_t>(player_ + kCmcInit), 0x00, s, 0, budget);
    }
    if (!ok) return false;
    cpu_.t            = 0;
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
    // PLAYER - каждый период, вернулся прошлый вызов или нет (как у ASAP):
    // проигрыватели под VBI ОС выходят через ПЗУ ОС, которого нет.
    cpu_.call(type_ == 'C' ? static_cast<uint16_t>(player_ + kCmcPlay) : player_);
    cpu_.run(period_);
    base_  += period_;
    cpu_.t  = cpu_.t > period_ ? cpu_.t - period_ : 0u;
    ++periods_done_;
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
        return 0xff; // IRQST, SKSTAT: прерываний и клавиш нет
    }
    if (addr == kVcount) return static_cast<uint8_t>(me->now() % (me->frame_lines() * kLineCycles) / kLineCycles >> 1);
    if (addr == kPal) return me->ntsc_ ? kPalNtsc : kPalPal;
    return 0xff;
}

void Sap::write(void* self, uint16_t addr, uint8_t v) {
    auto* me = static_cast<Sap*>(self);
    if ((addr & 0xff00u) == kPokeyPage) {
        const uint32_t reg = addr & 0x0fu;
        if (reg <= kPokeyStimer || reg == kPokeySkctl) me->emit(me->stereo_ ? (addr >> 4) & 1u : 0u, static_cast<uint8_t>(reg), v);
        return;
    }
    if (addr == kWsync) {
        // WSYNC: процессор ждёт конца строки.
        const auto pos = static_cast<uint32_t>(me->now() % kLineCycles);
        if (pos != 0) me->cpu_.t += kLineCycles - pos;
    }
}

} // namespace soundsinth::chiptune
