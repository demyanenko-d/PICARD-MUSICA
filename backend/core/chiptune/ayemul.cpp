// SPDX-License-Identifier: MIT
#include "core/chiptune/ayemul.h"

#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "util/le_bytes.h"
#include "core/chiptune/ay_tables.h"
#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader   = 0x14;
constexpr uint32_t kIntTicks = 24;
// Заголовок ZXAYEMUL: смещения от самих полей (ptr) на автора и таблицу
// песен; число песен - 1 и первая песня.
constexpr uint32_t kHdrPlayer    = 0x09;
constexpr uint32_t kHdrAuthor    = 0x0c;
constexpr uint32_t kHdrLastSong  = 0x10;
constexpr uint32_t kHdrFirstSong = 0x11;
constexpr uint32_t kHdrSongs     = 0x12;
// Данные песни: длина в кадрах, значение регистров, смещения на точки входа
// и на блоки.
constexpr uint32_t kSongLength = 4;
constexpr uint32_t kSongFade   = 6;
constexpr uint32_t kSongRegs   = 8;
constexpr uint32_t kSongPoints = 10;
constexpr uint32_t kSongBlocks = 12;
constexpr uint32_t kSongBytes  = 14;
// Точки входа: SP, INIT, PLAY.
constexpr uint32_t kPointSp   = 0;
constexpr uint32_t kPointInit = 2;
constexpr uint32_t kPointPlay = 4;
// Порты AY Spectrum: выбор регистра и запись по разрядам 15, 14 и 1.
constexpr uint16_t kAyPortMask = 0xc002;
constexpr uint16_t kAySelect   = 0xc000;
constexpr uint16_t kAyWrite    = 0x8000;
// SAA1099 (SAM Coupe): порт 0xFF, разряд 8 - адрес.
constexpr uint16_t kSaaPortMask = 0xfeff;
constexpr uint16_t kSaaPort     = 0x00ff;
constexpr uint16_t kSaaAddress  = 0x0100;
// CPC: AY через PPI - данные в порт A (0xF4xx), функция в порт C (0xF6xx).
constexpr uint16_t kPpiData     = 0xf400;
constexpr uint16_t kPpiControl  = 0xf600;
constexpr uint8_t kPpiFunction  = 0xc0;
constexpr uint8_t kPpiSelectReg = 0xc0;
constexpr uint8_t kPpiWriteReg  = 0x80;
constexpr uint8_t kBeeperBit    = 0x10;

constexpr uint8_t kPlayerDual = 16;

using util::be16;

} // namespace

bool AyEmul::sniff(const uint8_t* d, uint32_t size) {
    return size >= kHeader && std::memcmp(d, "ZXAY", 4) == 0 && std::memcmp(d + 4, "EMUL", 4) == 0;
}

bool AyEmul::dual(const uint8_t* d, uint32_t song) {
    return d[kHdrPlayer] == kPlayerDual && (song | 1u) <= d[kHdrLastSong];
}

const uint8_t* AyEmul::ptr(uint32_t at, uint32_t need) const {
    if (at + 2 > size_) return nullptr;
    const int32_t to = static_cast<int32_t>(at) + static_cast<int16_t>(be16(d_ + at));
    if (to < 0 || static_cast<uint32_t>(to) + need > size_) return nullptr;
    return d_ + to;
}

SOUNDSINTH_COLD bool AyEmul::open(const uint8_t* d, uint32_t size, uint8_t* mem, int32_t pick) {
    new (this) AyEmul();
    d_    = d;
    size_ = size;
    if (!sniff(d, size)) return false;
    songs_               = d[kHdrLastSong] + 1u;
    const uint32_t song  = pick >= 0 && static_cast<uint32_t>(pick) < songs_ ? static_cast<uint32_t>(pick)
                           : d[kHdrFirstSong] <= d[kHdrLastSong]             ? d[kHdrFirstSong]
                                                                             : 0u;
    song_                = song;
    author_              = ptr(kHdrAuthor, 1);
    const uint8_t* table = ptr(kHdrSongs, 4 * songs_);
    if (table == nullptr) return false;
    const uint32_t entry = static_cast<uint32_t>(table - d) + 4 * song;
    title_               = ptr(entry, 1);
    const uint8_t* md    = ptr(entry + 2, kSongBytes);
    if (md == nullptr) return false;
    const uint32_t md_at = static_cast<uint32_t>(md - d);
    const uint8_t* pt    = ptr(md_at + kSongPoints, 6);
    const uint8_t* bl    = ptr(md_at + kSongBlocks, 2);
    if (pt == nullptr || bl == nullptr) return false;
    length_ = be16(md + kSongLength) != 0 ? be16(md + kSongLength) : kDefaultFrames;
    fade_   = be16(md + kSongFade);

    std::memset(mem, 0xc9, 0x100);
    std::memset(mem + 0x100, 0xff, 0x3f00);
    std::memset(mem + 0x4000, 0x00, 0xc000);
    mem[0x38]           = 0xfb; // EI; RET
    const uint32_t play = be16(pt + kPointPlay);
    uint32_t init       = be16(pt + kPointInit);
    if (init == 0) init = be16(bl);
    const uint8_t init_lo = static_cast<uint8_t>(init), init_hi = static_cast<uint8_t>(init >> 8);
    const uint8_t play_lo = static_cast<uint8_t>(play), play_hi = static_cast<uint8_t>(play >> 8);
    const uint8_t im1[] = {
        0xf3,                   // DI
        0xcd, init_lo, init_hi, // CALL init
        0xed, 0x56,             // IM 1
        0xfb,                   // EI
        0x76,                   // HALT
        0xcd, play_lo, play_hi, // CALL play
        0x18, 0xf7,             // JR на EI
    };
    const uint8_t im2[] = {
        0xf3,                   // DI
        0xcd, init_lo, init_hi, // CALL init
        0xed, 0x5e,             // IM 2
        0xfb,                   // EI
        0x76,                   // HALT
        0x18, 0xfa,             // JR на EI
    };
    if (play != 0) {
        std::memcpy(mem, im1, sizeof(im1));
    } else {
        std::memcpy(mem, im2, sizeof(im2));
    }
    // Блоки до записи с адресом 0; данные вне файла - блок пропускается,
    // хвост за файлом и за 0xFFFF отрезается.
    for (uint32_t at = static_cast<uint32_t>(bl - d);; at += 6) {
        if (at + 2 > size) return false;
        const uint32_t addr = be16(d + at);
        if (addr == 0) break;
        if (at + 6 > size) return false;
        const uint8_t* src = ptr(at + 4, 0);
        if (src == nullptr || src >= d + size) continue;
        uint32_t n          = be16(d + at + 2);
        const uint32_t left = static_cast<uint32_t>(d + size - src);
        n                   = n < left ? n : left;
        n                   = n < 0x10000 - addr ? n : 0x10000 - addr;
        std::memcpy(mem + addr, src, n);
    }

    for (uint32_t p = 0; p < cpu::Z80::kPages; ++p) {
        cpu_.rd[p] = cpu_.wr[p] = mem + p * (1u << cpu::Z80::kPageBits);
    }
    cpu_.bus = {this, &AyEmul::in, &AyEmul::out, nullptr};
    cpu_.reset();
    const uint32_t rv = be16(md + kSongRegs);
    const uint8_t rh = static_cast<uint8_t>(rv >> 8), rl = static_cast<uint8_t>(rv);
    cpu_.a = cpu_.b = cpu_.d = cpu_.h = cpu_.a2 = cpu_.b2 = cpu_.d2 = cpu_.h2 = rh;
    cpu_.f = cpu_.c = cpu_.e = cpu_.l = cpu_.f2 = cpu_.c2 = cpu_.e2 = cpu_.l2 = rl;
    cpu_.ix = cpu_.iy = static_cast<uint16_t>(rv);
    cpu_.i            = 0; // I = 0, R - младший байт значения регистров, как у ZXTune
    cpu_.r            = rl;
    cpu_.sp           = static_cast<uint16_t>(be16(pt + kPointSp));
    cpu_.pc           = 0;
    return true;
}

void AyEmul::frame(const AySink& sink) {
    sink_  = &sink;
    cpu_.t = cpu_.t >= ticks_ ? cpu_.t - ticks_ : 0u;
    cpu_.interrupt(kIntTicks);
    cpu_.run(ticks_);
    rem_ = (rem_ + ticks_ * kSampleMul) % kSampleDiv;
    ++frame_;
}

// Переключение - в приёмник: отсчёт кадра и фаза в 1/32 отсчёта (регистр),
// уровень (значение).
SOUNDSINTH_HOT_SWAP("z80.ay") // окно Z80: работает только у трека .ay
void AyEmul::beeper(bool level) {
    if (level == beep_level_) return;
    beep_level_ = level;
    ++beep_toggles_;
    if (!beep_on_) return;
    const uint32_t x = sample_pos();
    sink_->write(sink_->self, x / kSampleDiv, 2, static_cast<uint8_t>((x % kSampleDiv) * 32u / kSampleDiv), level ? 1u : 0u);
}

// true - выбран настоящий регистр AY: по этому CPC опознаётся записью через PPI.
bool AyEmul::select_reg(uint8_t reg) {
    if (reg >= 0xfe && !cpc_) {
        ts_       = reg == 0xfe ? 1u : 0u;
        ts_used_ |= ts_ != 0;
        return true;
    }
    reg_[ts_] = reg;
    return reg < 14;
}

// true - значение ушло в настоящий регистр AY.
bool AyEmul::write_reg(uint8_t v) {
    const uint8_t r = reg_[ts_];
    if (r >= 14) return false;
    regs_[ts_][r] = v;
    ay_used_      = true;
    // Фаза записи в 1/32 отсчёта - в разрядах 8-12 номера чипа.
    const uint32_t x = sample_pos();
    sink_->write(sink_->self, x / kSampleDiv, (ts_ != 0 ? 3u : 0u) | ((x % kSampleDiv) * 32u / kSampleDiv) << 8, r, v);
    return true;
}

SOUNDSINTH_HOT_SWAP("z80.ay") // окно Z80: работает только у трека .ay
uint32_t AyEmul::sample() const {
    return sample_pos() / kSampleDiv;
}

uint8_t AyEmul::in(void* self, uint16_t port) {
    const auto* me = static_cast<AyEmul*>(self);
    if (me->cpc_ || (port & kAyPortMask) != kAySelect) return 0xff;
    const uint8_t r = me->reg_[me->ts_];
    return r < 14 ? me->regs_[me->ts_][r] : 0xff;
}

// Сперва SAA1099, затем порты CPC, пока CPC не опознан: сработавшая запись
// через PPI включает режим CPC насовсем. Иначе - порты Spectrum.
SOUNDSINTH_HOT_SWAP("z80.ay") // окно Z80: работает только у трека .ay
void AyEmul::out(void* self, uint16_t port, uint8_t v) {
    auto* me = static_cast<AyEmul*>(self);
    if ((port & kSaaPortMask) == kSaaPort) {
        if ((port & kSaaAddress) != 0) {
            me->saa_reg_ = v & 0x1f;
            // Запись адреса 24/25 - внешний такт огибающей: отдельная команда
            // "только адрес". Данные дальше - "только данные", без второго такта.
            if ((me->saa_reg_ & 0x1eu) == 0x18u) {
                me->saa_used_ = true;
                me->sink_->write(me->sink_->self, me->sample(), 1, static_cast<uint8_t>(vgm::fmt::kSaaAddressOnly | me->saa_reg_), 0);
            }
        } else {
            me->saa_used_ = true;
            me->sink_->write(me->sink_->self, me->sample(), 1, static_cast<uint8_t>(vgm::fmt::kSaaDataOnly | me->saa_reg_), v);
        }
        return;
    }
    bool cpc_hit = false;
    if ((port & 0xff00) == kPpiData) {
        me->cpc_data_ = v;
    } else if ((port & 0xff00) == kPpiControl) {
        const uint8_t sel = v & kPpiFunction;
        if (me->cpc_selector_ == 0) {
            me->cpc_selector_ = sel;
        } else if (sel == 0) {
            if (me->cpc_selector_ == kPpiSelectReg) cpc_hit = me->select_reg(me->cpc_data_);
            if (me->cpc_selector_ == kPpiWriteReg) cpc_hit = me->write_reg(me->cpc_data_);
            me->cpc_selector_ = 0;
        }
    }
    if (me->cpc_ || cpc_hit) {
        me->cpc_ = true;
        return;
    }
    if ((port & kAyPortMask) == kAySelect) {
        me->select_reg(v);
    } else if ((port & kAyPortMask) == kAyWrite) {
        me->write_reg(v);
    } else if ((port & 1u) == 0) {
        me->beeper((v & kBeeperBit) != 0);
    }
}

void AyEmul::text(bool author, char* out, uint32_t cap) const {
    clean_text(author ? author_ : title_, d_ + size_, out, cap);
}

} // namespace soundsinth::chiptune
