// SPDX-License-Identifier: MIT
#include "core/chiptune/gtr.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader      = 0x127; // заголовок без позиций
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kMinRows     = 4;
constexpr uint32_t kRows        = 64;
constexpr uint32_t kMinSize     = 1500;
constexpr uint32_t kUndefined   = ~0u;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

// Позиция - номер паттерна * 6, паттерны 0..31.
bool bad_position(uint8_t b) {
    return b % 6u != 0 || b / 6u >= kMaxPatterns;
}

// Начало области по n словам адресов: наименьший адрес минус
// start, один нулевой адрес пропускается; 0 - адресов нет, нулей больше
// одного или адрес меньше start.
uint32_t area_start(const uint8_t* words, uint32_t n, uint32_t start) {
    uint32_t best = kUndefined, zeros = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t v = le16(words + 2 * i);
        if (v == 0) {
            ++zeros;
        } else if (v < best) {
            best = v;
        }
    }
    if (zeros > 1) best = 0;
    return best != kUndefined && best >= start ? best - start : 0u;
}

enum Cmd : uint8_t { Envelope, EnvelopeOff };

} // namespace

// Ячейка канала: нота или пауза, номера, ослабление и команды огибающей в
// порядке исполнения.
struct Gtr::Cell {
    struct Command {
        uint8_t type;
        int32_t p1, p2;
    };
    int32_t note   = -1;
    int8_t enabled = -1; // 1 - нота, 0 - пауза, -1 - ни то ни другое
    int8_t sample  = -1;
    int8_t orn     = -1;
    int8_t volume  = -1;
    uint32_t count = 0;
    Command cmd[2];

    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
};

bool Gtr::sniff(const uint8_t* d, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || d[0] < 3 || d[0] > 15 || d[4] < 0x10 || d[4] > 0x12 || d[0x125] == 0 || d[0x126] == 0xFF || bad_position(d[0x127])) {
        return false;
    }
    const uint32_t header = kHeader + d[0x125];
    if (header >= size) return false;
    for (uint32_t i = 0; i < d[0x125]; ++i) {
        if (bad_position(d[kHeader + i])) return false;
    }
    // Области: заголовок, первые паттерн, сэмпл и
    // орнамент, конец. Размер - до ближайшего адреса другой области не
    // раньше её; у последней размера нет.
    const uint32_t addr = le16(d + 5);
    const uint32_t a[5] = {0, area_start(d + 0x65, 96, addr), area_start(d + 0x27, 15, addr), area_start(d + 0x45, 16, addr), size};
    auto area           = [&a](uint32_t k) {
        uint32_t best = kUndefined;
        for (uint32_t j = 0; j < 5; ++j) {
            if (j != k && a[j] >= a[k] && a[j] - a[k] < best) best = a[j] - a[k];
        }
        return best;
    };
    return header + addr < 0x10000 && area(0) >= header && area(4) == kUndefined && area(1) != 0 && area(2) != 0 && area(3) != 0;
}

// Ячейка с байта at; пропуск строк - заново в каждой
// ячейке. Возвращает начало следующей.
uint32_t Gtr::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    period = 0;
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x5F) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd);
            break;
        }
        if (cmd <= 0x6F) {
            cell.sample = static_cast<int8_t>(cmd - 0x60);
        } else if (cmd <= 0x7F) {
            cell.orn = static_cast<int8_t>(cmd - 0x70);
            if (!v10_) cell.put(EnvelopeOff);
        } else if (cmd <= 0xBF) {
            period = cmd - 0x80;
        } else if (cmd <= 0xCF) {
            const uint32_t tone = at < size_ ? data_[at] : 0u;
            ++at;
            cell.put(Envelope, static_cast<int32_t>(cmd - 0xC0), static_cast<int32_t>(tone));
        } else if (cmd <= 0xDF) {
            break;
        } else if (cmd == 0xE0) {
            cell.enabled = 0;
            if (!v10_) break;
        } else if (cmd <= 0xEF) {
            cell.volume = static_cast<int8_t>(15u - (cmd - 0xE0));
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой
// строки. Конец - канал A ждёт ячейку и видит 0xFF, либо ждущий канал за
// концом данных; длина тогда не меньше 4. Без конца за 64 строки длина -
// последняя разобранная строка + 1. -1 - начало потока до конца заголовка,
// иначе номер строки на выходе.
int32_t Gtr::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns, bool* notes, uint32_t* end) const {
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t word = le16(data_ + 0x65 + 6 * pattern + 2 * c);
        if (word < header_ + addr_) return -1;
        at[c] = start[c] = word - addr_;
    }
    std::memset(rows.cell, 0, sizeof(rows.cell));
    uint32_t line = 0, last = 0;
    bool ended = false;
    for (; line < kRows; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        for (uint32_t c = 0; c < 3; ++c) {
            counter[c] -= skip;
        }
        line     += skip;
        bool has  = true;
        for (uint32_t c = 0; c < 3 && has; ++c) {
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0xFF))) has = false;
        }
        if (!has) {
            ended = true;
            break;
        }
        last = line;
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            rows.cell[line][c] = static_cast<uint16_t>(at[c]);
            Cell cell;
            at[c] = decode(at[c], cell, period[c]);
            if (used_samples != nullptr && cell.sample >= 0) *used_samples |= 1u << cell.sample;
            if (used_orns != nullptr && cell.orn >= 0) *used_orns |= 1u << cell.orn;
            if (notes != nullptr && cell.note >= 0) *notes = true;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    for (uint32_t c = 0; end != nullptr && c < 3; ++c) {
        if (start[c] >= size_) continue;
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        *end                = stop > *end ? stop : *end;
    }
    return static_cast<int32_t>(line);
}

bool Gtr::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_         = data;
    size_         = size < kMaxSize ? size : kMaxSize;
    addr_         = le16(data + 5);
    positions_    = data[0x125];
    header_       = kHeader + positions_;
    v10_          = data[4] == 0x10;
    uint32_t used = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        used |= 1u << (data[kHeader + i] / 6u);
    }

    // Конец задействованных данных (учёт ZXTune): заголовок с позициями,
    // потоки каналов, сэмплы, орнаменты.
    uint32_t end          = header_;
    uint32_t used_samples = 1u << 0, used_orns = 1u << 0;
    bool any_pattern = false, notes = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, rows_, &used_samples, &used_orns, &notes, &end);
        if (lines < 0) return false;
        any_pattern = any_pattern || lines >= static_cast<int32_t>(kMinRows);
    }
    // Сэмпла 15 в таблице нет: ZXTune такой файл отвергает.
    if (!any_pattern || !notes || (used_samples >> 15) != 0) return false;

    // Сэмпл: адрес обязан быть в данных за заголовком; длина и петля кратны
    // 4 байтам, длина 0 - 256 байт; обрезанный концом файла - уместившиеся
    // строки. Хоть один обязан звучать.
    bool sounds = false;
    for (uint32_t i = 0; i < 15; ++i) {
        if ((used_samples & (1u << i)) == 0) continue;
        const uint32_t word = le16(data + 0x27 + 2 * i);
        if (word == 0 || word < addr_) return false;
        const uint32_t off = word - addr_;
        if (off < header_ || off + 2u > size_ || data[off] % 4u != 0 || data[off + 1] % 4u != 0) return false;
        Object& o            = samples_[i];
        const uint32_t lines = (data[off + 1] != 0 ? data[off + 1] : 256u) / 4u;
        const uint32_t need  = 2u + lines * 4u;
        const uint32_t avail = size_ - off;
        o.lines              = data + off + 2;
        o.parsed = o.size = need <= avail ? lines : (avail - 2u) / 4u;
        o.loop            = data[off] / 4u < o.size ? data[off] / 4u : o.size;
        end               = off + (need <= avail ? need : avail) > end ? off + (need <= avail ? need : avail) : end;
        for (uint32_t k = 0; k < o.size && !sounds; ++k) {
            const uint8_t* l = o.lines + 4u * (k % 64u);
            sounds           = ((l[1] & 0x20) == 0 && l[0] != 0) || (l[1] & 0x40) == 0;
        }
    }
    if (!sounds) return false;
    // Орнамент: адрес 0 - одна строка из первого байта файла; заголовок за
    // концом - пустой; обрезанный - уместившиеся строки, длина заявленная.
    for (uint32_t i = 0; i < 16; ++i) {
        if ((used_orns & (1u << i)) == 0) continue;
        Object& o           = orns_[i];
        const uint32_t word = le16(data + 0x45 + 2 * i);
        if (word == 0) {
            o.lines = data;
            o.size = o.parsed = 1;
            continue;
        }
        if (word < addr_ || word - addr_ < header_) return false;
        const uint32_t off = word - addr_;
        if (off + 2u > size_) continue;
        const uint32_t need  = 2u + data[off + 1];
        const uint32_t avail = size_ - off;
        o.lines              = data + off + 2;
        o.size               = data[off + 1];
        o.parsed             = need <= avail ? o.size : avail - 2u;
        o.loop               = data[off] < o.parsed ? data[off] : o.parsed;
        end                  = off + (need <= avail ? need : avail) > end ? off + (need <= avail ? need : avail) : end;
    }
    if (end < kMinSize || end + addr_ > 0x10000) return false;
    enter(0);
    return true;
}

void Gtr::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kHeader + pos] / 6u, rows_, nullptr, nullptr, nullptr, nullptr);
    line_  = 0;
    quirk_ = 0;
}

void Gtr::frame(ChipRegs& out) {
    regs_.env  = false;
    regs_.r[7] = 0;
    if (quirk_ == 0 && line_ < rows_.size) {
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t at = rows_.cell[line_][c];
            if (at == 0) continue;
            Cell cell;
            uint32_t period = 0;
            decode(at, cell, period);
            new_cell(ch_[c], cell);
        }
    }
    // Шум общий: OR шума строк всех звучащих каналов, R6 - каждый кадр.
    uint32_t noise = 0;
    for (uint32_t c = 0; c < 3; ++c) {
        synth(ch_[c], c, noise);
    }
    regs_.r[6] = static_cast<uint8_t>(noise & 31u);
    out        = regs_;
    // Темп - только из заголовка.
    if (++quirk_ < data_[0]) return;
    quirk_ = 0;
    if (++line_ < rows_.size) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(data_[0x126] < positions_ ? data_[0x126] : 0u);
}

// Ячейка на первом кадре строки.
void Gtr::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    if (cell.note >= 0) {
        c.note    = cell.note;
        c.pos_smp = c.pos_orn = 0;
    }
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.orn >= 0) {
        c.orn     = static_cast<uint32_t>(cell.orn);
        c.pos_orn = 0;
    }
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        if (k.type == Envelope) {
            regs_.r[13] = static_cast<uint8_t>(k.p1);
            regs_.r[11] = static_cast<uint8_t>(k.p2);
            regs_.r[12] = 0;
            regs_.env   = true;
            c.envelope  = true;
        } else {
            c.envelope = false;
        }
    }
}

// Кадр канала.
void Gtr::synth(Chan& c, uint32_t index, uint32_t& noise) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[8 + index]  = 0;
        regs[7]         |= static_cast<uint8_t>(9u << index);
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка по умолчанию: тишина, тон и шум выключены, огибающая разрешена.
    uint8_t line[4] = {0, 0xE0, 0, 0};
    if (c.pos_smp < smp.parsed) std::memcpy(line, smp.lines + 4u * (c.pos_smp % 64u), 4);
    int32_t note = c.note + (c.pos_orn < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xFFu]) : 0);
    note         = note < 0 ? 0 : note > 95 ? 95 : note;

    const uint32_t tone = (note_period(kProTracker3St, note) + static_cast<uint32_t>(line[2] | line[3] << 8)) & 0xFFFu;
    regs[2 * index]     = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1] = static_cast<uint8_t>(tone >> 8);
    if ((line[1] & 0x20u) != 0) regs[7] |= static_cast<uint8_t>(1u << index);
    const uint32_t level = line[0] > c.volume ? line[0] - c.volume : 0u;
    regs[8 + index]      = static_cast<uint8_t>(level & 15u);
    if (c.envelope && (line[1] & 0x80u) != 0) regs[8 + index] |= 0x10u;
    noise |= line[1] & 31u;
    if ((line[1] & 0x40u) != 0) regs[7] |= static_cast<uint8_t>(8u << index);
    if (++c.pos_smp >= smp.size) c.pos_smp = smp.loop;
    if (++c.pos_orn >= orn.size) c.pos_orn = orn.loop;
}

void Gtr::title(char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ != nullptr) ascii_field(data_ + 7, 32, out, cap);
}

} // namespace soundsinth::chiptune
