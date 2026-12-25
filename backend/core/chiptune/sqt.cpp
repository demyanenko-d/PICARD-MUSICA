// SPDX-License-Identifier: MIT
#include "core/chiptune/sqt.h"

#include <iterator>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader   = 12;
constexpr uint32_t kMinSize  = 256;
constexpr uint32_t kMaxSize  = 0x3600;
constexpr uint32_t kSample   = 98;
constexpr uint32_t kOrnament = 34;
constexpr uint32_t kEntry    = 7; // позиция: каналы C, B, A и темп

using util::le16;

// Виды команд ячейки.
enum class Cmd : uint8_t { Envelope, Gliss, Attenuation, GlobalAttenuation, AttenuationAddon, GlobalAttenuationAddon };

// Транспонирование канала по старшей тетраде байта позиции: 0..8 вверх,
// 9..15 - вниз на 1..7.
int32_t transposition(uint32_t nibble) {
    return nibble < 9 ? static_cast<int32_t>(nibble) : 8 - static_cast<int32_t>(nibble);
}

} // namespace

// Ячейка потока: включение (сэмпл - да, пауза - нет), нота, сэмпл, орнамент,
// темп строки (эффект 5) и команды. Прибавка темпа копится, прочие команды
// заменяют прежнюю того же вида на её месте.
struct Sqt::Cell {
    struct Command {
        Cmd type;
        int32_t p1, p2;
    };
    int8_t enabled       = -1;
    bool has_note        = false;
    uint32_t note        = 0;
    int8_t sample        = -1;
    int8_t orn           = -1;
    int16_t tempo        = -1;
    uint32_t tempo_addon = 0; // прибавка к темпу паттерна, сумма команд строки
    uint32_t count       = 0;
    Command cmd[8];
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::GlobalAttenuationAddon) + 1u, "a cell holds one command of each kind");

    void add(Cmd type, int32_t p1, int32_t p2) {
        if (count < std::size(cmd)) cmd[count++] = {type, p1, p2};
    }
    void update(Cmd type, int32_t p1, int32_t p2) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) continue;
            cmd[i].p1 = p1;
            cmd[i].p2 = p2;
            return;
        }
        add(type, p1, p2);
    }
    // Номер сэмпла и орнамента - 1..26, иначе модуль отвергается.
    void set_sample(uint32_t n, bool& broken) {
        broken  = broken || n < 1 || n > 26;
        enabled = 1;
        sample  = static_cast<int8_t>(n);
    }
    void set_orn(uint32_t n, bool& broken) {
        broken = broken || n < 1 || n > 26;
        orn    = static_cast<int8_t>(n);
    }
    // Эффект: код 0 и 9.. - огибающая типа (код - 1) & 15.
    void effect(uint32_t code, uint32_t param) {
        switch (code - 1u) {
            case 0:
                update(Cmd::Attenuation, static_cast<int32_t>(param & 0x0fu), 0);
                break;
            case 1:
                update(Cmd::AttenuationAddon, 0, static_cast<int8_t>(param));
                break;
            case 2:
                update(Cmd::GlobalAttenuation, static_cast<int32_t>(param), 0);
                break;
            case 3:
                update(Cmd::GlobalAttenuationAddon, 0, static_cast<int8_t>(param));
                break;
            case 4:
                tempo = static_cast<int16_t>((param & 0x1fu) != 0 ? param & 0x1fu : 32u);
                break;
            case 5:
                tempo_addon += param;
                break;
            case 6:
                update(Cmd::Gliss, 0, -static_cast<int32_t>(param));
                break;
            case 7:
                update(Cmd::Gliss, 0, static_cast<int32_t>(param));
                break;
            default:
                update(Cmd::Envelope, static_cast<int32_t>((code - 1u) & 0x0fu), static_cast<int32_t>(param));
                break;
        }
    }
};

bool Sqt::sniff(const uint8_t* data, uint32_t size) {
    const uint32_t n = size < kMaxSize ? size : kMaxSize;
    if (n < kMinSize) return false;
    auto addr_hi = [](uint8_t b) { return b == 0 || (b >= 0x60 && b <= 0xfb); };
    if (data[1] < 1 || data[1] > 0x30 || !addr_hi(data[3]) || !addr_hi(data[5]) || !addr_hi(data[7]) || !addr_hi(data[13])) return false;
    if (!((data[9] >= 1 && data[9] <= 0x2d) || data[9] >= 0x61) || !((data[11] >= 1 && data[11] <= 0x30) || data[11] >= 0x61)) return false;
    if (!(data[15] <= 1 || (data[15] >= 0x60 && data[15] <= 0xfc))) return false;
    const uint32_t smp = le16(data + 2), orn = le16(data + 4), pat = le16(data + 6), pos = le16(data + 8), loop = le16(data + 10);
    if (smp < 10 || smp >= orn || orn > pat || pat >= pos || pos > loop) return false;
    // Области: заголовок, таблицы (адрес записи 1), позиции, петля, конец;
    // затем первый сэмпл и первый орнамент по их записям.
    const uint32_t delta = smp - 10;
    enum { Header, SampleTable, OrnTable, PatTable, Positions, Loop, End, Samples, Orns, Count };
    uint32_t addr[Count] = {
        0,          kHeader,   orn != pat ? orn + 2 - delta : kUndefined, pat + 2 - delta, pos - delta, pos != loop ? loop - delta : kUndefined, n,
        kUndefined, kUndefined};
    auto header = [&]() { return area_size(addr, Header) == kHeader && area_size(addr, End) == kUndefined; };
    if (!header()) return false;
    if (area_fits(addr, SampleTable, 2)) addr[Samples] = le16(data + kHeader) >= delta ? le16(data + kHeader) - delta : kUndefined - 1;
    if (area_fits(addr, OrnTable, 2)) addr[Orns] = le16(data + addr[OrnTable]) >= delta ? le16(data + addr[OrnTable]) - delta : kUndefined - 1;
    if (!header() || !area_fits(addr, Samples, kSample)) return false;
    if (addr[OrnTable] != kUndefined && (!area_fits(addr, OrnTable, 2) || !area_fits(addr, Orns, kOrnament))) return false;
    if (!area_fits(addr, PatTable, 2)) return false;
    if (addr[Loop] != kUndefined) {
        return area_size(addr, Positions) != kUndefined && area_size(addr, Positions) % kEntry == 0 && area_fits(addr, Loop, kEntry + 2);
    }
    return area_fits(addr, Positions, kEntry + 2);
}

uint8_t Sqt::byte(uint32_t at, bool& broken) const {
    if (at < size_) return data_[at];
    broken = true;
    return 0;
}

// Параметры ноты; возвращает курсор за ними.
uint32_t Sqt::params(uint32_t at, Cell& cell, bool& broken) const {
    const uint32_t cmd = byte(at++, broken);
    if ((cmd & 0x80u) == 0) {
        cell.effect(cmd, byte(at++, broken));
        return at;
    }
    if (((cmd >> 1) & 0x1fu) != 0) cell.set_sample((cmd >> 1) & 0x1fu, broken);
    if ((cmd & 0x40u) != 0) {
        const uint32_t p   = byte(at++, broken);
        const uint32_t orn = (p >> 4) | ((cmd & 1u) << 4);
        if (orn != 0) cell.set_orn(orn, broken);
        if ((p & 0x0fu) != 0) cell.effect(p & 0x0fu, byte(at++, broken));
    }
    return at;
}

// Повтор параметров последней ноты или сэмпла.
void Sqt::repeat_params(uint32_t at, Cell& cell, bool& broken) const {
    const uint32_t cmd = byte(at, broken);
    if (cmd < 0x80) {
        params(at + 1, cell, broken);
    } else {
        cell.set_sample(cmd & 0x1fu, broken);
    }
}

// Строка потока с ячейкой.
void Sqt::line(Stream& s, Cell& cell, bool& broken) const {
    s.repeat           = false;
    const uint32_t cmd = byte(s.at++, broken);
    if (cmd <= 0x5f) {
        s.last_note   = cmd;
        s.last_start  = s.at - 1;
        cell.has_note = true;
        cell.note     = cmd;
        s.at          = params(s.at, cell, broken);
    } else if (cmd <= 0x6e) {
        cell.effect(cmd - 0x60, byte(s.at++, broken));
    } else if (cmd <= 0x7f) {
        cell.enabled = 0;
        if (cmd != 0x6f) cell.effect(cmd - 0x6f, byte(s.at++, broken));
    } else if (cmd <= 0x9f) {
        broken        = broken || s.last_start == 0;
        s.last_note   = (cmd & 0x10u) != 0 ? s.last_note - (cmd & 0x0fu) : s.last_note + (cmd & 0x0fu);
        cell.has_note = true;
        cell.note     = s.last_note;
        repeat_params(s.last_start, cell, broken);
    } else if (cmd <= 0xbf) {
        s.counter = cmd & 0x0fu;
        if ((cmd & 0x10u) != 0) {
            s.repeat = s.repeat || s.counter != 0;
            repeat_params(s.last_start, cell, broken);
        }
    } else {
        s.last_start = s.at - 1;
        cell.set_sample(cmd & 0x1fu, broken);
    }
}

// Очередная строка потока: под счётчиком повтора - повтор последней
// ячейки или пустая строка (false), иначе - разбор строки.
bool Sqt::step(Stream& s, Cell& cell, bool& broken) const {
    if (s.counter == 0) {
        line(s, cell, broken);
        return true;
    }
    --s.counter;
    if (s.repeat) repeat_params(s.last_start, cell, broken);
    return s.repeat;
}

// Начало потока паттерна index по таблице паттернов: размер 11..64 строк.
bool Sqt::pattern(uint32_t index, Stream& s, bool& broken) const {
    const uint32_t entry = le16(data_ + 6) + 2u * index;
    if (entry < delta_ || entry - delta_ + 2u > size_) return false;
    const uint32_t at = le16(data_ + entry - delta_);
    if (at < delta_) return false;
    s      = Stream{};
    s.at   = at - delta_ + 1u;
    s.size = byte(at - delta_, broken);
    return !broken && s.size >= 11 && s.size <= 64;
}

// Сэмпл или орнамент index по таблице: запись - адрес объекта.
const uint8_t* Sqt::object(uint32_t table, uint32_t index, uint32_t bytes, bool& broken) {
    const uint32_t entry = table + 2u * index;
    if (entry < delta_ || entry - delta_ + 2u > size_) {
        broken = true;
        return nullptr;
    }
    const uint32_t at = le16(data_ + entry - delta_);
    if (at < delta_ || at - delta_ + bytes > size_) {
        broken = true;
        return nullptr;
    }
    const uint32_t stop = at - delta_ + bytes > entry - delta_ + 2u ? at - delta_ + bytes : entry - delta_ + 2u;
    extend_end(end_, stop);
    return data_ + at - delta_;
}

bool Sqt::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_  = data;
    size_  = size < kMaxSize ? size : kMaxSize;
    delta_ = le16(data + 2) - 10u;
    end_   = kHeader;
    // Позиции до записи с паттерном 0 хоть у одного канала; неполная запись в
    // конце данных обязана начинаться с паттерна 0.
    pos_at_                = le16(data + 8) - delta_;
    const uint32_t loop_at = le16(data + 10) - delta_;
    uint32_t used[4]       = {};
    for (uint32_t at = pos_at_;; at += kEntry) {
        if (at == loop_at) loop_pos_ = positions_;
        if (at + kEntry > size_) {
            if (at + 2u > size_ || (data[at] & 0x7fu) != 0) return false;
            extend_end(end_, size_);
            break;
        }
        extend_end(end_, at + kEntry);
        if ((data[at] & 0x7fu) == 0 || (data[at + 2] & 0x7fu) == 0 || (data[at + 4] & 0x7fu) == 0) break;
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t p = data[at + 2 * c] & 0x7fu;
            if (p > 99) return false;
            used[p >> 5] |= 1u << (p & 0x1fu);
        }
        ++positions_;
    }
    if (positions_ == 0) return false;
    // Паттерны: каждый разбирается целиком; номера сэмплов и орнаментов.
    uint32_t used_samples = 0, used_orns = 0;
    bool broken = false;
    for (uint32_t p = 1; p < 100; ++p) {
        if ((used[p >> 5] & (1u << (p & 0x1fu))) == 0) continue;
        Stream s;
        if (!pattern(p, s, broken)) return false;
        const uint32_t table = le16(data + 6) + 2u * p - delta_ + 2u, start = s.at - 1u;
        extend_end(end_, table);
        for (uint32_t l = 0; l < s.size && !broken; ++l) {
            Cell cell;
            step(s, cell, broken);
            if (cell.sample >= 0) used_samples |= 1u << cell.sample;
            if (cell.orn >= 0) used_orns |= 1u << cell.orn;
        }
        if (broken) return false;
        const uint32_t stop = s.at < size_ ? s.at : size_;
        if (start < size_) extend_end(end_, stop);
    }
    if (used_samples == 0) return false;
    for (uint32_t i = 1; i <= 26; ++i) {
        if ((used_samples & (1u << i)) != 0) samples_[i] = object(le16(data + 2), i, kSample, broken);
    }
    for (uint32_t i = 1; i <= 26; ++i) {
        if ((used_orns & (1u << i)) != 0) orns_[i] = object(le16(data + 4), i, kOrnament, broken);
    }
    if (broken || end_ < kMinSize) return false;
    enter(0);
    return true;
}

// Новая позиция: потоки трёх каналов с начала.
void Sqt::enter(uint32_t pos) {
    pos_  = pos;
    line_ = tick_ = 0;
    bool broken   = false;
    for (uint32_t c = 0; c < 3; ++c) {
        pattern(data_[pos_at_ + kEntry * pos + 4u - 2u * c] & 0x7fu, ch_[c].stream, broken);
    }
}

// Ячейка на первом кадре строки.
void Sqt::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled == 0) c.smp = c.orn = nullptr;
    if (cell.has_note) c.note = cell.note;
    if (cell.sample >= 0) {
        c.smp      = samples_[cell.sample];
        c.smp_tick = 32;
        c.smp_pos  = 0;
        c.orn      = nullptr;
        c.envelope = false;
        c.glissade = 0;
    }
    if (cell.orn >= 0) {
        c.orn      = orns_[cell.orn];
        c.orn_tick = 32;
        c.orn_pos  = 0;
    }
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Cmd::Envelope:
                regs_.r[kAyRegEnvShape]  = static_cast<uint8_t>(k.p1);
                regs_.r[kAyRegEnvFine]   = static_cast<uint8_t>(k.p2);
                regs_.r[kAyRegEnvCoarse] = 0;
                regs_.env                = true;
                c.envelope               = true;
                break;
            case Cmd::Gliss:
                c.glissade = k.p2;
                c.sliding  = 0;
                break;
            case Cmd::Attenuation:
                c.attenuation = static_cast<uint32_t>(k.p1);
                break;
            case Cmd::GlobalAttenuation:
                for (Chan& o : ch_) {
                    o.attenuation = static_cast<uint32_t>(k.p1);
                }
                break;
            case Cmd::AttenuationAddon:
                c.attenuation = (c.attenuation + static_cast<uint32_t>(k.p2)) & 0x0fu;
                break;
            case Cmd::GlobalAttenuationAddon:
                for (Chan& o : ch_) {
                    o.attenuation = (o.attenuation + static_cast<uint32_t>(k.p2)) & 0x0fu;
                }
                break;
            default:
                break;
        }
    }
}

// Кадр канала. Строки сэмпла за 31 -
// нулевые; огибающая - только на строках с громкостью 0.
void Sqt::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (c.smp == nullptr) {
        regs[kAyRegVolumeA + index] = 0;
        regs_.mute(index);
        return;
    }
    const uint8_t* s  = c.smp_pos < 32 ? c.smp + 2 + 3 * c.smp_pos : nullptr;
    const uint32_t b0 = s != nullptr ? s[0] : 0, b1 = s != nullptr ? s[1] : 0, b2 = s != nullptr ? s[2] : 0;
    ++c.smp_pos;
    const int32_t level         = static_cast<int32_t>(b0 & 0x0fu) - static_cast<int32_t>(c.attenuation);
    regs[kAyRegVolumeA + index] = static_cast<uint8_t>(level < 0 ? 0 : level > 15 ? 15 : level);
    if ((b0 & 0x0fu) == 0 && c.envelope) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    if ((b1 & 0x20u) != 0) {
        regs[kAyRegNoise] = static_cast<uint8_t>(((b0 & 0xf0u) >> 3) | (b1 >> 7));
    } else {
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    }
    if ((b1 & 0x40u) == 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);

    // Сэмпл без петли кончается в этом кадре: проигрыватель Z80 снимает
    // орнамент до тона (C389), последний кадр звучит без него.
    const bool ends = c.smp_tick == 1 && c.smp[0] >= 32;
    int32_t n       = static_cast<int32_t>(c.note);
    if (c.orn != nullptr && !ends) {
        n += c.orn_pos < 32 ? static_cast<int8_t>(c.orn[2 + c.orn_pos]) : 0;
        ++c.orn_pos;
        if (--c.orn_tick == 0) {
            const uint8_t* loop = c.orn[0] < 32 ? c.orn : c.smp; // орнамент без петли - петля сэмпла
            const uint32_t from = loop[0] < 32 ? loop[0] : 32u, sum = from + loop[1];
            c.orn_pos  = from;
            c.orn_tick = (sum < 32 ? sum : 32u) - from;
        }
    }
    n                         += c.transposition;
    const int32_t tone_offset  = static_cast<int32_t>((b1 & 0x0fu) << 8 | b2) * ((b1 & 0x10u) != 0 ? 1 : -1);
    const uint32_t tone        = static_cast<uint32_t>(note_period(kSqTracker, n) + tone_offset + (c.glissade != 0 ? c.sliding : 0)) & 0xfffu;
    regs_.set_tone(index, tone);
    if (--c.smp_tick == 0) {
        const uint32_t from = c.smp[0] < 32 ? c.smp[0] : 32u, sum = from + c.smp[1];
        c.smp_pos  = from;
        c.smp_tick = (sum < 32 ? sum : 32u) - from;
        if (from == 32) c.smp = c.orn = nullptr;
    }
    c.sliding += c.glissade;
}

void Sqt::frame(ChipRegs& out) {
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    const uint8_t* entry = data_ + pos_at_ + kEntry * pos_;
    if (tick_ == 0) {
        // Строка 0: темп, ослабление и транспозиция каналов из позиции.
        if (line_ == 0) {
            pat_tempo_ = entry[6];
            for (uint32_t c = 0; c < 3; ++c) {
                const uint32_t b     = entry[4 - 2 * c + 1];
                ch_[c].attenuation   = b & 0x0fu;
                ch_[c].transposition = transposition(b >> 4);
            }
        }
        // Каналы C, B, A: строка потока, темп строки и ячейка;
        // эффекты ослабления и темпа - только у разрешённых каналов.
        for (uint32_t k = 0; k < 3; ++k) {
            const uint32_t c = 2 - k;
            Stream& s        = ch_[c].stream;
            if (line_ >= s.size) continue;
            Cell cell;
            bool broken = false;
            if (!step(s, cell, broken)) continue;
            const bool effects = (entry[4 - 2 * c] & 0x80u) != 0;
            if (effects && cell.tempo > 0) pat_tempo_ = static_cast<uint32_t>(cell.tempo);
            uint32_t w = 0;
            for (uint32_t i = 0; i < cell.count; ++i) {
                const Cell::Command& k2 = cell.cmd[i];
                if (!effects && k2.type != Cmd::Envelope && k2.type != Cmd::Gliss) continue;
                cell.cmd[w++] = k2;
            }
            cell.count = w;
            if (effects && cell.tempo_addon != 0) pat_tempo_ = (pat_tempo_ + cell.tempo_addon) & 0x1fu;
            new_cell(ch_[c], cell);
        }
        tempo_ = pat_tempo_ != 0 ? pat_tempo_ : 32u;
    }
    for (uint32_t k = 0; k < 3; ++k) {
        synth(ch_[2 - k], 2 - k);
    }
    out = regs_;
    if (++tick_ < tempo_) return;
    tick_ = 0;
    if (++line_ < ch_[2].stream.size) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(loop_pos_ < positions_ ? loop_pos_ : 0u);
}

} // namespace soundsinth::chiptune
