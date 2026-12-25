// SPDX-License-Identifier: MIT
#include "core/chiptune/pt1.h"

#include <cstring>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kPositions   = 99; // байт до списка позиций
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kMinRows     = 5;
constexpr uint32_t kRows        = 64; // строк разбора паттерна; пропуск идёт дальше
constexpr uint32_t kMinSize     = 256;
constexpr uint32_t kOrnLines    = 64;
// Поля заголовка: темп, позиция петли, таблицы сэмплов и орнаментов (16
// слов), начало паттернов, название.
constexpr uint32_t kTempoAt    = 0;
constexpr uint32_t kLoopAt     = 2;
constexpr uint32_t kSamplesAt  = 3;
constexpr uint32_t kOrnsAt     = 35;
constexpr uint32_t kPatternsAt = 67;
constexpr uint32_t kTitleAt    = 69;

using util::le16;

} // namespace

// Ячейка канала: нота или пауза, номера, громкость, огибающая и скорость
// (-1 - нет).
struct Pt1::Cell {
    int32_t note        = -1;
    int8_t enabled      = -1; // 1 - нота, 0 - пауза, -1 - ни то ни другое
    int8_t sample       = -1;
    int8_t orn          = -1;
    int8_t volume       = -1;
    int16_t tempo       = -1;
    int8_t env_shape    = -1; // форма огибающей, -1 - команды нет
    uint16_t env_period = 0;
    int8_t env_on       = -1; // последняя команда: 1 - огибающая, 0 - выключить, -1 - нет
};

bool Pt1::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || data[kTempoAt] < 2 || data[kTempoAt] > 15 || data[1] == 0 || data[kLoopAt] == 0xff || data[kPatternsAt + 1] > 1 ||
        data[kPositions] > 0x1f) {
        return false;
    }
    if (data[kPositions + 1] != 0xff && data[kPositions + 1] > 0x1f) return false;
    for (uint32_t i = 0; i < 32; ++i) {
        if (data[4 + 2 * i] > 0x28) return false; // старшие байты смещений сэмплов и орнаментов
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

// Ячейка с байта at; возвращает начало следующей.
uint32_t Pt1::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x5f) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd);
            break;
        }
        if (cmd <= 0x6f) {
            cell.sample = static_cast<int8_t>(cmd - 0x60);
        } else if (cmd <= 0x7f) {
            cell.orn = static_cast<int8_t>(cmd - 0x70);
        } else if (cmd == 0x80) {
            cell.enabled = 0;
            break;
        } else if (cmd == 0x81) {
            cell.env_on = 0;
        } else if (cmd <= 0x8f) {
            const uint32_t lo = byte(at), hi = byte(at + 1);
            cell.env_shape   = static_cast<int8_t>(cmd - 0x81);
            cell.env_period  = static_cast<uint16_t>(lo | hi << 8);
            cell.env_on      = 1;
            at              += 2;
        } else if (cmd == 0x90) {
            break;
        } else if (cmd <= 0xa0) {
            cell.tempo = static_cast<int16_t>(cmd - 0x91);
        } else if (cmd <= 0xb0) {
            cell.volume = static_cast<int8_t>(cmd - 0xa1);
        } else {
            period = cmd - 0xb1;
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой
// строки. Конец - канал A ждёт ячейку и видит 0xFF, либо ждущий канал за
// концом данных; длина тогда не меньше 5. Без конца за 64 строки длина -
// последняя разобранная строка + 1. -1 - поток канала вне данных, иначе
// номер строки на выходе. end - конец задействованных данных каналов.
int32_t Pt1::scan(uint32_t pattern, Rows& rows, ScanUse* use) const {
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
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0xff))) has = false;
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
            if (use != nullptr && cell.sample >= 0) use->samples |= 1u << cell.sample;
            if (use != nullptr && cell.orn >= 0) use->orns |= 1u << cell.orn;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    for (uint32_t c = 0; use != nullptr && c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        use->end            = stop > use->end ? stop : use->end;
    }
    return static_cast<int32_t>(line);
}

// Сэмпл: смещение 0 - одна строка из первых байт файла; заголовок за
// концом - пустой; обрезанный концом файла - уместившиеся строки, длина
// заявленная. true - сэмпл в данных целиком или частью.
bool Pt1::sample(uint32_t offset, Object& o, uint32_t& end) const {
    if (offset == 0) {
        o.lines = data_;
        o.size = o.parsed = 1;
        return false;
    }
    if (offset + 2u > size_) return false;
    o.lines              = data_ + offset + 2;
    o.size               = data_[offset];
    o.loop               = data_[offset + 1] < o.size ? data_[offset + 1] : o.size;
    const uint32_t need  = 2u + (o.size * 3u < 256u ? o.size * 3u : 256u);
    const uint32_t avail = size_ - offset;
    o.parsed             = need <= avail ? o.size : (avail - 2u) / 3u;
    extend_end(end, offset + (need <= avail ? need : avail));
    return true;
}

// Орнамент - 64 байта сдвига ноты без длины и петли; индексируется строкой
// сэмпла. Смещение 0 - одна строка, за концом файла - пустой.
void Pt1::orn(uint32_t offset, Object& o, uint32_t& end) const {
    if (offset == 0) {
        o.lines = data_;
        o.size = o.parsed = 1;
        return;
    }
    if (offset >= size_) return;
    const uint32_t avail = size_ - offset;
    o.lines              = data_ + offset;
    o.size               = kOrnLines;
    o.parsed             = avail >= kOrnLines ? kOrnLines : avail - 1u;
    extend_end(end, offset + (avail >= kOrnLines ? kOrnLines : avail));
}

bool Pt1::open(const uint8_t* data, uint32_t size) {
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

    // Конец задействованных данных (учёт ZXTune): заголовок, записи
    // паттернов, потоки каналов, сэмплы, орнаменты.
    ScanUse use{1u << 0, 1u << 0, pat_off_};
    bool any_pattern = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, rows_, &use);
        if (lines < 0) return false;
        extend_end(use.end, pat_off_ + p * 6u + 6u);
        any_pattern = any_pattern || lines >= static_cast<int32_t>(kMinRows);
    }
    if (!any_pattern) return false;

    // Хоть один сэмпл обязан быть в данных целиком или частью.
    bool any_sample = false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((use.samples & (1u << i)) != 0) any_sample = sample(le16(data + kSamplesAt + 2 * i), samples_[i], use.end) || any_sample;
    }
    if (!any_sample) return false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((use.orns & (1u << i)) != 0) orn(le16(data + kOrnsAt + 2 * i), orns_[i], use.end);
    }
    if (use.end < kMinSize) return false;
    tempo_ = data[kTempoAt];
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость из строки 0 берётся сразу,
// значение 0 скорость не меняет.
void Pt1::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kPositions + pos], rows_, nullptr);
    line_ = 0;
    tick_ = 0;
    if (rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
    const uint32_t loop = data_[kLoopAt];
    if (pos == loop && loop_tempo_ == 0) loop_tempo_ = tempo_;
}

void Pt1::frame(ChipRegs& out) {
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
    // Петля: скорость - та, что была на первом входе в позицию петли.
    ++loops_;
    const uint32_t saved = loop_tempo_;
    enter(data_[kLoopAt] < positions_ ? data_[kLoopAt] : 0u);
    if (saved != 0) tempo_ = saved;
}

// Ячейка на первом кадре строки.
void Pt1::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    // У плеера состояние канала - один байт (#FF пауза, #10 огибающая): пауза
    // снимает огибающую, следующая нота без команды играет без неё.
    if (cell.enabled == 0) c.envelope = false;
    if (cell.note >= 0) {
        c.note        = cell.note;
        c.smp_orn_pos = 0;
    }
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.orn >= 0) c.orn = static_cast<uint32_t>(cell.orn);
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    if (cell.env_shape >= 0) {
        regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(cell.env_shape);
        regs_.set_env_period(cell.env_period);
        regs_.env = true;
    }
    if (cell.env_on >= 0) c.envelope = cell.env_on != 0;
}

// Кадр канала.
void Pt1::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[kAyRegVolumeA + index] = 0;
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка по умолчанию: тишина, тон и шум выключены. Смещение байта в
    // строках 8-битное: строка 85 - байты 255, 0, 1.
    uint8_t line[3] = {0, 0xc0, 0};
    if (c.smp_orn_pos < smp.parsed) {
        for (uint32_t i = 0; i < 3; ++i) {
            line[i] = smp.lines[(c.smp_orn_pos * 3u + i) & 0xffu];
        }
    }
    const int32_t tone_offset = ((line[0] & 0xf0u) << 4 | line[2]) * ((line[1] & 0x20u) != 0 ? 1 : -1);
    // Прижим к 0..95 - в note_period; 0 и 95 - не 46.
    const int32_t note = c.note + (c.smp_orn_pos < orn.parsed ? static_cast<int8_t>(orn.lines[c.smp_orn_pos]) : 0);

    // Нота 46: +1 даёт период 0x10B вместо 0x10A, как у ZXTune.
    const uint32_t tone = static_cast<uint32_t>(note_period(kProTracker3St, note) + tone_offset + (note == 46 ? 1 : 0)) & 0xfffu;
    regs_.set_tone(index, tone);
    if ((line[1] & 0x40u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    const uint32_t level        = line[0] & 0x0fu;
    regs[kAyRegVolumeA + index] = pt_volume(c.volume, level, true);
    if (c.envelope) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    if ((line[1] & 0x80u) == 0) {
        regs[kAyRegNoise] = static_cast<uint8_t>(line[1] & 0x1fu);
    } else {
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    }
    if (++c.smp_orn_pos >= smp.size) c.smp_orn_pos = smp.loop;
}

// Название; автора формат не хранит - author даёт пустую строку.
void Pt1::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (author) return;
    if (data_ != nullptr) ascii_field(data_ + kTitleAt, 30, out, cap);
}

} // namespace soundsinth::chiptune
