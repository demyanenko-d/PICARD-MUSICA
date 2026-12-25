// SPDX-License-Identifier: MIT
#include "core/chiptune/psc.h"

#include <cstring>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader   = 0x4c; // таблица сэмплов - сразу за заголовком
constexpr uint32_t kRecord   = 8;    // запись позиции: индекс, длина, три смещения
constexpr uint32_t kMaxLines = 32;
constexpr uint32_t kMinSize  = 256;
// Поля заголовка: название, слово "BY" и автор; конец таблиц (за ним -
// первый сэмпл), позиции, темп, таблица орнаментов.
constexpr uint32_t kTitleAt     = 0x19;
constexpr uint32_t kByAt        = 0x2d;
constexpr uint32_t kAuthorAt    = 0x31;
constexpr uint32_t kTablesEndAt = 0x45;
constexpr uint32_t kPositionsAt = 0x47;
constexpr uint32_t kTempoAt     = 0x49;
constexpr uint32_t kOrnsAt      = 0x4a;
// Флаги строки сэмпла и орнамента: сброшенный бит - начало и конец петли.
constexpr uint8_t kLoopStart = 0x80;
constexpr uint8_t kLoopEnd   = 0x40;
// Шум и огибающую задаёт только канал B.
constexpr uint32_t kChanB = 1;
// Нот в таблице ASM: орнамент переносит ноту по этому модулю.
constexpr int32_t kAsmNotes = 0x56;

// Нота после сдвига орнаментом: перенос на kAsmNotes один раз, сверху -
// не выше последней ноты таблицы.
int32_t wrap_note(int32_t note) {
    if (note < 0) {
        note += kAsmNotes;
    } else if (note >= kAsmNotes) {
        note -= kAsmNotes;
    }
    return note < kAsmNotes ? note : kAsmNotes - 1;
}

using util::le16;

// Версия редактора из "PSC Va.bc": 100*a + 10*b + c; 0 - не цифры.
uint32_t id_version(const uint8_t* d) {
    auto digit = [](uint8_t c) { return c >= '0' && c <= '9'; };
    if (!digit(d[5]) || d[6] != '.' || !digit(d[7]) || !digit(d[8])) return 0;
    return 100u * (d[5] - '0') + 10u * (d[7] - '0') + (d[8] - '0');
}

// Смещения адресов в таблицах: до 1.03 - от начала файла,
// иначе - от начала своей таблицы.
bool new_bases(const uint8_t* d) {
    const uint32_t v = id_version(d);
    return v == 0 || v >= 103;
}

// Виды команд ячейки.
enum class Cmd : uint8_t { Envelope, EnvelopeOn, EnvelopeOff, BreakSample, BreakOrnament, NoOrnament, Gliss, Slide, VolumeSlide, NoiseBase };

} // namespace

// Ячейка канала: нота, пауза, номера, громкость, скорость строки и команды
// в порядке исполнения.
struct Psc::Cell {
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
    Command cmd[10];
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::NoiseBase) + 1u, "a cell holds one command of each kind");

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
    void update(Cmd type, int32_t p1, int32_t p2) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) {
                cmd[i].p1 = p1;
                cmd[i].p2 = p2;
                return;
            }
        }
        put(type, p1, p2);
    }
};

bool Psc::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || data[0x46] != 0 || data[0x48] < 3 || data[0x48] > 0x3f || data[kTempoAt] < 3 || data[kTempoAt] > 0x1f || data[kOrnsAt] < 0x50 ||
        data[kOrnsAt] > 0x90 || data[0x4b] != 0 || data[0x4c] < 0x08 || data[0x4c] > 0xcf || data[0x4d] != 0) {
        return false;
    }
    // Области: заголовок, таблицы сэмплов и орнаментов, позиции,
    // конец; первый сэмпл (если он сразу за байтом start), первый
    // орнамент, наименьший поток первой позиции.
    enum { Header, SamplesTable, OrnsTable, Samples, Orns, Patterns, Positions, End, Count };
    const bool fresh       = new_bases(data);
    const uint32_t orn_tab = le16(data + kOrnsAt), pos = le16(data + kPositionsAt), start = le16(data + kTablesEndAt);
    uint32_t a[Count]    = {0, kHeader, orn_tab, kUndefined, kUndefined, kUndefined, pos, size};
    const uint32_t first = le16(data + kHeader) + (fresh ? kHeader : 0u);
    if (first == start + 1u) a[Samples] = first;
    if (orn_tab + 2u <= size) a[Orns] = le16(data + orn_tab) + (fresh ? orn_tab : 0u);
    if (pos + kRecord <= size) {
        const uint32_t x = le16(data + pos + 2), y = le16(data + pos + 4), z = le16(data + pos + 6);
        a[Patterns] = x < y ? (x < z ? x : z) : (y < z ? y : z);
    }
    if (area_size(a, Header) != kHeader || area_size(a, End) != kUndefined || a[SamplesTable] >= a[OrnsTable] || a[Samples] >= a[Orns]) return false;
    if (!area_fits(a, SamplesTable, 2) || area_size(a, SamplesTable) % 2 != 0 || !area_fits(a, Samples, 6)) return false;
    return area_fits(a, OrnsTable, 2) && area_fits(a, Orns, 2) && area_fits(a, Positions, kRecord + 4) && area_size(a, Patterns) != kUndefined;
}

// Ячейка с байта at: кончается только байтом
// 0xC0..0xFF (пропуск строк); нота её не закрывает. 0x7A и 0x7B значимы
// только в канале B. broken - аргумент за концом данных.
uint32_t Psc::decode(uint32_t chan, uint32_t at, Cell& cell, uint32_t& period, bool& broken) const {
    auto arg = [this, &at, &broken]() {
        if (at >= size_) {
            broken = true;
            return uint32_t{0};
        }
        return static_cast<uint32_t>(data_[at++]);
    };
    while (at < size_ && !broken) {
        const uint32_t cmd = data_[at++];
        if (cmd >= 0xc0) {
            period = cmd - 0xc0;
            break;
        }
        if (cmd >= 0xa0) {
            cell.orn = static_cast<int8_t>(cmd - 0xa0);
        } else if (cmd >= 0x80) {
            cell.sample = static_cast<int8_t>(cmd - 0x80);
        } else if (cmd == 0x7d) {
            cell.put(Cmd::BreakSample);
        } else if (cmd == 0x7c) {
            cell.enabled = 0;
        } else if (cmd == 0x7b) {
            if (chan == kChanB) cell.update(Cmd::NoiseBase, static_cast<int32_t>(arg()), 0);
        } else if (cmd == 0x7a) {
            if (chan == kChanB) {
                const uint32_t type = arg() & 0x0fu, lo = arg(), hi = arg();
                const uint32_t tone = hi << 8 | lo;
                if (type != 0 || tone != 0) {
                    cell.update(Cmd::Envelope, static_cast<int32_t>(type), static_cast<int32_t>(tone));
                } else {
                    cell.put(Cmd::EnvelopeOn);
                }
            }
        } else if (cmd == 0x71) {
            cell.put(Cmd::BreakOrnament);
            ++at;
        } else if (cmd == 0x70) {
            const uint32_t v = arg();
            if ((v & 0x40u) != 0) {
                cell.put(Cmd::VolumeSlide, -static_cast<int8_t>(v | 128u), -1);
            } else {
                cell.put(Cmd::VolumeSlide, static_cast<int32_t>(v), 1);
            }
        } else if (cmd == 0x6f) {
            cell.put(Cmd::NoOrnament);
            ++at;
        } else if (cmd == 0x6e) {
            cell.tempo = static_cast<int16_t>(arg());
        } else if (cmd == 0x6d) {
            cell.put(Cmd::Gliss, static_cast<int32_t>(arg()));
        } else if (cmd == 0x6c) {
            cell.put(Cmd::Slide, 0, -static_cast<int8_t>(arg()));
        } else if (cmd == 0x6b) {
            cell.put(Cmd::Slide, 0, static_cast<int32_t>(arg()));
        } else if (cmd >= 0x58 && cmd <= 0x66) {
            cell.volume = static_cast<int8_t>(cmd - 0x57);
            cell.put(Cmd::EnvelopeOff);
        } else if (cmd == 0x57) {
            cell.volume = 15;
            cell.put(Cmd::EnvelopeOn);
        } else if (cmd <= 0x56) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd);
        }
    }
    return at;
}

// Паттерн позиции record: длина - байт записи,
// маркера конца нет. Строка разбирается, когда хоть один канал ждёт ячейку;
// иначе все пропускают наименьший счётчик. false - аргумент за концом данных.
bool Psc::scan(uint32_t record, Rows& rows, ScanUse* use) const {
    const uint8_t* rec = data_ + pos_off_ + kRecord * record;
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = start[c] = le16(rec + 2 + 2 * c);
    }
    rows.size = rec[1];
    std::memset(rows.cell, 0, sizeof(rows.cell));
    std::memset(rows.tempo, 0, sizeof(rows.tempo));
    bool broken = false;
    for (uint32_t line = 0; line < rows.size && !broken; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        if (skip != 0) {
            for (uint32_t c = 0; c < 3; ++c) {
                counter[c] -= skip;
            }
            line += skip - 1u;
            continue;
        }
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            rows.cell[line][c] = static_cast<uint16_t>(at[c]);
            Cell cell;
            at[c] = decode(c, at[c], cell, period[c], broken);
            // Скорость - свойство строки: последний по каналам код.
            if (cell.tempo >= 0) rows.tempo[line] = static_cast<uint8_t>(cell.tempo);
            if (use != nullptr && cell.sample >= 0) use->samples |= 1u << cell.sample;
            if (use != nullptr && cell.orn >= 0) use->orns |= 1u << cell.orn;
            counter[c] = period[c];
        }
    }
    for (uint32_t c = 0; use != nullptr && c < 3; ++c) {
        if (start[c] >= size_) continue;
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        use->end            = stop > use->end ? stop : use->end;
    }
    return !broken;
}

// Сэмпл (6 байт строка) или орнамент (2 байта) с адреса addr: строки до
// флага конца (бит 5 = 0) включительно, не больше 32 и не дальше данных.
bool Psc::object(uint32_t addr, uint32_t line_bytes, Object& o, uint32_t& end) const {
    if (addr + line_bytes > size_) return false;
    const uint32_t avail = (size_ - addr) / line_bytes, flags = line_bytes == 6 ? 4u : 0u;
    o.lines = data_ + addr;
    o.size  = 0;
    while (o.size < avail && o.size < kMaxLines) {
        const bool last = (o.lines[o.size * line_bytes + flags] & 0x20u) == 0;
        ++o.size;
        if (last) break;
    }
    extend_end(end, addr + o.size * line_bytes);
    return true;
}

bool Psc::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_                  = data;
    size_                  = size < kMaxSize ? size : kMaxSize;
    pos_off_               = le16(data + kPositionsAt);
    const bool fresh       = new_bases(data);
    const uint32_t orn_tab = le16(data + kOrnsAt);
    // Плеер V1.00: до первой 0x70 в слоте шага - DEC B (-1).
    v100_ = !fresh;
    if (v100_) {
        for (Chan& c : ch_) {
            c.vs_delta = -1;
        }
    }

    // Служебные области: заголовок, записи
    // позиций с хвостом, записи таблиц. use.end - конец задействованных данных.
    ServiceRanges service;
    ScanUse use{1u << 0, 1u << 0, kHeader};
    auto add = [&service, &use, this](uint32_t at, uint32_t n) {
        extend_end(use.end, at + n);
        return service.add(at, n, size_);
    };
    if (!add(0, kHeader)) return false;
    for (;; ++positions_) {
        const uint32_t at = pos_off_ + kRecord * positions_;
        if (at + 4u > size_) return false;
        if (data[at + 1] == 0xff) {
            const uint32_t tail = size_ - at < kRecord ? size_ - at : kRecord;
            if (positions_ == 0 || !add(pos_off_, kRecord * positions_ + tail)) return false;
            loop_pos_ = data[at] < positions_ - 1u ? data[at] : positions_ - 1u;
            break;
        }
        if (at + kRecord > size_) return false;
    }
    bool any_pattern = false;
    for (uint32_t i = 0; i < positions_; ++i) {
        if (!scan(i, rows_, &use)) return false;
        any_pattern = any_pattern || rows_.size != 0;
    }
    if (!any_pattern) return false;

    for (uint32_t i = 0; i < 32; ++i) {
        if ((use.samples & (1u << i)) == 0) continue;
        const uint32_t entry = kHeader + 2 * i;
        if (!add(entry, 2) || !object((fresh ? kHeader : 0u) + le16(data + entry), 6, samples_[i], use.end)) return false;
    }
    // Орнамент за концом таблицы (она до start) - пустой.
    const uint32_t start = le16(data + kTablesEndAt);
    const uint32_t orns  = start >= orn_tab ? (start - orn_tab) / 2u : kUndefined;
    for (uint32_t i = 0; i < 32 && i < orns; ++i) {
        if ((use.orns & (1u << i)) == 0) continue;
        const uint32_t entry = orn_tab + 2 * i;
        if (!add(entry, 2) || !object((fresh ? orn_tab : 0u) + le16(data + entry), 2, orns_[i], use.end)) return false;
    }
    if (use.end < kMinSize) return false;
    for (Chan& c : ch_) {
        c.smp.obj = &samples_[0];
        c.smp.pos = samples_[0].size; // выключены
        c.orn.obj = &orns_[0];
        c.orn.pos = orns_[0].size;
    }
    tempo_ = data[kTempoAt];
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость из строки 0 берётся сразу,
// значение 0 скорость не меняет.
void Psc::enter(uint32_t pos) {
    pos_ = pos;
    scan(pos, rows_, nullptr);
    line_ = 0;
    tick_ = 0;
    if (rows_.size != 0 && rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
    if (pos == loop_pos_ && loop_tempo_ == 0) loop_tempo_ = tempo_;
}

void Psc::frame(ChipRegs& out) {
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    if (tick_ == 0) {
        for (uint32_t c = 0; line_ < rows_.size && c < 3; ++c) {
            const uint32_t at = rows_.cell[line_][c];
            if (at == 0) continue;
            Cell cell;
            uint32_t period = 0;
            bool broken     = false;
            decode(c, at, cell, period, broken);
            new_cell(ch_[c], cell);
        }
        // База шума копится всеми каналами на каждой строке.
        for (Chan& c : ch_) {
            c.noise_acc += noise_base_;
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
    enter(loop_pos_);
    if (saved != 0) tempo_ = saved;
}

// Ячейка на первом кадре строки.
void Psc::new_cell(Chan& c, const Cell& cell) {
    const uint32_t old_tone = static_cast<uint16_t>(kAsm[static_cast<uint32_t>(c.note)] + c.tone_acc + c.sliding);
    if (cell.enabled > 0) {
        c.smp.pos = c.orn.pos = 0;
        c.smp.brk = c.orn.brk = false;
        // V1.00 пишет в счётчик 0x37 вместо 0 (тот же A, что для заплаток кода):
        // скольжение громкости нотой не снимается, а откладывается на 55 кадров.
        c.vs_counter  = v100_ ? 0x37u : 0u;
        c.sliding     = 0;
        c.tone_acc    = 0;
        c.noise_acc   = 0;
        c.attenuation = 0;
    } else if (cell.enabled == 0) {
        c.smp.brk = c.orn.brk = false;
        c.smp.pos             = c.smp.obj->size;
        c.orn.pos             = c.orn.obj->size;
    }
    if (cell.enabled >= 0) {
        c.glissade = 0;
        c.slide_on = false;
    }
    if (cell.note >= 0) c.note = cell.note;
    if (cell.sample >= 0) c.smp.obj = &samples_[cell.sample];
    if (cell.orn >= 0) c.orn.obj = &orns_[cell.orn];
    if (cell.volume >= 0) {
        c.volume      = static_cast<uint32_t>(cell.volume);
        c.attenuation = 0;
    }
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Cmd::BreakSample:
                c.smp.brk = true;
                break;
            case Cmd::BreakOrnament:
                c.orn.brk = true;
                break;
            case Cmd::NoOrnament:
                c.orn.pos = c.orn.obj->size;
                break;
            case Cmd::Envelope:
                env_tone_               = static_cast<uint16_t>(k.p2);
                regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(k.p1);
                regs_.set_env_period(env_tone_);
                regs_.env = true;
                break;
            case Cmd::EnvelopeOn:
                c.env_enabled = true;
                break;
            case Cmd::EnvelopeOff:
                c.env_enabled = false;
                break;
            case Cmd::NoiseBase:
                noise_base_ = static_cast<uint32_t>(k.p1);
                break;
            case Cmd::Gliss: {
                const int32_t sliding = static_cast<int32_t>(old_tone) - kAsm[static_cast<uint32_t>(c.note)];
                const int32_t step    = k.p1;
                c.sliding             = sliding;
                c.glissade            = sliding >= 0 ? -step : step;
                c.steps               = step != 0 ? 1u + static_cast<uint32_t>((sliding < 0 ? -sliding : sliding) / step) : 0u;
                c.slide_on            = step != 0;
                break;
            }
            case Cmd::Slide:
                c.glissade = k.p2;
                c.steps    = 0;
                c.slide_on = c.slide_on || k.p2 != 0;
                break;
            case Cmd::VolumeSlide:
                c.vs_period = c.vs_counter = static_cast<uint32_t>(k.p1);
                c.vs_delta                 = k.p2;
                break;
        }
    }
}

// Шаг итератора по строке на позиции: начало
// петли запоминается, конец петли возвращает на неё, если не было выхода.
void Psc::step_line(Iter& it, uint32_t line_bytes, uint32_t flags_at) {
    const uint8_t flags = it.obj->lines[it.pos * line_bytes + flags_at];
    if ((flags & kLoopStart) == 0) it.loop = it.pos;
    if ((flags & kLoopEnd) == 0 && !it.brk) {
        it.pos = it.loop;
    } else {
        if ((flags & kLoopEnd) == 0) it.brk = false;
        ++it.pos;
    }
}

// Кадр канала.
void Psc::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (c.smp.pos >= c.smp.obj->size) {
        regs[kAyRegVolumeA + index] = 0;
        return;
    }
    uint8_t l[6];
    std::memcpy(l, c.smp.obj->lines + 6u * c.smp.pos, 6);
    step_line(c.smp, 6, 4);
    // Орнамент сдвигает ноту насовсем.
    if (c.orn.pos < c.orn.obj->size) {
        const uint8_t* o  = c.orn.obj->lines + 2u * c.orn.pos;
        c.noise_acc      += o[0] & 0x1fu;
        c.note            = wrap_note(c.note + static_cast<int8_t>(o[1]));
        step_line(c.orn, 2, 0);
    }
    c.tone_acc    = static_cast<int16_t>(c.tone_acc + (l[0] | l[1] << 8));
    int32_t slide = 0;
    if (c.slide_on) {
        c.sliding += c.glissade;
        slide      = c.sliding;
        if (c.steps != 0) {
            --c.steps;
            c.slide_on = c.steps != 0;
        }
    }
    const uint32_t tone = static_cast<uint32_t>(note_period(kAsm, c.note) + c.tone_acc + slide) & 0xfffu;
    regs_.set_tone(index, tone);
    const uint8_t flags = l[4];
    if ((flags & 1u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    // Громкость: (1 + уровень канала со скольжением) * уровень строки сэмпла / 16.
    int32_t vs = 0;
    if (c.vs_counter != 0) {
        --c.vs_counter;
        if (c.vs_counter == 0) {
            c.vs_counter = c.vs_period;
            vs           = c.vs_delta;
        }
    }
    c.attenuation               += ((flags & 2u) != 0 ? 1 : 0) - ((flags & 4u) != 0 ? 1 : 0) + vs;
    int32_t level                = c.attenuation + static_cast<int32_t>(c.volume);
    level                        = level < 0 ? 0 : level > 15 ? 15 : level;
    c.attenuation                = level - static_cast<int32_t>(c.volume);
    regs[kAyRegVolumeA + index]  = static_cast<uint8_t>((static_cast<uint32_t>(1 + level) * (l[3] & 0x0fu)) >> 4);
    const bool envelope          = c.env_enabled && (flags & 0x10u) == 0;
    if (envelope) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    const int32_t adding = static_cast<int8_t>(l[2]);
    if (envelope && (flags & 8u) != 0) {
        env_tone_ += static_cast<uint32_t>(adding);
        regs_.set_env_period(env_tone_);
    } else {
        c.noise_acc += static_cast<uint32_t>(adding);
        if ((flags & 8u) == 0) regs[kAyRegNoise] = static_cast<uint8_t>(c.noise_acc & 0x1fu);
    }
    if ((flags & 8u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
}

uint16_t Psc::version() const {
    const uint32_t v = data_ != nullptr ? id_version(data_) : 0u;
    return v != 0 ? bcd_version(v / 100u, v / 10u % 10u, v % 10u) : bcd_version(1, 0);
}

void Psc::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ == nullptr || std::memcmp(data_, "PSC V", 5) != 0 || std::memcmp(data_ + 9, " COMPILATION OF ", 16) != 0) return;
    // " BY " между названием и автором (без учёта регистра и пробелов).
    char by[5] = {};
    uint32_t n = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        const char ch = static_cast<char>(data_[kByAt + i]);
        if (ch != ' ') by[n++] = static_cast<char>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch);
    }
    const bool has_author = n == 2 && by[0] == 'B' && by[1] == 'Y';
    if (author) {
        if (has_author) ascii_field(data_ + kAuthorAt, 20, out, cap);
        return;
    }
    ascii_field(data_ + kTitleAt, has_author ? 20u : 44u, out, cap);
}

} // namespace soundsinth::chiptune
