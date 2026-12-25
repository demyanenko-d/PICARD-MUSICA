// SPDX-License-Identifier: MIT
#include "core/chiptune/stp.h"

#include <cstring>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader  = 10;
constexpr uint32_t kId      = 53;
constexpr uint32_t kMaxSize = 0x2800;
constexpr uint32_t kMinSize = 200;
constexpr uint32_t kMinRows = 5;
// Поля заголовка: темп, слова начал позиций, паттернов, орнаментов и
// сэмплов.
constexpr uint32_t kTempoAt     = 0;
constexpr uint32_t kPositionsAt = 1;
constexpr uint32_t kPatternsAt  = 3;
constexpr uint32_t kOrnsAt      = 5;
constexpr uint32_t kSamplesAt   = 7;

using util::le16;

bool has_id(const uint8_t* d, uint32_t size) {
    return kHeader + kId <= size && std::memcmp(d + kHeader, kKsaId, sizeof(kKsaId) - 1) == 0;
}

// Виды команд ячейки.
enum class Cmd : uint8_t { Envelope, Ornament, Gliss };

} // namespace

struct Stp::Cell {
    struct Command {
        Cmd type;
        int32_t p1, p2;
    };
    static constexpr int32_t kNoNote = -2;
    int32_t note                     = kNoNote; // -1 - байт 0 внутри ячейки
    int8_t enabled                   = -1;
    int8_t sample                    = -1;
    int8_t attenuation               = -1;
    uint32_t count                   = 0;
    Command cmd[3];
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::Gliss) + 1u, "a cell holds one command of each kind");

    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(Cmd type, int32_t p1, int32_t p2) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
};

bool Stp::sniff(const uint8_t* data, uint32_t size) {
    const uint32_t n = size < kMaxSize ? size : kMaxSize;
    if (n < kMinSize || data[kTempoAt] < 3 || data[kTempoAt] > 15 || data[kPositionsAt + 1] > 0x26 || data[kPatternsAt + 1] > 0x27 ||
        data[kOrnsAt + 1] > 0x27 || data[kSamplesAt + 1] > 0x27) {
        return false;
    }
    const uint32_t pos = le16(data + kPositionsAt), pat = le16(data + kPatternsAt), orn = le16(data + kOrnsAt), smp = le16(data + kSamplesAt);
    if (pos < kHeader || pos > 0x2600 || pat < kHeader || pat > 0x2700 || orn < kHeader || orn > 0x2700 || smp < kHeader || smp > 0x2700) return false;
    // Области - на данных до конца таблицы сэмплов (15 слов).
    const uint32_t lim = n < smp + 30u ? n : smp + 30u;
    enum { Header, Id, Positions, Patterns, Orns, Samples, End, Count };
    const uint32_t addr[Count] = {0, has_id(data, lim) ? kHeader : kUndefined, pos, pat, orn, smp, lim};
    if (area_size(addr, Header) < kHeader || area_size(addr, End) != kUndefined) return false;
    if (area_size(addr, Samples) == kUndefined || smp + area_size(addr, Samples) != lim || area_size(addr, Orns) != 32) return false;
    if (pos + 4u > n || data[pos] == 0) return false;
    const uint32_t have = area_size(addr, Positions), need = 4u + 2u * (data[pos] - 1u);
    return have != kUndefined && need <= have && (have - need) % 2 == 0;
}

bool Stp::service(ServiceRanges& ranges, uint32_t at, uint32_t bytes) {
    if (!ranges.add(at, bytes, size_)) return false;
    extend_end(end_, at + bytes);
    return true;
}

// Сэмпл или орнамент index по слову таблицы (адрес с поправкой delta_):
// петля и длина (байты со знаком), затем строки; данные обязаны уместиться.
bool Stp::object(ServiceRanges& ranges, uint32_t table, uint32_t index, uint32_t line_bytes, Object& out) {
    if (!service(ranges, table + 2u * index, 2)) return false;
    const uint32_t at = (le16(data_ + table + 2u * index) - delta_) & 0xffffu;
    if (at + 2u > size_) return false;
    out.loop            = data_[at];
    out.size            = data_[at + 1];
    out.lines           = data_ + at + 2;
    const uint32_t size = out.size < 0x80u ? out.size : 0u; // длина - байт со знаком
    const uint32_t n    = size * line_bytes < 256u ? size * line_bytes : 256u;
    if (at + 2u + n > size_) return false;
    extend_end(end_, at + 2u + n);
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
        // Байт 0 после команд плеер Z80 считает как cmd - 1: нота -1, конец
        // ячейки (megus16 gift 2: F0 00 00).
        if (cmd <= 0x60) {
            cell.note    = static_cast<int32_t>(cmd) - 1;
            cell.enabled = 1;
            break;
        }
        if (cmd <= 0x6f) {
            cell.sample = static_cast<int8_t>(cmd - 0x61);
        } else if (cmd <= 0x7f) {
            cell.put(Cmd::Ornament, static_cast<int32_t>(cmd - 0x70), 0);
        } else if (cmd <= 0xbf) {
            period = cmd - 0x80;
        } else if (cmd <= 0xcf) {
            const uint32_t type = cmd - 0xc0;
            cell.put(Cmd::Envelope, static_cast<int32_t>(type), static_cast<int32_t>(arg()));
        } else if (cmd <= 0xdf) {
            cell.enabled = 0;
            break;
        } else if (cmd <= 0xef) {
            break;
        } else if (cmd == 0xf0) {
            cell.put(Cmd::Gliss, 0, static_cast<int8_t>(arg()));
        } else {
            cell.attenuation = static_cast<int8_t>(cmd - 0xf1);
        }
    }
    return at;
}

// Проход по паттерну при открытии: сэмплы, орнаменты, конец данных и число
// строк. -1 - поток вне данных или аргумент за концом.
int32_t Stp::scan(uint32_t pattern, ScanUse& use) {
    const uint32_t entry = le16(data_ + kPatternsAt) + 6u * pattern;
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t off = le16(data_ + entry + 2 * c);
        if (off < header_ + delta_) return -1;
        at[c] = start[c] = off - delta_;
    }
    uint32_t line = 0;
    bool broken   = false;
    for (; line < kScanLines && !broken; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        for (uint32_t c = 0; c < 3; ++c) {
            counter[c] -= skip;
        }
        line += skip;
        // Конец - все три канала стоят на 0x00 (или за данными).
        bool all = true;
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0 || (at[c] < size_ && data_[at[c]] != 0)) all = false;
        }
        if (all) break;
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            if (at[c] >= size_ || data_[at[c]] == 0) continue;
            Cell cell;
            at[c]      = decode(at[c], cell, period[c], broken);
            counter[c] = period[c];
            if (cell.sample >= 0) use.samples |= 1u << cell.sample;
            for (uint32_t i = 0; i < cell.count; ++i) {
                if (cell.cmd[i].type == Cmd::Ornament) use.orns |= 1u << cell.cmd[i].p1;
            }
        }
    }
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        if (start[c] < size_ && stop > end_) end_ = stop;
    }
    return broken ? -1 : static_cast<int32_t>(line);
}

bool Stp::open(const uint8_t* data, uint32_t size) {
    ServiceRanges ranges;
    if (!sniff(data, size)) return false;
    data_              = data;
    const uint32_t n   = size < kMaxSize ? size : kMaxSize;
    const uint32_t smp = le16(data + kSamplesAt);
    size_              = n < smp + 30u ? n : smp + 30u;
    if (!service(ranges, 0, kHeader) || kHeader + kId > size_ || !service(ranges, le16(data + kPatternsAt), 6)) return false;
    end_ = end_ > kHeader + kId ? end_ : kHeader + kId;
    // Поправка адресов: поток A паттерна 0 начинается сразу за заголовком.
    const bool id        = has_id(data, size_);
    header_              = kHeader + (id ? kId : 0u);
    const uint32_t first = le16(data + le16(data + kPatternsAt));
    if (data[9] != 0 ? first != header_ : first < header_) return false;
    delta_ = first - header_;
    if (id && !service(ranges, kHeader, kId)) return false;

    const uint32_t pos = le16(data + kPositionsAt), len = data[pos];
    if (pos + 4u > size_ || len == 0 || !service(ranges, pos, 4u + 2u * (len - 1u))) return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < len; ++i) {
        const uint32_t off = data[pos + 2 + 2 * i];
        if (off % 6 != 0 || off / 6 >= 32) return false;
        used |= 1u << (off / 6);
    }
    ScanUse use{1u << 0, 1u << 0};
    bool any = false;
    for (uint32_t p = 0; p < 32; ++p) {
        if ((used & (1u << p)) == 0) continue;
        if (!service(ranges, le16(data + kPatternsAt) + 6u * p, 6)) return false;
        const int32_t lines = scan(p, use);
        if (lines < 0) return false;
        any = any || lines >= static_cast<int32_t>(kMinRows);
    }
    if (!any) return false;
    for (uint32_t i = 0; i < 15; ++i) {
        if ((use.samples & (1u << i)) != 0 && !object(ranges, smp, i, 4, samples_[i])) return false;
    }
    const uint32_t table = smp + 30u < size_ ? smp + 30u : size_;
    extend_end(end_, table);
    for (uint32_t i = 0; i < 16; ++i) {
        if ((use.orns & (1u << i)) != 0 && !object(ranges, le16(data + kOrnsAt), i, 1, orns_[i])) return false;
    }
    if (end_ < kMinSize || end_ + delta_ > 0x10000) return false;
    enter(0);
    return true;
}

// Позиция pos: потоки каналов с начала её паттерна. Пропуски строк не
// сбрасываются - как у плеера Z80.
void Stp::enter(uint32_t pos) {
    pos_                 = pos;
    const uint32_t entry = le16(data_ + kPatternsAt) + 6u * (data_[le16(data_ + kPositionsAt) + 2 + 2 * pos] / 6u);
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t off = le16(data_ + entry + 2 * c);
        at_[c]             = off >= header_ + delta_ ? off - delta_ : size_;
    }
}

void Stp::advance() {
    const uint32_t pos = le16(data_ + kPositionsAt), len = data_[pos], loop = data_[pos + 1];
    if (pos_ + 1u < len) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(loop < len ? loop : 0u);
}

// Канал дошёл до 0x00 своего потока (или вышел за данные): ячеек больше нет.
bool Stp::idle(uint32_t c) const {
    return at_[c] >= size_ || data_[at_[c]] == 0;
}

// Первый кадр строки, как у плеера Z80 (C2E4, C1F4, C11A): канал на 0x00
// стоит. Паттерн кончается в тике A - первом в строке (конец frame): A ждёт
// ячейку и стоит на 0x00, под указателями B и C тоже 0x00 (C665, их
// счётчики не смотрятся); все три читают новый паттерн в этой же строке,
// пропуски строк переносятся. Ячейки - по порядку A, B, C: огибающая
// последнего канала, как в сверке с плеером Z80.
void Stp::row() {
    for (uint32_t i = 0; i < 3; ++i) {
        if (counter_[i] != 0) {
            --counter_[i];
            continue;
        }
        if (idle(i)) continue;
        Cell cell;
        bool broken = false;
        at_[i]      = decode(at_[i], cell, period_[i], broken);
        counter_[i] = period_[i];
        new_cell(ch_[i], cell);
    }
}

// Ячейка на первом кадре строки.
void Stp::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled == 0) c.pos_smp = kMuted;
    if (cell.note != Cell::kNoNote) {
        c.note    = cell.note;
        c.pos_smp = c.pos_orn = 0;
        c.slide               = 0;
    }
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.attenuation >= 0) c.attenuation = cell.attenuation;
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Cmd::Envelope:
                // Форма 0 - период без перезапуска огибающей.
                regs_.r[kAyRegEnvFine]   = static_cast<uint8_t>(k.p2);
                regs_.r[kAyRegEnvCoarse] = 0;
                if (k.p1 != 0) {
                    regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(k.p1);
                    regs_.env               = true;
                }
                c.envelope = true;
                c.glissade = 0;
                c.pos_orn  = 0;
                break;
            case Cmd::Ornament:
                c.envelope = false;
                c.glissade = 0;
                c.orn      = static_cast<uint32_t>(k.p1);
                break;
            case Cmd::Gliss:
                c.glissade = k.p2;
                break;
            default:
                break;
        }
    }
}

// Кадр канала, как у плеера Z80 (C553-C5B8). Позиции - байты, конец
// орнамента и сэмпла - только равенство длине: команда орнамента посреди
// ноты позицию не сбрасывает, и за концом короткого читаются байты дальше.
// Огибающая замораживает позицию орнамента и снимает его смещение.
void Stp::synth(Chan& c, uint32_t index) {
    uint8_t* regs     = regs_.r;
    const Object& orn = orns_[c.orn];
    int32_t shift     = 0;
    if (!c.envelope) {
        shift = static_cast<int8_t>(line_byte(orn, c.pos_orn));
        if (++c.pos_orn == orn.size) c.pos_orn = orn.loop;
    }
    if (((c.pos_smp + 1u) & 0x80u) != 0) {
        regs[kAyRegVolumeA + index] = 0;
        regs_.mute(index);
        return;
    }
    const Object& smp = samples_[c.sample];
    const uint8_t s0 = line_byte(smp, c.pos_smp), s1 = line_byte(smp, c.pos_smp + 1u);
    const int32_t tone_offset    = static_cast<int16_t>(line_byte(smp, c.pos_smp + 2u) | line_byte(smp, c.pos_smp + 3u) << 8);
    c.slide                     += c.glissade;
    const int32_t level          = static_cast<int32_t>(s0 & 0x0fu) - c.attenuation;
    regs[kAyRegVolumeA + index]  = static_cast<uint8_t>(level < 0 ? 0 : level > 15 ? 15 : level);
    if ((s1 & 1u) != 0 && c.envelope) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    const int32_t transposition = static_cast<int8_t>(data_[le16(data_ + kPositionsAt) + 3 + 2 * pos_]);
    const uint32_t tone         = static_cast<uint32_t>(note_period(kSoundTrackerPro, c.note + transposition + shift) + c.slide + tone_offset) & 0xfffu;
    regs_.set_tone(index, tone);
    if ((s0 & 0x10u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    if ((s0 & 0x80u) == 0) {
        regs[kAyRegNoise] = static_cast<uint8_t>((s1 & 0x3eu) >> 1);
    } else {
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    }
    c.pos_smp = static_cast<uint8_t>(c.pos_smp + 4u);
    if (c.pos_smp == static_cast<uint8_t>(smp.size * 4u)) c.pos_smp = static_cast<uint8_t>(smp.loop * 4u);
}

void Stp::frame(ChipRegs& out) {
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    if (tick_ == 0) row();
    for (uint32_t i = 0; i < 3; ++i) {
        synth(ch_[i], i);
    }
    out = regs_;
    if (++tick_ < data_[kTempoAt]) return;
    tick_ = 0;
    // Тик A следующей строки: смена паттерна до чтения ячеек.
    const uint32_t len = data_[le16(data_ + kPositionsAt)];
    for (uint32_t n = 0; counter_[0] == 0 && idle(0) && idle(1) && idle(2) && n <= len; ++n) {
        advance();
    }
}

// Название; автора формат не хранит - author даёт пустую строку.
void Stp::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (author) return;
    if (data_ != nullptr && has_id(data_, size_)) ascii_field(data_ + kHeader + sizeof(kKsaId) - 1, 25, out, cap);
}

} // namespace soundsinth::chiptune
