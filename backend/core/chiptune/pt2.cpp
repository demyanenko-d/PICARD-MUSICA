// SPDX-License-Identifier: MIT
#include "core/chiptune/pt2.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kPositions   = 131; // байт до списка позиций
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kMinRows     = 5;
constexpr uint32_t kRows        = 64; // строк разбора паттерна; пропуск идёт дальше

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

// Виды команд ячейки.
enum Cmd : uint8_t { Gliss, GlissNote, NoGliss, Envelope, EnvelopeOff, NoiseAdd };

} // namespace

// Ячейка канала: нота или пауза, номера, команды в порядке исполнения и
// скорость (-1 - нет кода 0x0F).
struct Pt2::Cell {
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
    Command cmd[6];

    Command* find(uint8_t type) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) return &cmd[i];
        }
        return nullptr;
    }
    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
    // Повтор вида обновляет прежнюю на её месте.
    void update(uint8_t type, int32_t p2) {
        if (Command* c = find(type)) {
            c->p2 = p2;
        } else {
            put(type, 0, p2);
        }
    }
};

bool Pt2::sniff(const uint8_t* d, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kPositions + 2u || d[0] < 2 || d[1] == 0 || d[2] == 0xFF || d[100] > 1) return false;
    for (uint32_t i = 0; i < 48; ++i) {
        if (d[4 + 2 * i] > 0x36) return false; // старшие байты смещений сэмплов и орнаментов
    }
    // Позиции 0..31 до 0xFF; заголовок = позиции и 0xFF, он же начало
    // таблицы паттернов, и она в данных.
    uint32_t at = kPositions;
    while (at < size && d[at] != 0xFF) {
        if (d[at] >= kMaxPatterns) return false;
        ++at;
    }
    const uint32_t header = at + 1u;
    return at < size && header >= kPositions + 2u && header <= kPositions + 256u && le16(d + 99) == header && header < size;
}

Pt2::Object Pt2::object(uint32_t offset, uint32_t line_bytes, bool& whole) const {
    Object o;
    whole = false;
    // Смещение 0 - одна строка с начала файла; заголовок за концом - пустой.
    if (offset == 0) {
        o.lines = data_;
        o.size = o.parsed = 1;
        return o;
    }
    if (offset + 2u > size_) return o;
    const uint8_t* p     = data_ + offset;
    o.lines              = p + 2;
    o.size               = p[0];
    o.loop               = p[1] < o.size ? p[1] : o.size;
    const uint32_t bytes = line_bytes == 3 ? (o.size * 3u < 256u ? o.size * 3u : 256u) : o.size;
    const uint32_t avail = size_ - offset - 2u;
    // Обрезанный концом файла: уместившиеся строки, длина заявленная.
    o.parsed = bytes <= avail ? o.size : avail / line_bytes;
    whole    = true;
    return o;
}

// Ячейка с байта at; возвращает начало следующей.
uint32_t Pt2::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd == 0) continue;
        if (cmd >= 0xE1) {
            cell.sample = static_cast<int8_t>(cmd - 0xE0);
        } else if (cmd == 0xE0) {
            cell.enabled = 0;
            break;
        } else if (cmd >= 0x80) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd - 0x80);
            break;
        } else if (cmd == 0x7F) {
            cell.put(EnvelopeOff);
        } else if (cmd >= 0x71) {
            cell.put(Envelope, static_cast<int32_t>(cmd - 0x70), byte(at) | byte(at + 1) << 8);
            at += 2;
        } else if (cmd == 0x70) {
            break;
        } else if (cmd >= 0x60) {
            cell.orn = static_cast<int8_t>(cmd - 0x60);
        } else if (cmd >= 0x20) {
            period = cmd - 0x20;
        } else if (cmd >= 0x10) {
            cell.volume = static_cast<int8_t>(cmd - 0x10);
        } else if (cmd == 0x0F) {
            cell.tempo = byte(at++);
        } else if (cmd == 0x0E) {
            cell.put(Gliss, 0, static_cast<int8_t>(byte(at++)));
        } else if (cmd == 0x0D) { // предел отбрасывается, как в ZXTune
            cell.put(GlissNote, 0, static_cast<int8_t>(byte(at)));
            at += 3;
        } else if (cmd == 0x0C) {
            cell.put(NoGliss);
        } else {
            cell.update(NoiseAdd, static_cast<int8_t>(byte(at++)));
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой
// строки. Конец - канал A ждёт ячейку и видит 0x00, либо ждущий канал за
// концом данных; длина тогда не меньше 5. Без конца за 64 строки длина -
// последняя разобранная строка + 1. -1 - поток канала вне данных, иначе
// номер строки на выходе.
int32_t Pt2::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns) const {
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
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0))) has = false;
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
            // Скорость - свойство строки: последний по каналам код 0x0F.
            if (cell.tempo >= 0) rows.tempo[line] = static_cast<uint8_t>(cell.tempo);
            if (used_samples != nullptr && cell.sample >= 0) *used_samples |= 1u << cell.sample;
            if (used_orns != nullptr && cell.orn >= 0) *used_orns |= 1u << cell.orn;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    return static_cast<int32_t>(line);
}

bool Pt2::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_    = data;
    size_    = size < kMaxSize ? size : kMaxSize;
    pat_off_ = le16(data + 99);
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

    uint32_t used_samples = 1u << 1, used_orns = 1u << 0;
    bool any_pattern = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, rows_, &used_samples, &used_orns);
        if (lines < 0) return false;
        any_pattern = any_pattern || lines >= static_cast<int32_t>(kMinRows);
    }
    if (!any_pattern) return false;

    // Хоть один сэмпл обязан быть в данных, целиком или частью.
    bool any_sample = false, whole = false;
    for (uint32_t i = 0; i < 32; ++i) {
        if ((used_samples & (1u << i)) == 0) continue;
        samples_[i] = object(le16(data + 3 + 2 * i), 3, whole);
        any_sample  = any_sample || whole;
    }
    if (!any_sample) return false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((used_orns & (1u << i)) != 0) orns_[i] = object(le16(data + 67 + 2 * i), 1, whole);
    }
    tempo_ = data[0];
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость из строки 0 берётся сразу,
// значение 0 скорость не меняет.
void Pt2::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kPositions + pos], rows_, nullptr, nullptr);
    line_  = 0;
    quirk_ = 0;
    if (rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
    const uint32_t loop = data_[2];
    if (pos == loop && loop_temp_ == 0) loop_temp_ = tempo_;
}

void Pt2::frame(ChipRegs& out) {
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
void Pt2::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) {
        c.enabled = cell.enabled != 0;
        if (!c.enabled) {
            c.sliding = c.gliss = 0;
            c.target            = -1;
        }
        c.pos_smp = c.pos_orn = 0;
    }
    if (cell.note >= 0) {
        if (!const_cast<Cell&>(cell).find(GlissNote)) c.prev = cell.note;
        c.note    = cell.note;
        c.sliding = c.gliss = 0;
        c.target            = -1;
    }
    if (cell.sample >= 0) {
        c.sample  = static_cast<uint32_t>(cell.sample);
        c.pos_smp = 0;
    }
    if (cell.orn >= 0) {
        c.orn     = static_cast<uint32_t>(cell.orn);
        c.pos_orn = 0;
    }
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Envelope:
                regs_.r[13] = static_cast<uint8_t>(k.p1);
                regs_.r[11] = static_cast<uint8_t>(k.p2 & 0xFF);
                regs_.r[12] = static_cast<uint8_t>(k.p2 >> 8);
                regs_.env   = true;
                c.envelope  = true;
                break;
            case EnvelopeOff:
                c.envelope = false;
                break;
            case NoiseAdd:
                c.noise = k.p2;
                break;
            case GlissNote:
                c.sliding = 0;
                c.gliss   = k.p2;
                c.target  = c.note;
                break;
            case Gliss:
                c.gliss  = k.p2;
                c.target = -1;
                break;
            case NoGliss:
                c.gliss = 0;
                break;
            default:
                break;
        }
    }
}

// Кадр канала.
void Pt2::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[8 + index] = 0;
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка сэмпла по умолчанию: тишина, тон и шум выключены.
    // Смещение байта в строках 8-битное: строка 85 - байты 255, 0, 1.
    uint8_t line[3] = {3, 0, 0};
    if (c.pos_smp < smp.parsed) {
        for (uint32_t i = 0; i < 3; ++i) {
            line[i] = smp.lines[(c.pos_smp * 3u + i) & 0xFFu];
        }
    }
    const int32_t vib       = ((line[1] & 0x0F) << 8 | line[2]) * ((line[0] & 4u) != 0 ? 1 : -1);
    const int32_t orn_shift = c.pos_orn < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xFFu]) : 0;

    const uint32_t tone = static_cast<uint32_t>(note_period(kProTracker2, c.prev + orn_shift) + c.sliding + vib) & 0xFFFu;
    regs[2 * index]     = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1] = static_cast<uint8_t>(tone >> 8);
    if ((line[0] & 2u) != 0) regs[7] |= static_cast<uint8_t>(1u << index);
    const uint32_t level = line[1] >> 4;
    // Без округления (+128), как у ZXTune.
    regs[8 + index] = static_cast<uint8_t>((c.volume * 17u + (c.volume > 7 ? 1u : 0u)) * level / 256u);
    if (c.envelope) regs[8 + index] |= 0x10u;
    if ((line[0] & 1u) == 0) {
        regs[6] = static_cast<uint8_t>(static_cast<uint32_t>((line[0] >> 3) + c.noise) & 31u);
    } else {
        regs[7] |= static_cast<uint8_t>(8u << index);
    }

    if (c.target >= 0) {
        const int32_t range = note_period(kProTracker2, c.target) - note_period(kProTracker2, c.prev);
        const int32_t rest  = range - (c.sliding + c.gliss);
        if ((c.gliss > 0 && rest <= 0) || (c.gliss < 0 && rest >= 0)) {
            c.note = c.prev = c.target;
            c.target        = -1;
            c.sliding = c.gliss = 0;
        }
    }
    c.sliding += c.gliss;
    if (++c.pos_smp >= smp.size) c.pos_smp = smp.loop;
    if (++c.pos_orn >= orn.size) c.pos_orn = orn.loop;
}

void Pt2::title(char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ != nullptr) ascii_field(data_ + 101, 30, out, cap);
}

} // namespace soundsinth::chiptune
