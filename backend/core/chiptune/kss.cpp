// SPDX-License-Identifier: MIT
#include "core/chiptune/kss.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kIdle = 0xFFFF, kStack = 0xF380, kFrameSamples = 735, kPage = 1u << cpu::Z80::kPageBits;
constexpr uint8_t kCmdAy = 0xA0, kCmdScc = 0xD2, kCmdOpll = 0x51, kCmdY8950 = 0x5C, kCmdSn = 0x50, kCmdGg = 0x4F;

uint32_t le16(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | p[1] << 8);
}

// Не пишет никуда: подбор песни.
void discard(void*, uint32_t, const uint8_t*, uint32_t) {}
const KssSink kDiscard{nullptr, discard};

} // namespace

bool Kss::sniff(const uint8_t* d, uint32_t size) {
    return size >= 0x10 && (std::memcmp(d, "KSCC", 4) == 0 || std::memcmp(d, "KSSX", 4) == 0);
}

bool Kss::open(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t song) {
    *this = Kss();
    if (!sniff(d, size)) return false;
    d_                   = d;
    size_                = size;
    mem_                 = mem;
    const uint32_t extra = d[3] == 'X' ? d[0x0E] : 0u;
    const uint32_t data  = 0x10 + extra;
    if (data > size) return false;
    if (extra >= 0x0C) first_song_ = le16(d + 0x18);
    const uint32_t load = le16(d + 4), init = le16(d + 8);
    play_       = le16(d + 0x0A);
    first_bank_ = d[0x0C];
    flags_      = d[0x0F];
    sega_       = (flags_ & 0x02) != 0;
    bank_bytes_ = (d[0x0D] & 0x80) != 0 ? 8192u : 16384u;
    uint32_t n  = le16(d + 6);
    n           = n < size - data ? n : size - data;
    n           = n < 0x10000 - load ? n : 0x10000 - load;

    // Загрузка по спецификации: 0x0000-0x3FFF - RET, BIOS WRTPSG и RDPSG,
    // начальные данные по адресу загрузки.
    std::memset(mem, 0xC9, 0x4000);
    std::memset(mem + 0x4000, 0, kMemBytes - 0x4000);
    static constexpr uint8_t kBios[]   = {0xD3, 0xA0, 0xF5, 0x7B, 0xD3, 0xA1, 0xF1, 0xC9, 0xD3, 0xA0, 0xDB, 0xA2, 0xC9};
    static constexpr uint8_t kVector[] = {0xC3, 0x01, 0x00, 0xC3, 0x09, 0x00};
    std::memcpy(mem + 0x01, kBios, sizeof(kBios));
    std::memcpy(mem + 0x93, kVector, sizeof(kVector));
    std::memcpy(mem + load, d + data, n);
    // Банки - сразу за начальными данными; неполный последний не берётся.
    banks_               = d + data + n;
    const uint32_t avail = (size - data - n) / bank_bytes_;
    bank_count_          = (d[0x0D] & 0x7Fu) < avail ? d[0x0D] & 0x7Fu : avail;

    for (uint32_t p = 0; p < cpu::Z80::kPages; ++p) {
        cpu_.rd[p] = cpu_.wr[p] = mem + p * kPage;
    }
    // 0x8000-0xBFFF: выбор банка и SCC у MSX; в режиме ОЗУ (флаг 4) без
    // банков там просто память.
    ram_mode_ = !sega_ && (flags_ & 0x04) != 0;
    cpu_.hook = sega_ || (ram_mode_ && bank_count_ == 0) ? 0u : 0x30u;
    cpu_.bus  = {this, &Kss::in, &Kss::out, &Kss::write};
    cpu_.reset();
    cpu_.stop_pc    = kIdle;
    cpu_.sp         = kStack - 2;
    mem[kStack - 1] = 0xFF;
    mem[kStack - 2] = 0xFF;
    cpu_.a          = static_cast<uint8_t>(song);
    cpu_.pc         = static_cast<uint16_t>(init);
    return true;
}

void Kss::frame(const KssSink& sink) {
    sink_  = &sink;
    cpu_.t = cpu_.t >= kFrameTicks ? cpu_.t - kFrameTicks : 0u;
    // PLAY - с кадра 1 и только свободному процессору, как у GME.
    if (frame_ != 0 && cpu_.pc == kIdle) {
        // Адрес возврата 0xFFFF - туда же, куда пишет процессор, без
        // выбора банка и SCC.
        cpu_.sp = static_cast<uint16_t>(cpu_.sp - 2);
        for (uint32_t i = 0; i < 2; ++i) {
            const uint16_t a = static_cast<uint16_t>(cpu_.sp + i);
            uint8_t* w       = cpu_.wr[a >> cpu::Z80::kPageBits];
            if (w != nullptr) w[a & (kPage - 1u)] = 0xFF;
        }
        cpu_.pc = static_cast<uint16_t>(play_);
    }
    cpu_.run(kFrameTicks);
    ++frame_;
}

void Kss::emit(uint8_t a, uint8_t b, uint8_t c, uint8_t d, uint32_t n, Chip chip) {
    used_                  |= chip;
    const uint8_t bytes[4]  = {a, b, c, d};
    const uint32_t at       = cpu_.t < kFrameTicks ? cpu_.t : kFrameTicks - 1u;
    sink_->write(sink_->self, at * kFrameSamples / kFrameTicks, bytes, n);
}

void Kss::set_bank(uint32_t logical, uint32_t physical) {
    const uint32_t first = (logical != 0 && bank_bytes_ == 8192 ? 0xA000u : 0x8000u) >> cpu::Z80::kPageBits;
    const uint32_t bank  = physical - first_bank_;
    for (uint32_t i = 0; i < bank_bytes_ / kPage; ++i) {
        const uint32_t p = first + i;
        if (bank >= bank_count_) {
            cpu_.rd[p] = cpu_.wr[p] = mem_ + p * kPage; // номер вне банков - ОЗУ
        } else {
            cpu_.rd[p] = const_cast<uint8_t*>(banks_ + bank * bank_bytes_ + i * kPage);
            cpu_.wr[p] = mem_ + 65536; // ПЗУ: запись в никуда
        }
    }
}

// SCC: 0x00-0x7F волны, 0x80-0x89 частоты, 0x8A-0x8E громкости, 0x8F
// включение каналов; 0x90-0x9F - зеркало 0x80-0x8F. Порты VGM K051649.
void Kss::scc(uint32_t off, uint8_t v) {
    if (off >= 0x90) off -= 0x10;
    scc_[off] = v;
    if (off < 0x80) {
        emit(kCmdScc, 0, static_cast<uint8_t>(off), v, 4, kScc);
    } else if (off < 0x8A) {
        emit(kCmdScc, 1, static_cast<uint8_t>(off - 0x80), v, 4, kScc);
    } else if (off < 0x8F) {
        emit(kCmdScc, 2, static_cast<uint8_t>(off - 0x8A), v, 4, kScc);
    } else {
        emit(kCmdScc, 3, 0, v, 4, kScc);
    }
}

void Kss::write(void* self, uint16_t addr, uint8_t v) {
    auto* me = static_cast<Kss*>(self);
    if (addr == 0x9000 || addr == 0xB000) {
        me->set_bank(addr == 0xB000 ? 1u : 0u, v);
        return;
    }
    // В режиме ОЗУ SCC отвечает, только пока в окне банк ПЗУ.
    const uint32_t p = addr >> cpu::Z80::kPageBits;
    if (me->ram_mode_ && me->cpu_.rd[p] == me->mem_ + p * kPage) return;
    const uint32_t off = static_cast<uint32_t>((addr & 0xDFFF) - 0x9800);
    if (off < 0xA0) me->scc(off, v);
}

uint8_t Kss::in(void* self, uint16_t port) {
    const auto* me = static_cast<Kss*>(self);
    switch (port & 0xFF) {
        case 0xA2:
            return me->ay_[me->ay_reg_];
        case 0xC0:
            return 0x00; // MSX-AUDIO: не занят, флагов таймеров нет
        default:
            return 0xFF;
    }
}

void Kss::out(void* self, uint16_t port, uint8_t v) {
    auto* me      = static_cast<Kss*>(self);
    const bool fm = (me->flags_ & 0x01) != 0;
    switch (port & 0xFF) {
        case 0xA0:
            me->ay_reg_ = v & 0x0F;
            return;
        case 0xA1: {
            const uint8_t r = me->ay_reg_;
            if (r >= 14 || (r != 13 && me->ay_[r] == v && (me->used_ & kAy) != 0)) return;
            me->ay_[r] = v;
            me->emit(kCmdAy, r, v, 0, 3, kAy);
            return;
        }
        case 0x06:
            if (me->gg()) me->emit(kCmdGg, v, 0, 0, 2, kSn);
            return;
        case 0x7E:
        case 0x7F:
            if (!me->sega_) return;
            if ((v & 0x80) != 0) me->sn_latch_ = static_cast<uint8_t>(v >> 4 & 7u);
            if ((me->sn_latch_ & 1u) != 0) me->sn_vol_[me->sn_latch_ >> 1] = v & 0x0F;
            me->emit(kCmdSn, v, 0, 0, 2, kSn);
            return;
        case 0x7C:
        case 0xF0:
            if (fm && me->sega_ == ((port & 0xFF) == 0xF0)) me->opll_reg_ = v;
            return;
        case 0x7D:
        case 0xF1:
            if (!fm || me->sega_ != ((port & 0xFF) == 0xF1)) return;
            me->opll_[me->opll_reg_ & 0x3F] = v;
            me->emit(kCmdOpll, me->opll_reg_, v, 0, 3, kOpll);
            return;
        case 0xC0:
            if (!me->sega_ && (me->flags_ & 0x08) != 0) me->opl_reg_ = v;
            return;
        case 0xC1:
            if (me->sega_ || (me->flags_ & 0x08) == 0) return;
            me->opl_[me->opl_reg_] = v;
            me->emit(kCmdY8950, me->opl_reg_, v, 0, 3, kY8950);
            return;
        case 0xFE:
            me->set_bank(0, v);
            return;
        default:
            return;
    }
}

uint8_t Kss::flagged() const {
    const uint32_t fm = (flags_ & 0x01) != 0 ? static_cast<uint32_t>(kOpll) : 0u;
    if (sega_) return static_cast<uint8_t>(kSn | fm);
    return static_cast<uint8_t>(kAy | fm | ((flags_ & 0x08) != 0 ? static_cast<uint32_t>(kY8950) : 0u));
}

bool Kss::audible() const {
    for (uint32_t c = 0; c < 3; ++c) {
        const bool tone = (ay_[7] >> c & 1u) == 0, noise = (ay_[7] >> (c + 3) & 1u) == 0;
        if ((used_ & kAy) != 0 && (ay_[8 + c] & 0x1F) != 0 && (tone || noise)) return true;
    }
    for (uint32_t c = 0; c < 5; ++c) {
        if ((used_ & kScc) != 0 && (scc_[0x8F] >> c & 1u) != 0 && (scc_[0x8A + c] & 0x0F) != 0) return true;
    }
    for (uint32_t c = 0; c < 9; ++c) {
        if ((used_ & kOpll) != 0 && (opll_[0x20 + c] & 0x10) != 0) return true;
        if ((used_ & kY8950) != 0 && (opl_[0xB0 + c] & 0x20) != 0) return true;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        if ((used_ & kSn) != 0 && sn_vol_[c] != 0x0F) return true;
    }
    return false;
}

// Песня: первая из списка (у KSSX - FirstTrack, затем 0, 1, ...), что
// звучит в кадрах 150-180; не нашлась - первая.
bool Kss::open_auto(const uint8_t* d, uint32_t size, uint8_t* mem, void (*service)(void*), void* user) {
    if (!open(d, size, mem, 0)) return false;
    const uint32_t preferred = first_song_;
    for (uint32_t k = 0; k < kTries; ++k) {
        const uint32_t song = k == 0 ? preferred : k - 1u + (k - 1u >= preferred ? 1u : 0u);
        if (song > 255 || !open(d, size, mem, song)) break;
        for (uint32_t f = 0; f < 180; ++f) {
            if (service != nullptr) service(user);
            frame(kDiscard);
            if (f >= 150 && audible()) return reopen(d, size, mem, song);
        }
    }
    return reopen(d, size, mem, preferred);
}

bool Kss::reopen(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t song) {
    if (!open(d, size, mem, song)) return false;
    song_ = song;
    return true;
}

} // namespace soundsinth::chiptune
