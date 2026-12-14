// SPDX-License-Identifier: MIT
#include "core/chiptune/psm.h"

#include <cstring>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

// Команды 0xA1..0xB0 (packed = cmd - 0xA1): форма огибающей 8, 10, 12, 14
// и нота 0, 12, 24, 36.
constexpr int32_t env_shape(uint32_t packed) {
    return static_cast<int32_t>(8u + ((packed & 3u) << 1));
}
constexpr int32_t env_note(uint32_t packed) {
    return static_cast<int32_t>(3u * (packed & 12u));
}

constexpr uint32_t kHeader       = 8;
constexpr uint32_t kMaxPatterns  = 32;
constexpr uint32_t kMaxPositions = 100;
constexpr uint32_t kRows         = 64;
constexpr uint32_t kPattern      = 7;
constexpr uint32_t kMinSize      = 0x80;
// Поля заголовка - слова: начала позиций, сэмплов, орнаментов, паттернов.
constexpr uint32_t kPositionsAt = 0;
constexpr uint32_t kSamplesAt   = 2;
constexpr uint32_t kOrnsAt      = 4;
constexpr uint32_t kPatternsAt  = 6;

using util::le16;

// Виды команд ячейки.
enum class Cmd : uint8_t { Envelope, EnvelopeNote, NoOrnament, EnvelopeReinit };

} // namespace

// Ячейка канала: нота или пауза, номера, громкость и команды в порядке
// исполнения.
struct Psm::Cell {
    struct Command {
        Cmd type;
        int32_t p1, p2;
    };
    int32_t note   = -1;
    int8_t enabled = -1; // 1 - нота, 0 - пауза, -1 - ни то ни другое
    int8_t sample  = -1;
    int8_t orn     = -1;
    int8_t volume  = -1;
    bool broken    = false; // две команды огибающей или аргумент за концом данных
    uint32_t count = 0;
    Command cmd[4];
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::EnvelopeReinit) + 1u, "a cell holds one command of each kind");

    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(Cmd type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
    // Огибающая - одна на ячейку: вторая - ошибка разбора.
    void envelope(Cmd type, int32_t p1, int32_t p2) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == Cmd::Envelope || cmd[i].type == Cmd::EnvelopeNote) broken = true;
        }
        if (!broken) cmd[count++] = {type, p1, p2};
    }
};

bool Psm::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || data[kPositionsAt] < 0x08 || data[kPositionsAt] > 0x88 || (data[kPositionsAt] & 0x40u) != 0 || data[kPositionsAt + 1] != 0 ||
        data[kSamplesAt + 1] > 1 || data[kOrnsAt + 1] > 4 || data[kPatternsAt + 1] > 5) {
        return false;
    }
    // Области: заголовок, позиции, сэмплы, орнаменты, паттерны, конец.
    enum { Header, Positions, Samples, Orns, Patterns, End, Count };
    const uint32_t a[Count] = {0, le16(data + kPositionsAt), le16(data + kSamplesAt), le16(data + kOrnsAt), le16(data + kPatternsAt), size};
    if (area_size(a, Header) < kHeader || area_size(a, End) != kUndefined) return false;
    // Список позиций кончается маркером ровно на границе следующей области.
    const uint32_t positions = area_size(a, Positions);
    if (positions == kUndefined || positions == 0 || positions % 2 != 0 || positions / 2 - 1 == 0) return false;
    const uint32_t count = positions / 2 - 1, last = a[1] + 2 * count;
    if (data[last] != 0xff || (data[last + 1] != 0xff && data[last + 1] >= count)) return false;
    return area_size(a, Samples) != kUndefined && area_size(a, Samples) != 0;
}

// Ячейка с байта at; note - нота канала, ячейка
// меняет её разностью. Возвращает начало следующей.
uint32_t Psm::decode(uint32_t at, uint32_t& note, Cell& cell, uint32_t& period) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x5f) {
            note         = note >= cmd ? note - cmd : (note + 0x60 - cmd) & 0xffu;
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(note & 0x7fu);
            break;
        }
        if (cmd == 0x60) {
            cell.enabled = 0;
            break;
        }
        if (cmd <= 0x6f) {
            cell.sample = static_cast<int8_t>(cmd - 0x61);
        } else if (cmd <= 0x8f) {
            cell.orn = static_cast<int8_t>(cmd - 0x70);
        } else if (cmd == 0x90) {
            break;
        } else if (cmd <= 0x9f) {
            cell.volume = static_cast<int8_t>(cmd - 0x90);
        } else if (cmd == 0xa0) {
            cell.put(Cmd::NoOrnament);
        } else if (cmd <= 0xb0) {
            const uint32_t packed = cmd - 0xa1;
            cell.envelope(Cmd::EnvelopeNote, env_shape(packed), env_note(packed));
        } else if (cmd <= 0xb7) {
            if (at >= size_) {
                cell.broken = true;
                break;
            }
            const uint32_t packed = data_[at++];
            cell.envelope(Cmd::Envelope, static_cast<int32_t>(cmd - 0xa9), static_cast<int32_t>(packed >= 0xf1 ? 256u * (packed & 0x0fu) : packed));
        } else if (cmd <= 0xf8) {
            period = cmd - 0xb8;
        } else if (cmd == 0xf9) {
            continue;
        } else if (cmd <= 0xfb) {
            cell.put(Cmd::EnvelopeReinit, cmd == 0xfb ? 1 : 0);
        } else {
            break; // конец паттерна
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой
// строки и нота канала до неё (в начале паттерна 48). Конец - канал,
// который ждёт ячейку, за концом данных или видит байт от 0xFC; длина тогда
// не меньше 1. Без конца за 64 строки длина - последняя разобранная строка
// + 1. Возвращает номер строки на выходе.
int32_t Psm::scan(uint32_t pattern, Rows& rows, ScanUse* use) const {
    const uint8_t* entry = data_ + pat_off_ + pattern * kPattern;
    uint32_t at[3], start[3], note[3] = {48, 48, 48}, period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = start[c] = le16(entry + 1 + 2 * c);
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
            if (counter[c] == 0 && (at[c] >= size_ || data_[at[c]] >= 0xfc)) has = false;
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
            rows.note[line][c] = static_cast<uint8_t>(note[c]);
            Cell cell;
            at[c] = decode(at[c], note[c], cell, period[c]);
            if (use != nullptr && cell.sample >= 0) use->samples |= 1u << cell.sample;
            if (use != nullptr && cell.orn >= 0) use->orns |= 1u << cell.orn;
            if (use != nullptr && cell.note >= 0) use->notes = true;
            if (use != nullptr && cell.broken) use->broken = true;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > 1u ? line : 1u) : last + 1u;
    for (uint32_t c = 0; use != nullptr && c < 3; ++c) {
        if (start[c] >= size_) continue;
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        use->end            = stop > use->end ? stop : use->end;
    }
    return static_cast<int32_t>(line);
}

// Сэмпл с проверенного смещения: строк 1 + (байт 0 & 0x1fu), петля есть,
// если счётчик проходов (биты 5-7 байта 1) не 0; обрезанный концом файла -
// уместившиеся строки.
Psm::Object Psm::sample(uint32_t off, uint32_t& end) const {
    Object o;
    const uint32_t lines = 1u + (data_[off] & 0x1fu), need = 2u + lines * 3u, avail = size_ - off;
    o.lines = data_ + off + 2;
    o.size = o.parsed = need <= avail ? lines : (avail - 2u) / 3u;
    extend_end(end, off + (need <= avail ? need : avail));
    const uint32_t counter = data_[off + 1] >> 5;
    if (counter != 0) {
        const int32_t v = (data_[off] >> 6) & 3;
        o.vd_period     = counter;
        o.vd_value      = (data_[off] & 0x20u) != 0 ? -v - 1 : v;
        o.loop          = (data_[off + 1] & 0x1fu) < o.size ? data_[off + 1] & 0x1fu : o.size;
    } else {
        o.loop = o.size;
    }
    return o;
}

// Орнамент с проверенного смещения: строк байт 0 + 1, петля - по биту 7
// байта 1; обрезанный концом файла дополняется нулями.
Psm::Object Psm::orn(uint32_t off, uint32_t& end) const {
    Object o;
    const uint32_t need = 2u + data_[off] + 1u, avail = size_ - off;
    o.lines  = data_ + off + 2;
    o.size   = data_[off] + 1u;
    o.parsed = need <= avail ? o.size : avail - 2u;
    o.loop   = (data_[off + 1] & 0x80u) != 0 && (data_[off + 1] & 0x1fu) < o.size ? data_[off + 1] & 0x1fu : o.size;
    extend_end(end, off + (need <= avail ? need : avail));
    return o;
}

bool Psm::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_                  = data;
    size_                  = size < kMaxSize ? size : kMaxSize;
    pos_off_               = le16(data + kPositionsAt);
    pat_off_               = le16(data + kPatternsAt);
    const uint32_t smp_off = le16(data + kSamplesAt), orn_off = le16(data + kOrnsAt);

    // Служебные области: заголовок, промежуток
    // до позиций, позиции с маркером, записи паттернов, таблиц сэмплов и
    // орнаментов. use.end - конец задействованных данных.
    ServiceRanges service;
    ScanUse use{1u << 0, 1u << 0, 0};
    auto add = [&service, &use, this](uint32_t at, uint32_t n) {
        extend_end(use.end, at + n);
        return service.add(at, n, size_);
    };
    if (!add(0, kHeader) || (pos_off_ > kHeader && !add(kHeader, pos_off_ - kHeader))) return false;
    uint32_t used = 0;
    for (;; ++positions_) {
        const uint32_t at = pos_off_ + 2 * positions_;
        if (at + 2u > size_) return false;
        if (data[at] == 0xff) {
            loop_pos_ = data[at + 1] == 0xff ? 0u : data[at + 1];
            if (loop_pos_ >= positions_) return false;
            break;
        }
        const int32_t transposition = static_cast<int8_t>(data[at + 1]);
        if (data[at] >= kMaxPatterns || transposition < -36 || transposition > 36 || positions_ + 1u > kMaxPositions) return false;
        used |= 1u << data[at];
    }
    if (!add(pos_off_, 2 * (positions_ + 1u))) return false;

    uint32_t max_pat = 0;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) != 0) max_pat = p;
    }
    const uint32_t min_cell = pat_off_ + max_pat * kPattern;
    bool any_pattern        = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const uint32_t entry = pat_off_ + p * kPattern;
        if (!add(entry, kPattern) || data[entry] < 2 || data[entry] > 50) return false;
        for (uint32_t c = 0; c < 3; ++c) {
            if (le16(data + entry + 1 + 2 * c) < min_cell) return false;
        }
        any_pattern = scan(p, rows_, &use) >= 1 || any_pattern;
    }
    if (!any_pattern || !use.notes || use.broken) return false;

    // Сэмплы: смещение за своей таблицей и в данных. Хоть один обязан звучать.
    uint32_t max_smp = 0;
    for (uint32_t i = 0; i < 15; ++i) {
        if ((use.samples & (1u << i)) != 0) max_smp = i;
    }
    bool sounds = false;
    for (uint32_t i = 0; i <= max_smp; ++i) {
        if ((use.samples & (1u << i)) == 0) continue;
        if (!add(smp_off + 2 * i, 2)) return false;
        const uint32_t off = le16(data + smp_off + 2 * i);
        if (off < smp_off + 2 * (max_smp + 1) || off + 2u > size_) return false;
        const Object& o = samples_[i] = sample(off, use.end);
        for (uint32_t k = 0; k < o.size && !sounds; ++k) {
            const uint8_t* l = o.lines + ((k * 3u) & 0xffu);
            sounds           = (l[0] & 0x80u) == 0 || ((l[0] & 0x10u) == 0 && (l[0] & 0x0fu) != 0);
        }
    }
    if (!sounds) return false;

    // Орнаменты: таблицы нет (её адрес - адрес паттернов) - только пустой
    // орнамент 0.
    if (orn_off == pat_off_) {
        if (use.orns != 1u) return false;
    } else {
        uint32_t max_orn = 0;
        for (uint32_t i = 0; i < 32; ++i) {
            if ((use.orns & (1u << i)) != 0) max_orn = i;
        }
        for (uint32_t i = 0; i <= max_orn; ++i) {
            if ((use.orns & (1u << i)) == 0) continue;
            if (!add(orn_off + 2 * i, 2)) return false;
            const uint32_t off = le16(data + orn_off + 2 * i);
            if (off < orn_off + 2 * (max_orn + 1) || off + 2u > size_) return false;
            orns_[i] = orn(off, use.end);
        }
    }
    if (use.end < kMinSize) return false;
    for (Chan& c : ch_) {
        c.smp = &samples_[0];
        c.orn = &orns_[0];
    }
    enter(0);
    return true;
}

// Новая позиция с первой строки; темп - из записи паттерна.
void Psm::enter(uint32_t pos) {
    pos_             = pos;
    const uint32_t p = data_[pos_off_ + 2 * pos];
    scan(p, rows_, nullptr);
    tempo_ = data_[pat_off_ + p * kPattern];
    line_  = 0;
    tick_  = 0;
}

void Psm::frame(ChipRegs& out) {
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    if (tick_ == 0 && line_ < rows_.size) {
        const int32_t transposition = static_cast<int8_t>(data_[pos_off_ + 2 * pos_ + 1]);
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t at = rows_.cell[line_][c];
            if (at == 0) continue;
            // На строке 0 паттерна у канала с ячейкой перезапуск снимается.
            if (line_ == 0) ch_[c].env_reinit = false;
            Cell cell;
            uint32_t note = rows_.note[line_][c], period = 0;
            decode(at, note, cell, period);
            new_cell(ch_[c], cell, transposition);
        }
    }
    for (uint32_t c = 0; c < 3; ++c) {
        synth(ch_[c], c);
    }
    out = regs_;
    if (++tick_ < tempo_) return;
    tick_ = 0;
    if (++line_ < rows_.size) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(loop_pos_);
}

// Ячейка на первом кадре строки.
void Psm::new_cell(Chan& c, const Cell& cell, int32_t transposition) {
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    if (cell.sample >= 0) c.smp = &samples_[cell.sample];
    if (cell.orn >= 0) {
        c.orn          = &orns_[cell.orn];
        c.orn_pos      = 0;
        c.orn_finished = c.orn_keep = false;
        c.env_note = c.env_tone = -1;
        c.env_reinit            = false;
    }
    if (cell.volume >= 0) c.base_vol_delta = cell.volume;
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Cmd::Envelope:
                c.env_type              = static_cast<uint32_t>(k.p1);
                regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(k.p1);
                regs_.set_env_period(static_cast<uint32_t>(k.p2));
                regs_.env  = true;
                c.env_tone = k.p2;
                c.env_note = -1;
                break;
            case Cmd::EnvelopeNote:
                c.env_type   = static_cast<uint32_t>(k.p1);
                c.env_note   = k.p2;
                c.env_tone   = -1;
                c.env_reinit = true;
                break;
            case Cmd::NoOrnament:
                c.orn_finished = c.orn_keep = true;
                c.orn_pos                   = 0;
                c.env_note = c.env_tone = -1;
                break;
            case Cmd::EnvelopeReinit:
                c.env_reinit = k.p1 != 0;
                c.orn        = &stub_;
                break;
        }
    }
    if (cell.note < 0) return;
    c.note         = cell.note + transposition;
    c.volume_delta = c.base_vol_delta;
    c.smp_pos      = 0;
    c.smp_finished = false;
    c.slide        = 0;
    c.smp_loops    = 1;
    c.orn_pos      = 0;
    c.orn_finished = c.orn_keep;
    if (!c.env_reinit || (c.env_note < 0 && c.env_tone < 0)) return;
    regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(c.env_type);
    regs_.env               = true;
    uint32_t tone           = static_cast<uint32_t>(c.env_tone);
    if (c.env_note >= 0) {
        // Беззнаково, как в оригинале: нота ниже 0 уходит за 0x60.
        uint32_t e = static_cast<uint32_t>(c.note) + static_cast<uint32_t>(c.env_note);
        if (e >= 0x60) {
            e -= 0x60;
        } else if (e >= 0x30) {
            e -= 0x30;
        }
        tone = note_period(kProSoundMaker, static_cast<int32_t>((e & 0x7fu) + 0x30u)) & 0xffu;
    }
    regs_.set_env_period(tone);
}

// Кадр канала.
void Psm::synth(Chan& c, uint32_t index) {
    uint8_t* regs          = regs_.r;
    const bool envelope    = c.env_note >= 0 || c.env_tone >= 0;
    const Object& orn      = *c.orn;
    const Object& smp      = *c.smp;
    const int32_t orn_line = envelope || c.orn_finished || c.orn_pos >= orn.parsed ? 0 : static_cast<int8_t>(orn.lines[c.orn_pos & 0xffu]);
    // Строка за концом - тишина, тон и шум выключены, сдвиг 0.
    uint8_t line[3] = {0x90, 0, 0};
    if (c.smp_pos < smp.size) std::memcpy(line, smp.lines + ((c.smp_pos * 3u) & 0xffu), 3);
    const uint32_t shift  = (line[1] & 7u) << 8 | line[2];
    c.slide              += (line[1] & 4u) != 0 ? static_cast<int16_t>(shift | 0xf800u) : static_cast<int32_t>(shift);

    int32_t tone = note_period(kProSoundMaker, c.note + orn_line) + c.slide; // прижим ноты - в note_period
    tone         = tone < 0 ? 0 : tone > 4095 ? 4095 : tone;
    regs_.set_tone(index, tone);
    // Громкость собирается как в оригинале: бит огибающей - бит 4 суммы.
    int32_t level = static_cast<int32_t>((line[0] & 0x0fu) | (envelope ? 16u : 0u)) + c.volume_delta - 15;
    if (!c.enabled || level < 0) level = 0;
    regs[kAyRegVolumeA + index] = static_cast<uint8_t>(level & 0x1f); // уровень и разряд огибающей
    if ((line[0] & 0x10u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    if ((line[0] & 0x80u) == 0 && c.enabled) {
        if (level != 0) regs[kAyRegNoise] = static_cast<uint8_t>(line[1] >> 3);
    } else {
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    }
    if (!c.smp_finished && ++c.smp_pos >= smp.size) {
        if (smp.loop < smp.size) {
            c.smp_pos = smp.loop;
            if (--c.smp_loops == 0) {
                c.smp_loops     = smp.vd_period;
                const int32_t v = c.volume_delta + smp.vd_value;
                c.volume_delta  = v < 0 ? 0 : v > 15 ? 15 : v;
            }
        } else {
            c.enabled      = false;
            c.smp_finished = true;
        }
    }
    if (!c.orn_finished && ++c.orn_pos >= orn.size) {
        if (orn.loop < orn.size) {
            c.orn_pos = orn.loop;
        } else {
            c.orn_finished = true;
        }
    }
}

// Название; автора формат не хранит - author даёт пустую строку.
void Psm::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (author) return;
    if (data_ == nullptr || pos_off_ <= kHeader) return;
    uint32_t at = kHeader;
    if (pos_off_ - kHeader >= 5 && std::memcmp(data_ + kHeader, "psm1", 5) == 0) at += 5;
    if (at < pos_off_) ascii_field(data_ + at, pos_off_ - at, out, cap);
}

} // namespace soundsinth::chiptune
