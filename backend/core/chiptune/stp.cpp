// SPDX-License-Identifier: MIT
#include "core/chiptune/stp.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader    = 10;
constexpr uint32_t kId        = 53;
constexpr uint32_t kMaxSize   = 0x2800;
constexpr uint32_t kMinSize   = 200;
constexpr uint32_t kMinRows   = 5;
constexpr uint32_t kUndefined = ~0u;
constexpr char kIdText[]      = "KSA SOFTWARE COMPILATION OF ";

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

bool has_id(const uint8_t* d, uint32_t size) {
    return kHeader + kId <= size && std::memcmp(d + kHeader, kIdText, sizeof(kIdText) - 1) == 0;
}

// Виды команд ячейки.
enum Cmd : uint8_t { Envelope, Ornament, Gliss };

} // namespace

struct Stp::Cell {
    struct Command {
        uint8_t type;
        int32_t p1, p2;
    };
    int32_t note   = -1;
    int8_t enabled = -1;
    int8_t sample  = -1;
    int8_t volume  = -1;
    uint32_t count = 0;
    Command cmd[3];

    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(uint8_t type, int32_t p1, int32_t p2) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
};

bool Stp::sniff(const uint8_t* d, uint32_t size) {
    const uint32_t n = size < kMaxSize ? size : kMaxSize;
    if (n < kMinSize || d[0] < 3 || d[0] > 15 || d[2] > 0x26 || d[4] > 0x27 || d[6] > 0x27 || d[8] > 0x27) return false;
    const uint32_t pos = le16(d + 1), pat = le16(d + 3), orn = le16(d + 5), smp = le16(d + 7);
    if (pos < kHeader || pos > 0x2600 || pat < kHeader || pat > 0x2700 || orn < kHeader || orn > 0x2700 || smp < kHeader || smp > 0x2700) return false;
    // Области - на данных до конца таблицы сэмплов (15 слов).
    const uint32_t lim     = n < smp + 30u ? n : smp + 30u;
    const uint32_t addr[7] = {0, has_id(d, lim) ? kHeader : kUndefined, pos, pat, orn, smp, lim};
    auto area              = [&addr](uint32_t a) {
        uint32_t best = kUndefined;
        for (uint32_t j = 0; j < 7; ++j) {
            if (j != a && addr[j] != kUndefined && addr[j] >= addr[a] && addr[j] - addr[a] < best) best = addr[j] - addr[a];
        }
        return best;
    };
    if (area(0) < kHeader || area(6) != kUndefined) return false;
    if (area(5) == kUndefined || smp + area(5) != lim || area(4) != 32) return false;
    if (pos + 4u > n || d[pos] == 0) return false;
    const uint32_t have = area(2), need = 4u + 2u * (d[pos] - 1u);
    return have != kUndefined && need <= have && (have - need) % 2 == 0;
}

bool Stp::service(uint32_t at, uint32_t bytes) {
    if (!ranges_.add(at, bytes, size_)) return false;
    end_ = at + bytes > end_ ? at + bytes : end_;
    return true;
}

// Сэмпл или орнамент index по слову таблицы (адрес с поправкой delta_):
// петля и длина (байты со знаком), затем строки; данные обязаны уместиться.
bool Stp::object(uint32_t table, uint32_t index, uint32_t line_bytes, Object& out) {
    if (!service(table + 2u * index, 2)) return false;
    const uint32_t at = (le16(data_ + table + 2u * index) - delta_) & 0xFFFFu;
    if (at + 2u > size_) return false;
    const int8_t loop = static_cast<int8_t>(data_[at]), size = static_cast<int8_t>(data_[at + 1]);
    out.size         = size < 0 ? 0u : static_cast<uint32_t>(size);
    const uint32_t l = loop < 0 ? out.size : static_cast<uint32_t>(loop);
    out.loop         = l < out.size ? l : out.size;
    out.lines        = data_ + at + 2;
    const uint32_t n = out.size * line_bytes < 256u ? out.size * line_bytes : 256u;
    if (at + 2u + n > size_) return false;
    end_ = at + 2u + n > end_ ? at + 2u + n : end_;
    return true;
}

// Ячейка с байта at; broken - аргумент за концом.
uint32_t Stp::decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const {
    auto arg = [&]() -> uint32_t {
        if (at < size_) return data_[at++];
        broken = true;
        return 0;
    };
    while (at < size_ && !broken) {
        const uint32_t cmd = data_[at++];
        if (cmd == 0) continue;
        if (cmd <= 0x60) {
            cell.note    = static_cast<int32_t>(cmd - 1);
            cell.enabled = 1;
            break;
        }
        if (cmd <= 0x6F) {
            cell.sample = static_cast<int8_t>(cmd - 0x61);
        } else if (cmd <= 0x7F) {
            cell.put(Ornament, static_cast<int32_t>(cmd - 0x70), 0);
        } else if (cmd <= 0xBF) {
            period = cmd - 0x80;
        } else if (cmd <= 0xCF) {
            const uint32_t type = cmd - 0xC0;
            cell.put(Envelope, static_cast<int32_t>(type), type != 0 ? static_cast<int32_t>(arg()) : 0);
        } else if (cmd <= 0xDF) {
            cell.enabled = 0;
            break;
        } else if (cmd <= 0xEF) {
            break;
        } else if (cmd == 0xF0) {
            cell.put(Gliss, 0, static_cast<int8_t>(arg()));
        } else {
            cell.volume = static_cast<int8_t>(cmd - 0xF1);
        }
    }
    return at;
}

// Проход по паттерну: конец - канал A ждёт ячейку и видит 0x00, длина не
// меньше 5. -1 - поток вне данных или аргумент за концом.
int32_t Stp::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns) {
    const uint32_t entry = le16(data_ + 3) + 6u * pattern;
    if (used_samples != nullptr && !service(entry, 6)) return -1;
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t off = le16(data_ + entry + 2 * c);
        if (off < header_ + delta_) return -1;
        at[c] = start[c] = off - delta_;
    }
    rows.count    = 0;
    uint32_t line = 0, last = 0;
    bool ended = false, broken = false;
    for (; line < kMaxRows && !broken; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        for (uint32_t c = 0; c < 3; ++c) {
            counter[c] -= skip;
        }
        line     += skip;
        bool has  = true;
        for (uint32_t c = 0; c < 3 && has; ++c) {
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0))) has = false;
        }
        if (!has) {
            ended = true;
            break;
        }
        last             = line;
        const uint32_t r = rows.count++;
        rows.line[r]     = static_cast<uint16_t>(line);
        for (uint32_t c = 0; c < 3; ++c) {
            rows.cell[r][c] = 0;
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            rows.cell[r][c] = static_cast<uint16_t>(at[c]);
            Cell cell;
            at[c]      = decode(at[c], cell, period[c], broken);
            counter[c] = period[c];
            if (used_samples == nullptr) continue;
            if (cell.sample >= 0) *used_samples |= 1u << cell.sample;
            for (uint32_t i = 0; i < cell.count; ++i) {
                if (cell.cmd[i].type == Ornament) *used_orns |= 1u << cell.cmd[i].p1;
            }
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        if (start[c] < size_ && stop > end_) end_ = stop;
    }
    return broken ? -1 : static_cast<int32_t>(line);
}

bool Stp::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_              = data;
    const uint32_t n   = size < kMaxSize ? size : kMaxSize;
    const uint32_t smp = le16(data + 7);
    size_              = n < smp + 30u ? n : smp + 30u;
    if (!service(0, kHeader) || kHeader + kId > size_ || !service(le16(data + 3), 6)) return false;
    end_ = end_ > kHeader + kId ? end_ : kHeader + kId;
    // Поправка адресов: поток A паттерна 0 начинается сразу за заголовком.
    const bool id        = has_id(data, size_);
    header_              = kHeader + (id ? kId : 0u);
    const uint32_t first = le16(data + le16(data + 3));
    if (data[9] != 0 ? first != header_ : first < header_) return false;
    delta_ = first - header_;
    if (id && !service(kHeader, kId)) return false;

    const uint32_t pos = le16(data + 1), len = data[pos];
    if (pos + 4u > size_ || len == 0 || !service(pos, 4u + 2u * (len - 1u))) return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < len; ++i) {
        const uint32_t off = data[pos + 2 + 2 * i];
        if (off % 6 != 0 || off / 6 >= 32) return false;
        used |= 1u << (off / 6);
    }
    uint32_t used_samples = 1u << 0, used_orns = 1u << 0;
    bool any = false;
    for (uint32_t p = 0; p < 32; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, rows_, &used_samples, &used_orns);
        if (lines < 0) return false;
        any = any || lines >= static_cast<int32_t>(kMinRows);
    }
    if (!any) return false;
    for (uint32_t i = 0; i < 15; ++i) {
        if ((used_samples & (1u << i)) != 0 && !object(smp, i, 4, samples_[i])) return false;
    }
    const uint32_t table = smp + 30u < size_ ? smp + 30u : size_;
    end_                 = table > end_ ? table : end_;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((used_orns & (1u << i)) != 0 && !object(le16(data + 5), i, 1, orns_[i])) return false;
    }
    if (end_ < kMinSize || end_ + delta_ > 0x10000) return false;
    enter(0);
    return true;
}

void Stp::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[le16(data_ + 1) + 2 + 2 * pos] / 6u, rows_, nullptr, nullptr);
    line_ = row_ = quirk_ = 0;
}

// Ячейка на первом кадре строки.
void Stp::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    if (cell.note >= 0) {
        c.note    = cell.note;
        c.pos_smp = c.pos_orn = 0;
        c.slide               = 0;
    }
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.volume >= 0) c.volume = cell.volume;
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Envelope:
                if (k.p1 != 0) {
                    regs_.r[13] = static_cast<uint8_t>(k.p1);
                    regs_.r[11] = static_cast<uint8_t>(k.p2);
                    regs_.r[12] = 0;
                    regs_.env   = true;
                }
                c.envelope = true;
                c.glissade = 0;
                c.pos_orn  = 0;
                break;
            case Ornament:
                c.envelope = false;
                c.glissade = 0;
                c.orn      = static_cast<uint32_t>(k.p1);
                break;
            case Gliss:
                c.glissade = k.p2;
                break;
            default:
                break;
        }
    }
}

// Кадр канала. Огибающая замораживает позицию орнамента и снимает его смещение.
void Stp::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[8 + index]  = 0;
        regs[7]         |= static_cast<uint8_t>(9u << index);
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка за концом: громкость 0, тон и шум выключены, огибающая разрешена.
    const uint8_t* s = c.pos_smp < smp.size ? smp.lines + 4u * (c.pos_smp % 64u) : nullptr;
    const uint8_t s0 = s != nullptr ? s[0] : 0x90, s1 = s != nullptr ? s[1] : 0x01;
    const int32_t vib    = s != nullptr ? static_cast<int16_t>(s[2] | s[3] << 8) : 0;
    const int32_t shift  = !c.envelope && c.pos_orn < orn.size ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xFFu]) : 0;
    c.slide             += c.glissade;
    const int32_t level  = static_cast<int32_t>(s0 & 15u) - c.volume;
    regs[8 + index]      = static_cast<uint8_t>(level < 0 ? 0 : level > 15 ? 15 : level);
    if ((s1 & 1u) != 0 && c.envelope) regs[8 + index] |= 0x10u;
    const int32_t transposition = static_cast<int8_t>(data_[le16(data_ + 1) + 3 + 2 * pos_]);
    const uint32_t tone         = static_cast<uint32_t>(note_period(kSoundTrackerPro, c.note + transposition + shift) + c.slide + vib) & 0xFFFu;
    regs[2 * index]             = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1]         = static_cast<uint8_t>(tone >> 8);
    if ((s0 & 16u) != 0) regs[7] |= static_cast<uint8_t>(1u << index);
    if ((s0 & 128u) == 0) {
        regs[6] = static_cast<uint8_t>((s1 & 62u) >> 1);
    } else {
        regs[7] |= static_cast<uint8_t>(8u << index);
    }
    if (!c.envelope && ++c.pos_orn >= orn.size) c.pos_orn = orn.loop;
    if (++c.pos_smp >= smp.size) {
        if (smp.loop < c.pos_smp) {
            c.pos_smp = smp.loop;
        } else {
            c.enabled = false;
        }
    }
}

void Stp::frame(ChipRegs& out) {
    regs_.env  = false;
    regs_.r[7] = 0;
    if (quirk_ == 0 && row_ < rows_.count && rows_.line[row_] == line_) {
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t at = rows_.cell[row_][i];
            if (at == 0) continue;
            Cell cell;
            uint32_t period = 0;
            bool broken     = false;
            decode(at, cell, period, broken);
            new_cell(ch_[i], cell);
        }
        ++row_;
    }
    for (uint32_t i = 0; i < 3; ++i) {
        synth(ch_[i], i);
    }
    out = regs_;
    if (++quirk_ < data_[0]) return;
    quirk_ = 0;
    if (++line_ < rows_.size) return;
    const uint32_t pos = le16(data_ + 1), len = data_[pos], loop = data_[pos + 1];
    if (pos_ + 1u < len) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(loop < len ? loop : 0u);
}

void Stp::title(char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ != nullptr && has_id(data_, size_)) ascii_field(data_ + kHeader + sizeof(kIdText) - 1, 25, out, cap);
}

} // namespace soundsinth::chiptune
