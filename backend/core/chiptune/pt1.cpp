// SPDX-License-Identifier: MIT
#include "core/chiptune/pt1.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kPositions   = 99; // байт до списка позиций
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kMinRows     = 5;
constexpr uint32_t kRows        = 64; // строк разбора паттерна; пропуск идёт дальше
constexpr uint32_t kMinSize     = 256;
constexpr uint32_t kOrnLines    = 64;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

// Виды команд ячейки.
enum Cmd : uint8_t { Envelope, EnvelopeOff };

} // namespace

// Ячейка канала: нота или пауза, номера, громкость, команды огибающей в
// порядке исполнения и скорость (-1 - нет).
struct Pt1::Cell {
    struct Command {
        uint8_t type;
        int32_t p1, p2;
    };
    int32_t note   = -1;
    int8_t enabled = -1; // 1 - нота, 0 - пауза, -1 - ни то ни другое
    int8_t sample  = -1;
    int8_t orn     = -1;
    int8_t volume  = -1;
    int16_t tempo  = -1;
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

bool Pt1::sniff(const uint8_t* d, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || d[0] < 2 || d[0] > 15 || d[1] == 0 || d[2] == 0xFF || d[68] > 1 || d[99] > 0x1F) return false;
    if (d[100] != 0xFF && d[100] > 0x1F) return false;
    for (uint32_t i = 0; i < 32; ++i) {
        if (d[4 + 2 * i] > 0x28) return false; // старшие байты смещений сэмплов и орнаментов
    }
    // Позиции 0..31 до 0xFF; заголовок - позиции и 0xFF, за ним сразу
    // таблица паттернов, и она в данных.
    uint32_t at = kPositions;
    while (at < size && d[at] != 0xFF) {
        if (d[at] >= kMaxPatterns) return false;
        ++at;
    }
    const uint32_t header = at + 1u;
    return at < size && header >= kPositions + 2u && header <= kPositions + 256u && le16(d + 67) == header && header < size;
}

// Ячейка с байта at; возвращает начало следующей.
uint32_t Pt1::decode(uint32_t at, Cell& cell, uint32_t& period) const {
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
        } else if (cmd == 0x80) {
            cell.enabled = 0;
            break;
        } else if (cmd == 0x81) {
            cell.put(EnvelopeOff);
        } else if (cmd <= 0x8F) {
            const uint32_t lo = at < size_ ? data_[at] : 0u, hi = at + 1u < size_ ? data_[at + 1] : 0u;
            cell.put(Envelope, static_cast<int32_t>(cmd - 0x81), static_cast<int32_t>(lo | hi << 8));
            at += 2;
        } else if (cmd == 0x90) {
            break;
        } else if (cmd <= 0xA0) {
            cell.tempo = static_cast<int16_t>(cmd - 0x91);
        } else if (cmd <= 0xB0) {
            cell.volume = static_cast<int8_t>(cmd - 0xA1);
        } else {
            period = cmd - 0xB1;
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой
// строки. Конец - канал A ждёт ячейку и видит 0xFF, либо ждущий канал за
// концом данных; длина тогда не меньше 5. Без конца за 64 строки длина -
// последняя разобранная строка + 1. -1 - поток канала вне данных, иначе
// номер строки на выходе. end - конец задействованных данных каналов.
int32_t Pt1::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns, uint32_t* end) const {
    const uint32_t entry = pat_off_ + pattern * 6u;
    if (entry + 6u > size_) return -1;
    uint32_t at[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = le16(data_ + entry + 2u * c);
        if (at[c] < min_cell_ || at[c] >= size_) return -1;
    }
    std::memset(rows.cell, 0, sizeof(rows.cell));
    std::memset(rows.tempo, 0, sizeof(rows.tempo));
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
            // Скорость - свойство строки: последний по каналам код.
            if (cell.tempo >= 0) rows.tempo[line] = static_cast<uint8_t>(cell.tempo);
            if (used_samples != nullptr && cell.sample >= 0) *used_samples |= 1u << cell.sample;
            if (used_orns != nullptr && cell.orn >= 0) *used_orns |= 1u << cell.orn;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    for (uint32_t c = 0; end != nullptr && c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        *end                = stop > *end ? stop : *end;
    }
    return static_cast<int32_t>(line);
}

bool Pt1::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_    = data;
    size_    = size < kMaxSize ? size : kMaxSize;
    pat_off_ = le16(data + 67);
    while (data[kPositions + positions_] != 0xFF) {
        ++positions_;
    }
    uint32_t used = 0, max_pat = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        const uint32_t p  = data[kPositions + i];
        used             |= 1u << p;
        max_pat           = p > max_pat ? p : max_pat;
    }
    min_cell_ = pat_off_ + max_pat * 6u;

    // Конец задействованных данных (учёт ZXTune): заголовок, записи
    // паттернов, потоки каналов, сэмплы, орнаменты.
    uint32_t end          = pat_off_;
    uint32_t used_samples = 1u << 0, used_orns = 1u << 0;
    bool any_pattern = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, rows_, &used_samples, &used_orns, &end);
        if (lines < 0) return false;
        end         = pat_off_ + p * 6u + 6u > end ? pat_off_ + p * 6u + 6u : end;
        any_pattern = any_pattern || lines >= static_cast<int32_t>(kMinRows);
    }
    if (!any_pattern) return false;

    // Сэмпл: смещение 0 - одна строка из первых байт файла; заголовок за
    // концом - пустой; обрезанный концом файла - уместившиеся строки,
    // длина заявленная. Хоть один обязан быть в данных целиком или частью.
    bool any_sample = false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((used_samples & (1u << i)) == 0) continue;
        Object& o             = samples_[i];
        const uint32_t offset = le16(data + 3 + 2 * i);
        if (offset == 0) {
            o.lines = data_;
            o.size = o.parsed = 1;
            continue;
        }
        if (offset + 2u > size_) continue;
        o.lines              = data_ + offset + 2;
        o.size               = data_[offset];
        o.loop               = data_[offset + 1] < o.size ? data_[offset + 1] : o.size;
        const uint32_t need  = 2u + (o.size * 3u < 256u ? o.size * 3u : 256u);
        const uint32_t avail = size_ - offset;
        o.parsed             = need <= avail ? o.size : (avail - 2u) / 3u;
        end                  = offset + (need <= avail ? need : avail) > end ? offset + (need <= avail ? need : avail) : end;
        any_sample           = true;
    }
    if (!any_sample) return false;
    // Орнамент - 64 байта сдвига ноты без длины и петли; индексируется строкой сэмпла.
    for (uint32_t i = 0; i < 16; ++i) {
        if ((used_orns & (1u << i)) == 0) continue;
        Object& o             = orns_[i];
        const uint32_t offset = le16(data + 35 + 2 * i);
        if (offset == 0) {
            o.lines = data_;
            o.size = o.parsed = 1;
            continue;
        }
        if (offset >= size_) continue;
        const uint32_t avail = size_ - offset;
        o.lines              = data_ + offset;
        o.size               = kOrnLines;
        o.parsed             = avail >= kOrnLines ? kOrnLines : avail - 1u;
        end                  = offset + (avail >= kOrnLines ? kOrnLines : avail) > end ? offset + (avail >= kOrnLines ? kOrnLines : avail) : end;
    }
    if (end < kMinSize) return false;
    tempo_ = data[0];
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость из строки 0 берётся сразу,
// значение 0 скорость не меняет.
void Pt1::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kPositions + pos], rows_, nullptr, nullptr, nullptr);
    line_  = 0;
    quirk_ = 0;
    if (rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
    const uint32_t loop = data_[2];
    if (pos == loop && loop_temp_ == 0) loop_temp_ = tempo_;
}

void Pt1::frame(ChipRegs& out) {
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
    for (uint32_t c = 0; c < 3; ++c) {
        synth(ch_[c], c);
    }
    out = regs_;
    if (++quirk_ < tempo_) return;
    quirk_ = 0;
    if (++line_ < rows_.size) {
        if (rows_.tempo[line_] != 0) tempo_ = rows_.tempo[line_];
        return;
    }
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    // Петля: скорость - та, что была на первом входе в позицию петли.
    ++loops_;
    const uint32_t saved = loop_temp_;
    enter(data_[2] < positions_ ? data_[2] : 0u);
    if (saved != 0) tempo_ = saved;
}

// Ячейка на первом кадре строки.
void Pt1::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    if (cell.note >= 0) {
        c.note = cell.note;
        c.pos  = 0;
    }
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.orn >= 0) c.orn = static_cast<uint32_t>(cell.orn);
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        if (k.type == Envelope) {
            regs_.r[13] = static_cast<uint8_t>(k.p1);
            regs_.r[11] = static_cast<uint8_t>(k.p2 & 0xFF);
            regs_.r[12] = static_cast<uint8_t>(k.p2 >> 8);
            regs_.env   = true;
            c.envelope  = true;
        } else {
            c.envelope = false;
        }
    }
}

// Кадр канала.
void Pt1::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[8 + index] = 0;
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка по умолчанию: тишина, тон и шум выключены. Смещение байта в
    // строках 8-битное: строка 85 - байты 255, 0, 1.
    uint8_t line[3] = {0, 0xC0, 0};
    if (c.pos < smp.parsed) {
        for (uint32_t i = 0; i < 3; ++i) {
            line[i] = smp.lines[(c.pos * 3u + i) & 0xFFu];
        }
    }
    const int32_t vib = ((line[0] & 0xF0) << 4 | line[2]) * ((line[1] & 0x20u) != 0 ? 1 : -1);
    int32_t note      = c.note + (c.pos < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos]) : 0);
    note              = note < 0 ? 0 : note > 95 ? 95 : note;

    // Нота 46: +1 даёт период 0x10B вместо 0x10A, как у ZXTune.
    const uint32_t tone = static_cast<uint32_t>(note_period(kProTracker3St, note) + vib + (note == 46 ? 1 : 0)) & 0xFFFu;
    regs[2 * index]     = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1] = static_cast<uint8_t>(tone >> 8);
    if ((line[1] & 0x40u) != 0) regs[7] |= static_cast<uint8_t>(1u << index);
    const uint32_t level = line[0] & 15u;
    regs[8 + index]      = static_cast<uint8_t>(((c.volume * 17u + (c.volume > 7 ? 1u : 0u)) * level + 128u) / 256u);
    if (c.envelope) regs[8 + index] |= 0x10u;
    if ((line[1] & 0x80u) == 0) {
        regs[6] = static_cast<uint8_t>(line[1] & 31u);
    } else {
        regs[7] |= static_cast<uint8_t>(8u << index);
    }
    if (++c.pos >= smp.size) c.pos = smp.loop;
}

void Pt1::title(char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ != nullptr) ascii_field(data_ + 69, 30, out, cap);
}

} // namespace soundsinth::chiptune
