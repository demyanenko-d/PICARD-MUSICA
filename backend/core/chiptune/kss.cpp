// SPDX-License-Identifier: MIT
#include "core/chiptune/kss.h"

#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "util/le_bytes.h"

#include "core/vgm/vgm_format.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kIdle = 0xffff;
// Стек как у libkss: возврат kIdle в 0xF37A, выше HALT и JR $-2. Проигрыватели
// MSXplug ставят в 0xF37D перехват BDOS - возврат цел.
constexpr uint32_t kStack     = 0xf37a;
constexpr uint8_t kStackTop[] = {0xff, 0xff, 0x76, 0x18, 0xfe, 0x00};
constexpr uint32_t kPage      = 1u << cpu::Z80::kPageBits;
// Поля заголовка KSCC/KSSX; у KSSX за 0x10 - ещё kHdrExtra байт.
constexpr uint32_t kHdrLoad      = 0x04;
constexpr uint32_t kHdrSize      = 0x06;
constexpr uint32_t kHdrInit      = 0x08;
constexpr uint32_t kHdrPlay      = 0x0a;
constexpr uint32_t kHdrFirstBank = 0x0c;
constexpr uint32_t kHdrBanks     = 0x0d; // разряд 7 - банки по 8 КБ
constexpr uint32_t kHdrExtra     = 0x0e;
constexpr uint32_t kHdrFlags     = 0x0f;
constexpr uint32_t kHdrFirstSong = 0x18;
constexpr uint32_t kHeader       = 0x10;
constexpr uint8_t kBanks8k       = 0x80;
// Флаги: FM (OPLL), Sega; разряд 2 - режим ОЗУ у MSX и стерео Game Gear у
// Sega; MSX-AUDIO (Y8950).
constexpr uint8_t kFlagFm       = 0x01;
constexpr uint8_t kFlagSega     = 0x02;
constexpr uint8_t kFlagRam      = 0x04;
constexpr uint8_t kFlagMsxAudio = 0x08;
constexpr uint8_t kFlagPal      = 0x40;
// Запись в окно банка ПЗУ уходит на страницу за ОЗУ.
constexpr uint32_t kRomSink  = 65536;
constexpr uint32_t kTailBank = 65536 + 8192;
// SCC: окно 0x9800 и зеркало через разряд 13 адреса.
constexpr uint32_t kSccBase       = 0x9800;
constexpr uint32_t kSccMirrorMask = 0xdfff;
constexpr uint32_t kSccPlusBase   = 0xb800;
constexpr uint32_t kSccModeReg    = 0xbffe; // и 0xBFFF
// Подбор песни: звучит ли она в кадрах kProbeFrom..kProbeTo.
constexpr uint32_t kProbeFrom = Kss::kProbeFrames;
constexpr uint32_t kProbeTo   = 180;
// Песню не первую в подборе бросают раньше: ни разу не звучала к кадру
// kProbeSilent или молчит kProbeFaded кадров подряд.
constexpr uint32_t kProbeSilent = 60;
constexpr uint32_t kProbeFaded  = 90;
// Кадров, занятых процессором целиком, на весь подбор: у целых файлов до 180,
// больше - INIT испорченного файла не возвращается.
constexpr uint32_t kMaxBusyFrames = 600;
using namespace vgm::fmt;

using util::le16;

// Порядок подбора: k = 0 - preferred, дальше 0, 1, ... без preferred.
uint32_t song_order(uint32_t k, uint32_t preferred) {
    return k == 0 ? preferred : k - 1u + (k - 1u >= preferred ? 1u : 0u);
}

// Не пишет никуда: подбор песни.
void discard(void*, uint32_t, const uint8_t*, uint32_t) {}
const CmdSink kDiscard{nullptr, discard};

} // namespace

bool Kss::sniff(const uint8_t* d, uint32_t size) {
    return size >= 0x10 && (std::memcmp(d, "KSCC", 4) == 0 || std::memcmp(d, "KSSX", 4) == 0);
}

SOUNDSINTH_COLD bool Kss::open(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t song) {
    new (this) Kss();
    if (!sniff(d, size)) return false;
    d_                   = d;
    size_                = size;
    mem_                 = mem;
    const uint32_t extra = d[3] == 'X' ? d[kHdrExtra] : 0u;
    const uint32_t data  = kHeader + extra;
    if (data > size) return false;
    if (extra >= 0x0c) first_song_ = le16(d + kHdrFirstSong);
    const uint32_t load = le16(d + kHdrLoad), init = le16(d + kHdrInit);
    play_       = le16(d + kHdrPlay);
    first_bank_ = d[kHdrFirstBank];
    flags_      = d[kHdrFlags];
    sega_       = (flags_ & kFlagSega) != 0;
    pal_        = (flags_ & kFlagPal) != 0;
    bank_bytes_ = (d[kHdrBanks] & kBanks8k) != 0 ? 8192u : 16384u;
    uint32_t n  = le16(d + kHdrSize);
    n           = n < size - data ? n : size - data;
    n           = n < 0x10000 - load ? n : 0x10000 - load;

    // Загрузка по спецификации: 0x0000-0x3FFF - RET, BIOS WRTPSG и RDPSG,
    // начальные данные по адресу загрузки.
    std::memset(mem, 0xc9, 0x4000);
    std::memset(mem + 0x4000, 0, kMemBytes - 0x4000);
    static constexpr uint8_t kBios[]   = {0xd3, 0xa0, 0xf5, 0x7b, 0xd3, 0xa1, 0xf1, 0xc9, 0xd3, 0xa0, 0xdb, 0xa2, 0xc9};
    static constexpr uint8_t kVector[] = {0xc3, 0x01, 0x00, 0xc3, 0x09, 0x00};
    std::memcpy(mem + 0x01, kBios, sizeof(kBios));
    std::memcpy(mem + 0x93, kVector, sizeof(kVector));
    std::memcpy(mem + load, d + data, n);
    // Банки - сразу за начальными данными. Рипперы обрезают последний банк по
    // последнему байту; он добивается нулями, как у GME и libkss.
    banks_              = d + data + n;
    const uint32_t rest = size - data - n;
    const uint32_t full = rest / bank_bytes_, tail = rest % bank_bytes_;
    const uint32_t avail = full + (tail != 0 ? 1u : 0u);
    bank_count_          = (d[kHdrBanks] & 0x7fu) < avail ? d[kHdrBanks] & 0x7fu : avail;
    if (tail != 0 && full < bank_count_) {
        tail_bank_ = full;
        std::memcpy(mem + kTailBank, banks_ + full * bank_bytes_, tail);
    }

    for (uint32_t p = 0; p < cpu::Z80::kPages; ++p) {
        cpu_.rd[p] = cpu_.wr[p] = mem + p * kPage;
    }
    // 0x8000-0xBFFF: выбор банка и SCC у MSX; в режиме ОЗУ (флаг 4) без
    // банков там просто память.
    ram_mode_ = !sega_ && (flags_ & kFlagRam) != 0;
    cpu_.hook = sega_ || (ram_mode_ && bank_count_ == 0) ? 0u : 0x30u;
    cpu_.bus  = {this, &Kss::in, &Kss::out, &Kss::write};
    cpu_.reset();
    cpu_.stop_pc = kIdle;
    std::memcpy(mem + kStack, kStackTop, sizeof kStackTop);
    cpu_.sp = kStack;
    cpu_.a  = static_cast<uint8_t>(song);
    cpu_.pc = static_cast<uint16_t>(init);
    return true;
}

void Kss::frame(const CmdSink& sink) {
    sink_                = &sink;
    const uint32_t ticks = pal_ ? kPalTicks : kNtscTicks;
    cpu_.t               = cpu_.t >= ticks ? cpu_.t - ticks : 0u;
    // PLAY - с кадра 1 и только свободному процессору, как у GME.
    if (frame_ != 0 && (cpu_.pc == kIdle || cpu_.halted)) {
        // HALT - тоже конец работы, как у libkss (INIT с EI, HALT в цикле):
        // PLAY со стеком сначала.
        if (cpu_.halted) {
            cpu_.halted = false;
            cpu_.sp     = static_cast<uint16_t>(kStack + 2u);
        }
        // Адрес возврата 0xFFFF - туда же, куда пишет процессор, без
        // выбора банка и SCC.
        cpu_.sp = static_cast<uint16_t>(cpu_.sp - 2);
        for (uint32_t i = 0; i < 2; ++i) {
            const uint16_t a = static_cast<uint16_t>(cpu_.sp + i);
            uint8_t* w       = cpu_.wr[a >> cpu::Z80::kPageBits];
            if (w != nullptr) w[a & (kPage - 1u)] = 0xff;
        }
        cpu_.pc = static_cast<uint16_t>(play_);
    }
    cpu_.run(ticks);
    ++frame_;
}

// Фаза текущего такта кадра внутри его отсчёта журнала, в 1/32.
uint8_t Kss::phase_now() const {
    const uint32_t ticks = pal_ ? kPalTicks : kNtscTicks;
    const uint32_t at    = cpu_.t < ticks ? cpu_.t : ticks - 1u;
    return static_cast<uint8_t>(at * period_samples() % ticks * 32u / ticks);
}

void Kss::emit_bytes(const uint8_t* bytes, uint32_t n, Chip chip) {
    used_                |= chip;
    const uint32_t ticks  = pal_ ? kPalTicks : kNtscTicks;
    const uint32_t at     = cpu_.t < ticks ? cpu_.t : ticks - 1u;
    sink_->write(sink_->self, at * period_samples() / ticks, bytes, n);
}

void Kss::set_bank(uint32_t logical, uint32_t physical) {
    const uint32_t first = (logical != 0 && bank_bytes_ == 8192 ? 0xa000u : 0x8000u) >> cpu::Z80::kPageBits;
    const uint32_t bank  = physical - first_bank_;
    for (uint32_t i = 0; i < bank_bytes_ / kPage; ++i) {
        const uint32_t p = first + i;
        if (bank >= bank_count_) {
            cpu_.rd[p] = cpu_.wr[p] = mem_ + p * kPage; // номер вне банков - ОЗУ
        } else {
            const uint8_t* rom = bank == tail_bank_ ? mem_ + kTailBank : banks_ + bank * bank_bytes_;
            cpu_.rd[p]         = const_cast<uint8_t*>(rom + i * kPage);
            cpu_.wr[p]         = mem_ + kRomSink; // ПЗУ: запись в никуда
        }
    }
}

// SCC: 0x00-0x7F волны, 0x80-0x89 частоты, 0x8A-0x8E громкости, 0x8F
// включение каналов; 0x90-0x9F - зеркало 0x80-0x8F. Порты VGM K051649.
void Kss::scc(uint32_t off, uint8_t v) {
    if (off >= 0x90) off -= 0x10;
    scc_[off] = v;
    if (off < 0x80) {
        emit4(kCmdScc, 0, static_cast<uint8_t>(off), v, kScc);
    } else if (off < 0x8a) {
        emit4(kCmdScc, 1, static_cast<uint8_t>(off - 0x80), v, kScc);
    } else if (off < 0x8f) {
        emit4(kCmdScc, 2, static_cast<uint8_t>(off - 0x8a), v, kScc);
    } else {
        emit4(kCmdScc, 3, 0, v, kScc);
    }
}

// SCC+ с 0xB800: 0x00-0x9F волны пяти каналов (порт 4), 0xA0-0xAF частоты,
// громкости и включение - как 0x80-0x8F у SCC.
void Kss::scc_plus(uint32_t off, uint8_t v) {
    if (off < 0xa0) {
        emit4(kCmdScc, 4, static_cast<uint8_t>(off), v, kScc);
    } else {
        scc(off - 0x20, v);
    }
}

void Kss::write(void* self, uint16_t addr, uint8_t v) {
    auto* me = static_cast<Kss*>(self);
    // Банки 8 КБ - записью в 0x9000/0xB000 и в режиме ОЗУ (XZR), 16 КБ - только
    // портом 0xFE, как у libkss: копия блоком через окно не меняет банк.
    if ((addr == 0x9000 || addr == 0xb000) && me->bank_bytes_ == 8192) {
        me->set_bank(addr == 0xb000 ? 1u : 0u, v);
        return;
    }
    // В режиме ОЗУ SCC отвечает, только пока в окне банк ПЗУ.
    const uint32_t p = addr >> cpu::Z80::kPageBits;
    if (me->ram_mode_ && me->cpu_.rd[p] == me->mem_ + p * kPage) return;
    if (addr >= kSccModeReg) {
        me->scc_plus_ = (v & 0x20u) != 0;
        return;
    }
    if (me->scc_plus_ && addr >= kSccPlusBase && addr < kSccPlusBase + 0xb0) {
        me->scc_plus(addr - kSccPlusBase, v);
        return;
    }
    const uint32_t off = static_cast<uint32_t>((addr & kSccMirrorMask) - kSccBase);
    if (off < 0xa0) me->scc(off, v);
}

uint8_t Kss::in(void* self, uint16_t port) {
    const auto* me = static_cast<Kss*>(self);
    switch (port & 0xff) {
        case 0xa2:
            return me->ay_[me->ay_reg_];
        case 0xc0:
            // MSX-AUDIO: при записи в память ADPCM (регистр 7: REC и MEMDATA)
            // байт принят сразу - IRQ и BUF_RDY; иначе флагов нет.
            return (me->opl_[7] & 0x60u) == 0x60u ? 0x88 : 0x00;
        default:
            return 0xff;
    }
}

void Kss::out(void* self, uint16_t port, uint8_t v) {
    auto* me      = static_cast<Kss*>(self);
    const bool fm = (me->flags_ & kFlagFm) != 0;
    switch (port & 0xff) {
        case 0xa0:
            me->ay_reg_ = v & 0x0f;
            return;
        case 0xa1: {
            const uint8_t r = me->ay_reg_;
            if (r >= 14 || (r != 13 && me->ay_[r] == v && (me->used_ & kAy) != 0)) return;
            me->ay_[r] = v;
            if (vgm::fmt::ay_level_reg(r)) {
                me->emit4(vgm::fmt::kCmdAyPhase, r, v, me->phase_now(), kAy);
            } else {
                me->emit3(kCmdAy, r, v, kAy);
            }
            return;
        }
        case 0x06:
            if (me->gg()) me->emit2(kCmdGg, v, kSn);
            return;
        case 0x7e:
        case 0x7f:
            if (!me->sega_) return;
            if ((v & 0x80) != 0) me->sn_latch_ = static_cast<uint8_t>(v >> 4 & 7u);
            if ((me->sn_latch_ & 1u) != 0) me->sn_vol_[me->sn_latch_ >> 1] = v & 0x0f;
            me->emit2(kCmdSn, v, kSn);
            return;
        case 0x7c:
        case 0xf0:
            if (fm && (port & 0xff) == (me->sega_ ? 0xf0u : 0x7cu)) me->opll_reg_ = v;
            return;
        case 0x7d:
        case 0xf1:
            if (!fm || (port & 0xff) != (me->sega_ ? 0xf1u : 0x7du)) return;
            me->opll_[me->opll_reg_ & 0x3f] = v;
            me->emit3(kCmdOpll, me->opll_reg_, v, kOpll);
            return;
        case 0xc0:
            if (!me->sega_ && (me->flags_ & kFlagMsxAudio) != 0) me->opl_reg_ = v;
            return;
        case 0xc1:
            if (me->sega_ || (me->flags_ & kFlagMsxAudio) == 0) return;
            me->opl_[me->opl_reg_] = v;
            me->emit3(kCmdY8950, me->opl_reg_, v, kY8950);
            return;
        case 0xfe:
            me->set_bank(0, v);
            return;
        default:
            return;
    }
}

uint8_t Kss::flagged() const {
    const uint32_t fm = (flags_ & kFlagFm) != 0 ? static_cast<uint32_t>(kOpll) : 0u;
    if (sega_) return static_cast<uint8_t>(kSn | fm);
    return static_cast<uint8_t>(kAy | fm | ((flags_ & kFlagMsxAudio) != 0 ? static_cast<uint32_t>(kY8950) : 0u));
}

bool Kss::audible() const {
    for (uint32_t c = 0; c < 3; ++c) {
        const bool tone = (ay_[7] >> c & 1u) == 0, noise = (ay_[7] >> (c + 3) & 1u) == 0;
        if ((used_ & kAy) != 0 && (ay_[8 + c] & 0x1f) != 0 && (tone || noise)) return true;
    }
    for (uint32_t c = 0; c < 5; ++c) {
        if ((used_ & kScc) != 0 && (scc_[0x8f] >> c & 1u) != 0 && (scc_[0x8a + c] & 0x0f) != 0) return true;
    }
    for (uint32_t c = 0; c < 9; ++c) {
        if ((used_ & kOpll) != 0 && (opll_[0x20 + c] & 0x10) != 0) return true;
        if ((used_ & kY8950) != 0 && (opl_[0xb0 + c] & 0x20) != 0) return true;
    }
    for (uint32_t c = 0; c < 4; ++c) {
        if ((used_ & kSn) != 0 && sn_vol_[c] != 0x0f) return true;
    }
    return false;
}

// Песня: первая из списка (у KSSX - FirstTrack, затем 0, 1, ...), что
// звучит в кадрах 150-180; не нашлась - первая.
SOUNDSINTH_COLD bool Kss::open_auto(const uint8_t* d, uint32_t size, uint8_t* mem, util::ServiceFn service, void* user) {
    if (!open(d, size, mem, 0)) return false;
    const uint32_t preferred = first_song_;
    uint32_t busy            = 0;
    for (uint32_t k = 0; k < kTries && busy < kMaxBusyFrames; ++k) {
        const uint32_t song = song_order(k, preferred);
        if (song > 255 || !open(d, size, mem, song)) break;
        uint8_t at_probe = 0;
        uint32_t heard   = 0; // кадр после последнего звучащего
        for (uint32_t f = 0; f < kProbeTo; ++f) {
            if (service != nullptr) service(user);
            frame(kDiscard);
            if (f + 1u == kProbeFrames) at_probe = static_cast<uint8_t>(used_ | flagged());
            const bool sounds = audible();
            if (f >= kProbeFrom && sounds) {
                if (!reopen(d, size, mem, song)) return false;
                probe_chips_ = at_probe;
                probe_ready_ = true;
                return true;
            }
            if (cpu_.pc != kIdle && !cpu_.halted) ++busy;
            if (sounds) heard = f + 1u;
            if (k != 0 && f + 1u - heard >= (heard == 0 ? kProbeSilent : kProbeFaded)) break;
        }
    }
    return reopen(d, size, mem, preferred);
}

SOUNDSINTH_COLD bool Kss::reopen(const uint8_t* d, uint32_t size, uint8_t* mem, uint32_t song) {
    if (!open(d, size, mem, song)) return false;
    song_ = song;
    return true;
}

} // namespace soundsinth::chiptune
