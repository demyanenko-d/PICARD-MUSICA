// SPDX-License-Identifier: MIT
#include "core/chiptune/gtr.h"

#include <cstring>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader = 0x127; // заголовок без позиций
// Поля заголовка: темп, версия (0x10..0x12), адрес компиляции, таблицы
// сэмплов (15 слов), орнаментов (16) и паттернов (32 по 3 слова), число
// позиций, позиция петли; позиции - с kHeader.
constexpr uint32_t kTempoAt     = 0;
constexpr uint32_t kVersionAt   = 4;
constexpr uint32_t kAddrAt      = 5;
constexpr uint32_t kSamplesAt   = 0x27;
constexpr uint32_t kOrnsAt      = 0x45;
constexpr uint32_t kPatternsAt  = 0x65;
constexpr uint32_t kPositionsAt = 0x125;
constexpr uint32_t kLoopAt      = 0x126;
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kMinRows     = 4;
constexpr uint32_t kMinSize     = 1500;

using util::le16;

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

} // namespace

// Ячейка канала: нота или пауза, номера, ослабление и огибающая.
struct Gtr::Cell {
    int32_t note        = -1;
    int8_t enabled      = -1; // 1 - нота, 0 - пауза, -1 - ни то ни другое
    int8_t sample       = -1;
    int8_t orn          = -1;
    int8_t attenuation  = -1;
    int8_t env_shape    = -1; // форма огибающей, -1 - команды нет
    uint16_t env_period = 0;
    int8_t env_on       = -1; // последняя команда: 1 - огибающая, 0 - выключить, -1 - нет
};

bool Gtr::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || data[kTempoAt] < 3 || data[kTempoAt] > 15 || data[kVersionAt] < 0x10 || data[kVersionAt] > 0x12 || data[kPositionsAt] == 0 ||
        data[kLoopAt] == 0xff || bad_position(data[kHeader])) {
        return false;
    }
    const uint32_t header = kHeader + data[kPositionsAt];
    if (header >= size) return false;
    for (uint32_t i = 0; i < data[kPositionsAt]; ++i) {
        if (bad_position(data[kHeader + i])) return false;
    }
    // Области: заголовок, первые паттерн, сэмпл и орнамент, конец.
    const uint32_t addr = le16(data + kAddrAt);
    enum { Header, Patterns, Samples, Orns, End, Count };
    const uint32_t a[Count] = {0, area_start(data + kPatternsAt, 96, addr), area_start(data + kSamplesAt, 15, addr), area_start(data + kOrnsAt, 16, addr),
                               size};
    return header + addr < 0x10000 && area_size(a, Header) >= header && area_size(a, End) == kUndefined && area_size(a, Patterns) != 0 &&
           area_size(a, Samples) != 0 && area_size(a, Orns) != 0;
}

// Ячейка с байта at; пропуск строк - заново в каждой
// ячейке. Возвращает начало следующей.
uint32_t Gtr::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    period = 0;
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
            if (!v10_) cell.env_on = 0;
        } else if (cmd <= 0xbf) {
            period = cmd - 0x80;
        } else if (cmd <= 0xcf) {
            const uint32_t tone = byte(at);
            ++at;
            cell.env_shape  = static_cast<int8_t>(cmd - 0xc0);
            cell.env_period = static_cast<uint16_t>(tone);
            cell.env_on     = 1;
        } else if (cmd <= 0xdf) {
            break;
        } else if (cmd == 0xe0) {
            cell.enabled = 0;
            if (!v10_) break;
        } else if (cmd <= 0xef) {
            cell.attenuation = static_cast<int8_t>(15u - (cmd - 0xe0));
        }
    }
    return at;
}

// Проход по паттерну при открытии: сэмплы, орнаменты, конец данных. Конец -
// канал A ждёт ячейку и видит 0xFF, либо ждущий канал за концом данных.
// -1 - начало потока до конца заголовка, иначе номер строки на выходе.
int32_t Gtr::scan(uint32_t pattern, ScanUse& use) const {
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t word = le16(data_ + kPatternsAt + 6 * pattern + 2 * c);
        if (word < header_ + addr_) return -1;
        at[c] = start[c] = word - addr_;
    }
    uint32_t line = 0;
    for (; line < kScanLines; ++line) {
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
        if (!has) break;
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            Cell cell;
            at[c] = decode(at[c], cell, period[c]);
            if (cell.sample >= 0) use.samples |= 1u << cell.sample;
            if (cell.orn >= 0) use.orns |= 1u << cell.orn;
            if (cell.note >= 0) use.notes = true;
            counter[c] = period[c];
        }
    }
    for (uint32_t c = 0; c < 3; ++c) {
        if (start[c] >= size_) continue;
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        use.end             = stop > use.end ? stop : use.end;
    }
    return static_cast<int32_t>(line);
}

// Сэмпл с проверенного смещения: строка 4 байта, длина и петля кратны 4,
// длина 0 - 256 байт; обрезанный концом файла - уместившиеся строки.
Gtr::Object Gtr::sample(uint32_t off, uint32_t& end) const {
    Object o;
    const uint32_t lines = (data_[off + 1] != 0 ? data_[off + 1] : 256u) / 4u;
    const uint32_t need  = 2u + lines * 4u;
    const uint32_t avail = size_ - off;
    o.lines              = data_ + off + 2;
    o.size               = need <= avail ? lines : (avail - 2u) / 4u;
    o.parsed             = o.size;
    o.loop               = data_[off] / 4u < o.size ? data_[off] / 4u : o.size;
    extend_end(end, off + (need <= avail ? need : avail));
    return o;
}

// Орнамент: заголовок за концом файла - пустой; обрезанный - уместившиеся
// строки, длина заявленная.
Gtr::Object Gtr::orn(uint32_t off, uint32_t& end) const {
    Object o;
    if (off + 2u > size_) return o;
    const uint32_t need  = 2u + data_[off + 1];
    const uint32_t avail = size_ - off;
    o.lines              = data_ + off + 2;
    o.size               = data_[off + 1];
    o.parsed             = need <= avail ? o.size : avail - 2u;
    o.loop               = data_[off] < o.parsed ? data_[off] : o.parsed;
    extend_end(end, off + (need <= avail ? need : avail));
    return o;
}

bool Gtr::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_         = data;
    size_         = size < kMaxSize ? size : kMaxSize;
    addr_         = le16(data + kAddrAt);
    positions_    = data[kPositionsAt];
    header_       = kHeader + positions_;
    v10_          = data[kVersionAt] == 0x10;
    uint32_t used = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        used |= 1u << (data[kHeader + i] / 6u);
    }

    // Конец задействованных данных (учёт ZXTune): заголовок с позициями,
    // потоки каналов, сэмплы, орнаменты.
    ScanUse use{1u << 0, 1u << 0, header_};
    bool any_pattern = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const int32_t lines = scan(p, use);
        if (lines < 0) return false;
        any_pattern = any_pattern || lines >= static_cast<int32_t>(kMinRows);
    }
    // Сэмпла 15 в таблице нет: ZXTune такой файл отвергает.
    if (!any_pattern || !use.notes || (use.samples >> 15) != 0) return false;

    // Сэмпл: адрес обязан быть в данных за заголовком; длина и петля кратны
    // 4 байтам, длина 0 - 256 байт; обрезанный концом файла - уместившиеся
    // строки. Хоть один обязан звучать.
    bool sounds = false;
    for (uint32_t i = 0; i < 15; ++i) {
        if ((use.samples & (1u << i)) == 0) continue;
        const uint32_t word = le16(data + kSamplesAt + 2 * i);
        if (word == 0 || word < addr_) return false;
        const uint32_t off = word - addr_;
        if (off < header_ || off + 2u > size_ || data[off] % 4u != 0 || data[off + 1] % 4u != 0) return false;
        const Object& o = samples_[i] = sample(off, use.end);
        for (uint32_t k = 0; k < o.size && !sounds; ++k) {
            const uint8_t* l = o.lines + 4u * (k % 64u);
            sounds           = ((l[1] & 0x20u) == 0 && l[0] != 0) || (l[1] & 0x40u) == 0;
        }
    }
    if (!sounds) return false;
    // Орнамент: адрес 0 - одна строка из первого байта файла.
    for (uint32_t i = 0; i < 16; ++i) {
        if ((use.orns & (1u << i)) == 0) continue;
        Object& o           = orns_[i];
        const uint32_t word = le16(data + kOrnsAt + 2 * i);
        if (word == 0) {
            o.lines = data;
            o.size = o.parsed = 1;
            continue;
        }
        if (word < addr_ || word - addr_ < header_) return false;
        const uint32_t off = word - addr_;
        o                  = orn(off, use.end);
    }
    if (use.end < kMinSize || use.end + addr_ > 0x10000) return false;
    enter(0);
    return true;
}

void Gtr::enter(uint32_t pos) {
    pos_                   = pos;
    line_                  = 0;
    tick_                  = 0;
    const uint32_t pattern = data_[kHeader + pos] / 6u;
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t word = le16(data_ + kPatternsAt + 6 * pattern + 2 * c);
        at_[c]              = word >= header_ + addr_ ? word - addr_ : size_;
        counter_[c] = period_[c] = 0;
    }
    ended_ = false;
}

// Строка начинается, а канал A ждёт ячейку и видит 0xFF (или ждущий канал за
// концом данных): паттерн кончился.
bool Gtr::pattern_end() const {
    for (uint32_t c = 0; c < 3; ++c) {
        if (counter_[c] == 0 && (at_[c] >= size_ || (c == 0 && data_[at_[c]] == 0xff))) return true;
    }
    return false;
}

// Первый кадр строки: ячейки каналов, чей пропуск кончился.
void Gtr::row() {
    if (ended_ || (ended_ = pattern_end())) return;
    for (uint32_t c = 0; c < 3; ++c) {
        if (counter_[c] != 0) {
            --counter_[c];
            continue;
        }
        Cell cell;
        at_[c]      = decode(at_[c], cell, period_[c]);
        counter_[c] = period_[c];
        new_cell(ch_[c], cell);
    }
}

void Gtr::frame(ChipRegs& out) {
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    if (tick_ == 0) row();
    // Шум общий: OR шума строк всех звучащих каналов, R6 - каждый кадр.
    uint32_t noise = 0;
    for (uint32_t c = 0; c < 3; ++c) {
        synth(ch_[c], c, noise);
    }
    regs_.r[kAyRegNoise] = static_cast<uint8_t>(noise & 0x1fu);
    out                  = regs_;
    // Темп - только из заголовка.
    if (++tick_ < data_[kTempoAt]) return;
    tick_ = 0;
    ++line_;
    // Конец паттерна - к строке, на которой канал A увидит 0xFF, но не
    // раньше kMinRows строк.
    if (!ended_ && pattern_end()) ended_ = true;
    if (!ended_ || line_ < kMinRows) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(data_[kLoopAt] < positions_ ? data_[kLoopAt] : 0u);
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
    if (cell.attenuation >= 0) c.attenuation = static_cast<uint32_t>(cell.attenuation);
    if (cell.env_shape >= 0) {
        regs_.r[kAyRegEnvShape]  = static_cast<uint8_t>(cell.env_shape);
        regs_.r[kAyRegEnvFine]   = static_cast<uint8_t>(cell.env_period);
        regs_.r[kAyRegEnvCoarse] = 0;
        regs_.env                = true;
    }
    if (cell.env_on >= 0) c.envelope = cell.env_on != 0;
}

// Кадр канала.
void Gtr::synth(Chan& c, uint32_t index, uint32_t& noise) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[kAyRegVolumeA + index] = 0;
        regs_.mute(index);
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    // Строка по умолчанию: тишина, тон и шум выключены, огибающая разрешена.
    uint8_t line[4] = {0, 0xe0, 0, 0};
    if (c.pos_smp < smp.parsed) std::memcpy(line, smp.lines + 4u * (c.pos_smp % 64u), 4);
    // Прижим ноты к 0..95 - в note_period.
    const int32_t note = c.note + (c.pos_orn < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xffu]) : 0);

    const uint32_t tone = (note_period(kProTracker3St, note) + static_cast<uint32_t>(line[2] | line[3] << 8)) & 0xfffu;
    regs_.set_tone(index, tone);
    if ((line[1] & 0x20u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    const uint32_t level        = line[0] > c.attenuation ? line[0] - c.attenuation : 0u;
    regs[kAyRegVolumeA + index] = static_cast<uint8_t>(level & 0x0fu);
    if (c.envelope && (line[1] & 0x80u) != 0) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    noise |= line[1] & 0x1fu;
    if ((line[1] & 0x40u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    if (++c.pos_smp >= smp.size) c.pos_smp = smp.loop;
    if (++c.pos_orn >= orn.size) c.pos_orn = orn.loop;
}

// Название; автора формат не хранит - author даёт пустую строку.
void Gtr::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (author) return;
    if (data_ != nullptr) ascii_field(data_ + 7, 32, out, cap);
}

} // namespace soundsinth::chiptune
