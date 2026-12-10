// SPDX-License-Identifier: MIT
#include "core/chiptune/sqt.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader    = 12;
constexpr uint32_t kMinSize   = 256;
constexpr uint32_t kMaxSize   = 0x3600;
constexpr uint32_t kSample    = 98;
constexpr uint32_t kOrnament  = 34;
constexpr uint32_t kEntry     = 7; // позиция: каналы C, B, A и темп
constexpr uint32_t kUndefined = ~0u;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

// Виды команд ячейки.
enum Cmd : uint8_t { TempoAddon, Envelope, Gliss, Attenuation, GlobalAttenuation, AttenuationAddon, GlobalAttenuationAddon };

} // namespace

// Ячейка потока: включение (сэмпл - да, пауза - нет), нота, сэмпл, орнамент,
// темп строки (эффект 5) и команды. Прибавка темпа копится, прочие команды
// заменяют прежнюю того же вида на её месте.
struct Sqt::Cell {
    struct Command {
        uint8_t type;
        int32_t p1, p2;
    };
    int8_t enabled = -1;
    bool has_note  = false;
    uint32_t note  = 0;
    int8_t sample  = -1;
    int8_t orn     = -1;
    int16_t tempo  = -1;
    uint32_t count = 0;
    Command cmd[8];

    void add(uint8_t type, int32_t p1, int32_t p2) {
        if (count < sizeof(cmd) / sizeof(cmd[0])) cmd[count++] = {type, p1, p2};
    }
    void update(uint8_t type, int32_t p1, int32_t p2) {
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
                update(Attenuation, static_cast<int32_t>(param & 15u), 0);
                break;
            case 1:
                update(AttenuationAddon, 0, static_cast<int8_t>(param));
                break;
            case 2:
                update(GlobalAttenuation, static_cast<int32_t>(param), 0);
                break;
            case 3:
                update(GlobalAttenuationAddon, 0, static_cast<int8_t>(param));
                break;
            case 4:
                tempo = static_cast<int16_t>((param & 31u) != 0 ? param & 31u : 32u);
                break;
            case 5:
                add(TempoAddon, static_cast<int32_t>(param), 0);
                break;
            case 6:
                update(Gliss, 0, -static_cast<int32_t>(param));
                break;
            case 7:
                update(Gliss, 0, static_cast<int32_t>(param));
                break;
            default:
                update(Envelope, static_cast<int32_t>((code - 1u) & 15u), static_cast<int32_t>(param));
                break;
        }
    }
};

bool Sqt::sniff(const uint8_t* d, uint32_t size) {
    const uint32_t n = size < kMaxSize ? size : kMaxSize;
    if (n < kMinSize) return false;
    auto addr_hi = [](uint8_t b) { return b == 0 || (b >= 0x60 && b <= 0xFB); };
    if (d[1] < 1 || d[1] > 0x30 || !addr_hi(d[3]) || !addr_hi(d[5]) || !addr_hi(d[7]) || !addr_hi(d[13])) return false;
    if (!((d[9] >= 1 && d[9] <= 0x2D) || d[9] >= 0x61) || !((d[11] >= 1 && d[11] <= 0x30) || d[11] >= 0x61)) return false;
    if (!(d[15] <= 1 || (d[15] >= 0x60 && d[15] <= 0xFC))) return false;
    const uint32_t smp = le16(d + 2), orn = le16(d + 4), pat = le16(d + 6), pos = le16(d + 8), loop = le16(d + 10);
    if (smp < 10 || smp >= orn || orn > pat || pat >= pos || pos > loop) return false;
    // Области: заголовок, таблицы (адрес записи 1), позиции, петля, конец;
    // затем первый сэмпл и первый орнамент по их записям.
    const uint32_t delta = smp - 10;
    enum { Header, SampleTable, OrnTable, PatTable, Positions, Loop, End, Samples, Orns, Count };
    uint32_t addr[Count] = {
        0,          kHeader,   orn != pat ? orn + 2 - delta : kUndefined, pat + 2 - delta, pos - delta, pos != loop ? loop - delta : kUndefined, n,
        kUndefined, kUndefined};
    auto area = [&addr](uint32_t a) -> uint32_t {
        if (addr[a] == kUndefined) return 0u;
        uint32_t best = kUndefined;
        for (uint32_t j = 0; j < Count; ++j) {
            if (j != a && addr[j] != kUndefined && addr[j] >= addr[a] && addr[j] - addr[a] < best) best = addr[j] - addr[a];
        }
        return best;
    };
    auto header = [&]() { return area(Header) == kHeader && area(End) == kUndefined; };
    if (!header()) return false;
    auto table = [&](uint32_t a) { return area(a) != kUndefined && area(a) >= 2; };
    if (table(SampleTable)) addr[Samples] = le16(d + kHeader) >= delta ? le16(d + kHeader) - delta : kUndefined - 1;
    if (table(OrnTable)) addr[Orns] = le16(d + addr[OrnTable]) >= delta ? le16(d + addr[OrnTable]) - delta : kUndefined - 1;
    if (!header() || area(Samples) == kUndefined || area(Samples) < kSample) return false;
    if (addr[OrnTable] != kUndefined && (!table(OrnTable) || area(Orns) == kUndefined || area(Orns) < kOrnament)) return false;
    if (!table(PatTable)) return false;
    if (addr[Loop] != kUndefined) {
        return area(Positions) != kUndefined && area(Positions) % kEntry == 0 && area(Loop) != kUndefined && area(Loop) >= kEntry + 2;
    }
    return area(Positions) != kUndefined && area(Positions) >= kEntry + 2;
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
    if (((cmd >> 1) & 31u) != 0) cell.set_sample((cmd >> 1) & 31u, broken);
    if ((cmd & 0x40u) != 0) {
        const uint32_t p   = byte(at++, broken);
        const uint32_t orn = (p >> 4) | ((cmd & 1u) << 4);
        if (orn != 0) cell.set_orn(orn, broken);
        if ((p & 15u) != 0) cell.effect(p & 15u, byte(at++, broken));
    }
    return at;
}

// Повтор параметров последней ноты или сэмпла.
void Sqt::note(uint32_t at, Cell& cell, bool& broken) const {
    const uint32_t cmd = byte(at, broken);
    if (cmd < 0x80) {
        params(at + 1, cell, broken);
    } else {
        cell.set_sample(cmd & 31u, broken);
    }
}

// Строка потока с ячейкой.
void Sqt::line(Stream& s, Cell& cell, bool& broken) const {
    s.repeat           = false;
    const uint32_t cmd = byte(s.at++, broken);
    if (cmd <= 0x5F) {
        s.last_note   = cmd;
        s.last_start  = s.at - 1;
        cell.has_note = true;
        cell.note     = cmd;
        s.at          = params(s.at, cell, broken);
    } else if (cmd <= 0x6E) {
        cell.effect(cmd - 0x60, byte(s.at++, broken));
    } else if (cmd <= 0x7F) {
        cell.enabled = 0;
        if (cmd != 0x6F) cell.effect(cmd - 0x6F, byte(s.at++, broken));
    } else if (cmd <= 0x9F) {
        broken        = broken || s.last_start == 0;
        s.last_note   = (cmd & 16u) != 0 ? s.last_note - (cmd & 15u) : s.last_note + (cmd & 15u);
        cell.has_note = true;
        cell.note     = s.last_note;
        note(s.last_start, cell, broken);
    } else if (cmd <= 0xBF) {
        s.counter = cmd & 15u;
        if ((cmd & 16u) != 0) {
            s.repeat = s.repeat || s.counter != 0;
            note(s.last_start, cell, broken);
        }
    } else {
        s.last_start = s.at - 1;
        cell.set_sample(cmd & 31u, broken);
    }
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
    end_                = stop > end_ ? stop : end_;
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
        if (at == loop_at) loop_ = positions_;
        if (at + kEntry > size_) {
            if (at + 2u > size_ || (data[at] & 127u) != 0) return false;
            end_ = size_ > end_ ? size_ : end_;
            break;
        }
        end_ = at + kEntry > end_ ? at + kEntry : end_;
        if ((data[at] & 127u) == 0 || (data[at + 2] & 127u) == 0 || (data[at + 4] & 127u) == 0) break;
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t p = data[at + 2 * c] & 127u;
            if (p > 99) return false;
            used[p >> 5] |= 1u << (p & 31u);
        }
        ++positions_;
    }
    if (positions_ == 0) return false;
    // Паттерны: каждый разбирается целиком; номера сэмплов и орнаментов.
    uint32_t used_samples = 0, used_orns = 0;
    bool broken = false;
    for (uint32_t p = 1; p < 100; ++p) {
        if ((used[p >> 5] & (1u << (p & 31u))) == 0) continue;
        Stream s;
        if (!pattern(p, s, broken)) return false;
        const uint32_t table = le16(data + 6) + 2u * p - delta_ + 2u, start = s.at - 1u;
        end_ = table > end_ ? table : end_;
        for (uint32_t l = 0; l < s.size && !broken; ++l) {
            Cell cell;
            if (s.counter != 0) {
                --s.counter;
                if (s.repeat) note(s.last_start, cell, broken);
            } else {
                line(s, cell, broken);
            }
            if (cell.sample >= 0) used_samples |= 1u << cell.sample;
            if (cell.orn >= 0) used_orns |= 1u << cell.orn;
        }
        if (broken) return false;
        const uint32_t stop = s.at < size_ ? s.at : size_;
        end_                = start < size_ && stop > end_ ? stop : end_;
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
    line_ = quirk_ = 0;
    bool broken    = false;
    for (uint32_t c = 0; c < 3; ++c) {
        pattern(data_[pos_at_ + kEntry * pos + 4u - 2u * c] & 127u, ch_[c].stream, broken);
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
            case Envelope:
                regs_.r[13] = static_cast<uint8_t>(k.p1);
                regs_.r[11] = static_cast<uint8_t>(k.p2);
                regs_.r[12] = 0;
                regs_.env   = true;
                c.envelope  = true;
                break;
            case Gliss:
                c.glissade = k.p2;
                c.sliding  = 0;
                break;
            case Attenuation:
                c.attenuation = static_cast<uint32_t>(k.p1);
                break;
            case GlobalAttenuation:
                for (Chan& o : ch_) {
                    o.attenuation = static_cast<uint32_t>(k.p1);
                }
                break;
            case AttenuationAddon:
                c.attenuation = (c.attenuation + static_cast<uint32_t>(k.p2)) & 15u;
                break;
            case GlobalAttenuationAddon:
                for (Chan& o : ch_) {
                    o.attenuation = (o.attenuation + static_cast<uint32_t>(k.p2)) & 15u;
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
        regs[8 + index]  = 0;
        regs[7]         |= static_cast<uint8_t>(9u << index);
        return;
    }
    const uint8_t* s  = c.smp_pos < 32 ? c.smp + 2 + 3 * c.smp_pos : nullptr;
    const uint32_t b0 = s != nullptr ? s[0] : 0, b1 = s != nullptr ? s[1] : 0, b2 = s != nullptr ? s[2] : 0;
    ++c.smp_pos;
    const int32_t level = static_cast<int32_t>(b0 & 15u) - static_cast<int32_t>(c.attenuation);
    regs[8 + index]     = static_cast<uint8_t>(level < 0 ? 0 : level > 15 ? 15 : level);
    if ((b0 & 15u) == 0 && c.envelope) regs[8 + index] |= 0x10u;
    if ((b1 & 32u) != 0) {
        regs[6] = static_cast<uint8_t>(((b0 & 0xF0u) >> 3) | (b1 >> 7));
    } else {
        regs[7] |= static_cast<uint8_t>(8u << index);
    }
    if ((b1 & 64u) == 0) regs[7] |= static_cast<uint8_t>(1u << index);

    int32_t n = static_cast<int32_t>(c.note);
    if (c.orn != nullptr) {
        n += c.orn_pos < 32 ? static_cast<int8_t>(c.orn[2 + c.orn_pos]) : 0;
        ++c.orn_pos;
        if (--c.orn_tick == 0) {
            const uint8_t* loop = c.orn[0] < 32 ? c.orn : c.smp; // орнамент без петли - петля сэмпла
            const uint32_t from = loop[0] < 32 ? loop[0] : 32u, sum = from + loop[1];
            c.orn_pos  = from;
            c.orn_tick = (sum < 32 ? sum : 32u) - from;
        }
    }
    n                       += c.transposition;
    const int32_t deviation  = static_cast<int32_t>((b1 & 15u) << 8 | b2) * ((b1 & 16u) != 0 ? 1 : -1);
    const uint32_t tone      = static_cast<uint32_t>(note_period(kSqTracker, n) + deviation + (c.glissade != 0 ? c.sliding : 0)) & 0xFFFu;
    regs[2 * index]          = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1]      = static_cast<uint8_t>(tone >> 8);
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
    regs_.r[7]           = 0;
    const uint8_t* entry = data_ + pos_at_ + kEntry * pos_;
    if (quirk_ == 0) {
        // Строка 0: темп, ослабление и транспозиция каналов из позиции.
        if (line_ == 0) {
            pat_tempo_ = entry[6];
            for (uint32_t c = 0; c < 3; ++c) {
                const uint32_t b     = entry[4 - 2 * c + 1];
                ch_[c].attenuation   = b & 15u;
                ch_[c].transposition = (b >> 4) < 9 ? static_cast<int32_t>(b >> 4) : 8 - static_cast<int32_t>(b >> 4);
            }
        }
        // Каналы C, B, A: строка потока, темп строки и ячейка;
        // эффекты ослабления и темпа - только у разрешённых каналов.
        for (uint32_t k = 0; k < 3; ++k) {
            const uint32_t c = 2 - k;
            Stream& s        = ch_[c].stream;
            if (line_ >= s.size) continue;
            Cell cell;
            bool broken = false, has = true;
            if (s.counter != 0) {
                --s.counter;
                has = s.repeat;
                if (has) note(s.last_start, cell, broken);
            } else {
                line(s, cell, broken);
            }
            if (!has) continue;
            const bool effects = (entry[4 - 2 * c] & 0x80u) != 0;
            if (effects && cell.tempo > 0) pat_tempo_ = static_cast<uint32_t>(cell.tempo);
            uint32_t addon = 0, w = 0;
            for (uint32_t i = 0; i < cell.count; ++i) {
                const Cell::Command& k2 = cell.cmd[i];
                if (k2.type == TempoAddon) {
                    if (effects) addon += static_cast<uint32_t>(k2.p1);
                    continue;
                }
                if (!effects && k2.type != Envelope && k2.type != Gliss) continue;
                cell.cmd[w++] = k2;
            }
            cell.count = w;
            if (addon != 0) pat_tempo_ = (pat_tempo_ + addon) & 31u;
            new_cell(ch_[c], cell);
        }
        tempo_ = pat_tempo_ != 0 ? pat_tempo_ : 32u;
    }
    for (uint32_t k = 0; k < 3; ++k) {
        synth(ch_[2 - k], 2 - k);
    }
    out = regs_;
    if (++quirk_ < tempo_) return;
    quirk_ = 0;
    if (++line_ < ch_[2].stream.size) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(loop_ < positions_ ? loop_ : 0u);
}

} // namespace soundsinth::chiptune
