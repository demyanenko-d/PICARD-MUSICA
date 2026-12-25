// SPDX-License-Identifier: MIT
#include "core/chiptune/pt2.h"

#include <cstring>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kPositions   = 131; // байт до списка позиций
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kMinRows     = 5;
constexpr uint32_t kRows        = 64; // строк разбора паттерна; пропуск идёт дальше
// Поля заголовка: темп, позиция петли, таблицы сэмплов (32 слова) и
// орнаментов (16), начало паттернов, название.
constexpr uint32_t kTempoAt    = 0;
constexpr uint32_t kLoopAt     = 2;
constexpr uint32_t kSamplesAt  = 3;
constexpr uint32_t kOrnsAt     = 67;
constexpr uint32_t kPatternsAt = 99;
constexpr uint32_t kTitleAt    = 101;

using util::le16;

// Виды команд ячейки.
enum class Cmd : uint8_t { Gliss, GlissNote, NoGliss, Envelope, EnvelopeOff, NoiseAdd };

} // namespace

// Ячейка канала: нота или пауза, номера, команды в порядке исполнения и
// скорость (-1 - нет кода 0x0F).
struct Pt2::Cell {
    struct Command {
        Cmd type;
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
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::NoiseAdd) + 1u, "a cell holds one command of each kind");

    Command* find(Cmd type) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) return &cmd[i];
        }
        return nullptr;
    }
    const Command* find(Cmd type) const { return const_cast<Cell*>(this)->find(type); }
    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(Cmd type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
    // Повтор вида обновляет прежнюю на её месте.
    void update(Cmd type, int32_t p2) {
        if (Command* c = find(type)) {
            c->p2 = p2;
        } else {
            put(type, 0, p2);
        }
    }
};

bool Pt2::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kPositions + 2u || data[kTempoAt] < 2 || data[1] == 0 || data[kLoopAt] == 0xff || data[kPatternsAt + 1] > 1) return false;
    for (uint32_t i = 0; i < 48; ++i) {
        if (data[4 + 2 * i] > 0x36) return false; // старшие байты смещений сэмплов и орнаментов
    }
    // Позиции 0..31 до 0xFF; заголовок - позиции и 0xFF, его длина - слово
    // таблицы паттернов (она в данных): позиции проверяются до неё, первый
    // 0xFF - ровно на её конце.
    const uint32_t header = le16(data + kPatternsAt);
    if (header < kPositions + 2u || header > kPositions + 256u || header >= size || data[header - 1u] != 0xff) return false;
    for (uint32_t at = kPositions; at + 1u < header; ++at) {
        if (data[at] >= kMaxPatterns) return false; // и не 0xFF
    }
    return true;
}

Pt2::Object Pt2::object(uint32_t offset, uint32_t line_bytes) const {
    Object o;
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
    return o;
}

// Ячейка с байта at; возвращает начало следующей.
uint32_t Pt2::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd == 0) continue;
        if (cmd >= 0xe1) {
            cell.sample = static_cast<int8_t>(cmd - 0xe0);
        } else if (cmd == 0xe0) {
            cell.enabled = 0;
            break;
        } else if (cmd >= 0x80) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd - 0x80);
            break;
        } else if (cmd == 0x7f) {
            cell.put(Cmd::EnvelopeOff);
        } else if (cmd >= 0x71) {
            cell.put(Cmd::Envelope, static_cast<int32_t>(cmd - 0x70), byte(at) | byte(at + 1) << 8);
            at += 2;
        } else if (cmd == 0x70) {
            break;
        } else if (cmd >= 0x60) {
            cell.orn = static_cast<int8_t>(cmd - 0x60);
        } else if (cmd >= 0x20) {
            period = cmd - 0x20;
        } else if (cmd >= 0x10) {
            cell.volume = static_cast<int8_t>(cmd - 0x10);
        } else if (cmd == 0x0f) {
            cell.tempo = byte(at++);
        } else if (cmd == 0x0e) {
            cell.put(Cmd::Gliss, 0, static_cast<int8_t>(byte(at++)));
        } else if (cmd == 0x0d) { // предел отбрасывается, как в ZXTune
            cell.put(Cmd::GlissNote, 0, static_cast<int8_t>(byte(at)));
            at += 3;
        } else if (cmd == 0x0c) {
            cell.put(Cmd::NoGliss);
        } else {
            cell.update(Cmd::NoiseAdd, static_cast<int8_t>(byte(at++)));
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой
// строки. Конец - канал A ждёт ячейку и видит 0x00, либо ждущий канал за
// концом данных; длина тогда не меньше 5. Без конца за 64 строки длина -
// последняя разобранная строка + 1. -1 - поток канала вне данных, иначе
// номер строки на выходе.
int32_t Pt2::scan(uint32_t pattern, Rows& rows, ScanUse* use, Skip* carry) const {
    const uint32_t entry = pat_off_ + pattern * 6u;
    if (entry + 6u > size_) return -1;
    Skip s = carry != nullptr ? *carry : Skip{};
    uint32_t at[3], *const period = s.period, *const counter = s.counter;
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
            if (use != nullptr && cell.sample >= 0) use->samples |= 1u << cell.sample;
            if (use != nullptr && cell.orn >= 0) use->orns |= 1u << cell.orn;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    if (carry != nullptr) *carry = s;
    return static_cast<int32_t>(line);
}

bool Pt2::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_    = data;
    size_    = size < kMaxSize ? size : kMaxSize;
    pat_off_ = le16(data + kPatternsAt);
    while (data[kPositions + positions_] != 0xff) {
        ++positions_;
    }
    uint32_t used = 0, max_pat = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        const uint32_t p  = data[kPositions + i];
        used             |= 1u << p;
        max_pat           = p > max_pat ? p : max_pat;
    }
    min_cell_ = pat_off_ + max_pat * 6u;

    ScanUse use{1u << 1, 1u << 0};
    bool any_pattern = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, rows_, &use);
        if (lines < 0) return false;
        any_pattern = any_pattern || lines >= static_cast<int32_t>(kMinRows);
    }
    if (!any_pattern) return false;

    // Хоть один сэмпл обязан быть в данных, целиком или частью.
    bool any_sample = false;
    for (uint32_t i = 0; i < 32; ++i) {
        if ((use.samples & (1u << i)) == 0) continue;
        const uint32_t at = le16(data + kSamplesAt + 2 * i);
        samples_[i]       = object(at, 3);
        // В данных: не смещение 0 (строка с начала файла) и заголовок в файле.
        any_sample = any_sample || (at != 0 && at + 2u <= size_);
    }
    if (!any_sample) return false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((use.orns & (1u << i)) != 0) orns_[i] = object(le16(data + kOrnsAt + 2 * i), 1);
    }
    tempo_ = data[kTempoAt];
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость из строки 0 берётся сразу,
// значение 0 скорость не меняет.
void Pt2::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kPositions + pos], rows_, nullptr, &skip_);
    line_ = 0;
    tick_ = 0;
    if (rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
}

void Pt2::frame(ChipRegs& out) {
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    if (tick_ == 0 && line_ < rows_.size) {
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
    if (++tick_ < tempo_) return;
    tick_ = 0;
    if (++line_ < rows_.size) {
        if (rows_.tempo[line_] != 0) tempo_ = rows_.tempo[line_];
        return;
    }
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    // Петля. Повтор с середины - как PT2Play на Z80 (CHECKLP, Delay не
    // трогается): текущая скорость остаётся. Повтор с позиции 0 - скорость
    // заголовка, как на первом входе.
    ++loops_;
    const uint32_t loop = data_[kLoopAt];
    if (loop == 0) tempo_ = data_[kTempoAt];
    enter(loop < positions_ ? loop : 0u);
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
        if (!cell.find(Cmd::GlissNote)) c.prev = cell.note;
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
            case Cmd::Envelope:
                regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(k.p1);
                regs_.set_env_period(static_cast<uint32_t>(k.p2));
                regs_.env  = true;
                c.envelope = true;
                break;
            case Cmd::EnvelopeOff:
                c.envelope = false;
                break;
            case Cmd::NoiseAdd:
                c.noise = k.p2;
                break;
            case Cmd::GlissNote: {
                // Как PT2Play Булбы: предел из файла отбрасывается, знак шага - по
                // разнице нот (компилятор в первой ноте паттерна считает её от C-1).
                // Шаг -128 остаётся -128, как NEG на Z80.
                const int32_t range = note_period(kProTracker2, c.note) - note_period(kProTracker2, c.prev);
                const int32_t step  = k.p2 < 0 && k.p2 != -128 ? -k.p2 : k.p2;
                c.sliding           = 0;
                c.gliss             = range >= 0 || k.p2 == -128 ? step : -step;
                c.target            = c.note;
                break;
            }
            case Cmd::Gliss:
                c.gliss  = k.p2;
                c.target = -1;
                break;
            case Cmd::NoGliss:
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
        regs[kAyRegVolumeA + index] = 0;
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка сэмпла по умолчанию: тишина, тон и шум выключены.
    // Смещение байта в строках 8-битное: строка 85 - байты 255, 0, 1.
    uint8_t line[3] = {3, 0, 0};
    if (c.pos_smp < smp.parsed) {
        for (uint32_t i = 0; i < 3; ++i) {
            line[i] = smp.lines[(c.pos_smp * 3u + i) & 0xffu];
        }
    }
    const int32_t tone_offset = ((line[1] & 0x0fu) << 8 | line[2]) * ((line[0] & 4u) != 0 ? 1 : -1);
    const int32_t orn_shift   = c.pos_orn < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xffu]) : 0;

    const uint32_t tone = static_cast<uint32_t>(note_period(kProTracker2, c.prev + orn_shift) + c.sliding + tone_offset) & 0xfffu;
    regs_.set_tone(index, tone);
    if ((line[0] & 2u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    const uint32_t level = line[1] >> 4;
    // С округлением, как таблица PT2Play и INITVOL PT 2.101 (ZXTune - вниз).
    regs[kAyRegVolumeA + index] = pt_volume(c.volume, level, true);
    if (c.envelope) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    if ((line[0] & 1u) == 0) {
        regs[kAyRegNoise] = static_cast<uint8_t>(static_cast<uint32_t>((line[0] >> 3) + c.noise) & 0x1fu);
    } else {
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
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

// Название; автора формат не хранит - author даёт пустую строку.
void Pt2::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (author) return;
    if (data_ != nullptr) ascii_field(data_ + kTitleAt, 30, out, cap);
}

} // namespace soundsinth::chiptune
