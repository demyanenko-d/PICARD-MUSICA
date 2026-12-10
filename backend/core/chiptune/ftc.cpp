// SPDX-License-Identifier: MIT
#include "core/chiptune/ftc.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader      = 212; // позиции - сразу за заголовком
constexpr uint32_t kMaxPatterns = 32;
constexpr uint32_t kRows        = 64;
constexpr uint32_t kMinSize     = 256;
constexpr uint32_t kMaxLines    = 80;
constexpr uint32_t kUndefined   = ~0u;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

// Виды команд ячейки.
enum Cmd : uint8_t { Envelope, EnvelopeOff, Noise, Retrig, Slide, SlideNote };

// Области модуля и базовый адрес Z80. Данные первого паттерна канала A
// считаются лежащими сразу за словом 0xFFFF в таблице паттернов. false -
// проверки ZXTune не прошли.
bool areas(const uint8_t* d, uint32_t size, uint32_t& base) {
    enum { Header, Positions, Patterns, PatternsData, Samples, Ornaments, End, Count };
    uint32_t a[Count] = {0, kHeader, le16(d + 0x4B), kUndefined, kUndefined, kUndefined, size};
    // Размер области - до ближайшего адреса другой не раньше её; нет такой
    // области - 0, у последней размера нет.
    auto area = [&a](uint32_t k) {
        if (a[k] == kUndefined) return uint32_t{0};
        uint32_t best = kUndefined;
        for (uint32_t j = 0; j < Count; ++j) {
            if (j != k && a[j] != kUndefined && a[j] >= a[k] && a[j] - a[k] < best) best = a[j] - a[k];
        }
        return best;
    };
    base                     = 0;
    const uint32_t first_smp = le16(d + 0x52), first_orn = le16(d + 0x92);
    if (area(Patterns) >= 6 && first_smp < first_orn) {
        uint32_t data_addr = 0;
        for (uint32_t at = a[Patterns]; at + 6u <= size; at += 6) {
            const uint32_t w = le16(d + at);
            if (w == 0xFFFF) {
                if (data_addr >= at + 2u) {
                    base            = data_addr - (at + 2u);
                    a[PatternsData] = at + 2u;
                    // Первые сэмпл и орнамент - если за базой и их заголовок
                    // в данных.
                    if (first_smp > base && first_smp - base + 5u <= size) a[Samples] = first_smp - base;
                    if (first_orn > base && first_orn - base + 5u <= size) a[Ornaments] = first_orn - base;
                }
                break;
            }
            if (data_addr == 0 && w != 0) data_addr = w;
        }
    }
    const uint32_t pos = area(Positions), smp = area(Samples), orn = area(Ornaments);
    return area(Header) >= kHeader && area(End) == kUndefined && pos != kUndefined && pos >= 3 && smp != kUndefined && smp >= 8 && orn != kUndefined &&
           orn >= 5;
}

} // namespace

// Ячейка канала: нота или пауза, номера, громкость, скорость строки и
// команды в порядке исполнения.
struct Ftc::Cell {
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
    bool broken    = false; // аргумент за концом данных или скорость вне 3..255
    uint32_t count = 0;
    Command cmd[8];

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
    void update(uint8_t type, int32_t p1) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) {
                cmd[i].p1 = p1;
                return;
            }
        }
        put(type, p1);
    }
    // Каждый раз новая.
    void add(uint8_t type, int32_t p1) {
        if (count < 8) cmd[count++] = {type, p1, 0};
    }
};

bool Ftc::sniff(const uint8_t* d, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || d[0x45] < 3 || d[0x46] == 0xFF || d[0x4C] > 2 || d[0xD4] > 0x1F || (d[0xD6] != 0xFF && d[0xD6] > 0x1F)) return false;
    for (uint32_t i = 0; i < 65; ++i) {
        const uint8_t hi = d[0x53 + 2 * i];
        if (hi > 0x3F && hi < 0x64) return false; // старшие байты адресов сэмплов и орнаментов
    }
    uint32_t base = 0;
    return areas(d, size, base);
}

// Ячейка с байта at; возвращает начало следующей.
uint32_t Ftc::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x1F) {
            cell.sample = static_cast<int8_t>(cmd);
        } else if (cmd <= 0x2F) {
            cell.volume = static_cast<int8_t>(cmd - 0x20);
        } else if (cmd == 0x30) {
            cell.enabled = 0;
            period       = 0;
            break;
        } else if (cmd <= 0x3E) {
            if (at + 2u > size_) {
                cell.broken = true;
                break;
            }
            cell.put(Envelope, static_cast<int32_t>(cmd - 0x30), le16(data_ + at));
            at += 2;
        } else if (cmd == 0x3F) {
            cell.put(EnvelopeOff);
        } else if (cmd <= 0x5F) {
            period = cmd - 0x40;
            break;
        } else if (cmd <= 0xCB) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd - 0x60);
            period       = 0;
            break;
        } else if (cmd <= 0xEC) {
            cell.orn = static_cast<int8_t>(cmd - 0xCC);
        } else if (cmd == 0xED) {
            if (at + 2u > size_) {
                cell.broken = true;
                break;
            }
            cell.put(Slide, 0, static_cast<int16_t>(le16(data_ + at)));
            at += 2;
        } else {
            if (at >= size_) {
                cell.broken = true;
                break;
            }
            const uint32_t arg = data_[at++];
            if (cmd == 0xEE) {
                cell.add(SlideNote, static_cast<int32_t>(arg));
            } else if (cmd == 0xEF) {
                if (minor_ >= 8 && arg == 0xFE) {
                    cell.put(Retrig);
                } else {
                    cell.update(Noise, static_cast<int32_t>(arg));
                }
            } else if (arg < 3) {
                cell.broken = true;
                break;
            } else {
                cell.tempo = static_cast<int16_t>(arg);
            }
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой строки. Конец - канал A
// ждёт ячейку и видит 0xFF, либо ждущий канал за концом данных; длина тогда
// не меньше 1. Без конца за 64 строки длина - последняя разобранная
// строка + 1. Возвращает номер строки на выходе.
int32_t Ftc::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns, bool* broken, uint32_t* end) const {
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = start[c] = le16(data_ + pat_off_ + 6 * pattern + 2 * c) - base_;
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
            if (used_orns != nullptr && cell.orn >= 0) used_orns[cell.orn >> 5] |= 1u << (cell.orn & 31);
            if (broken != nullptr && cell.broken) *broken = true;
            counter[c] = period[c];
        }
    }
    rows.size = ended ? (line > 1u ? line : 1u) : last + 1u;
    for (uint32_t c = 0; end != nullptr && c < 3; ++c) {
        if (start[c] >= size_) continue;
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        *end                = stop > *end ? stop : *end;
    }
    return static_cast<int32_t>(line);
}

// Сэмпл (строка 5 байт) или орнамент (2 байта) по адресу word: заголовок
// Size, Loop, LoopLimit; в файле Size + 1 строк, играется LoopLimit + 1 (до
// 80). false - не прошли проверки ZXTune.
bool Ftc::object(uint32_t word, uint32_t line_bytes, Object& o, uint32_t& end) const {
    if (word < base_) return false;
    const uint32_t off = word - base_;
    if (off + 3u + line_bytes > size_) return false;
    const uint32_t stored = data_[off] + 1u, limit = data_[off + 2] + 1u, loop = data_[off + 1];
    const uint32_t need = 3u + stored * line_bytes;
    if (limit > stored || loop > limit || need > size_ - off || limit > kMaxLines) return false;
    o.lines = data_ + off + 3;
    o.size  = limit;
    o.loop  = loop < limit ? loop : limit;
    end     = off + need > end ? off + need : end;
    return true;
}

bool Ftc::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_    = data;
    size_    = size < kMaxSize ? size : kMaxSize;
    pat_off_ = le16(data + 0x4B);
    areas(data, size_, base_);
    const uint8_t* editor = data + 0x33;
    if (editor[16] >= '0' && editor[16] <= '9' && editor[17] >= '0' && editor[17] <= '9') minor_ = 10u * (editor[16] - '0') + (editor[17] - '0');
    table_ = minor_ < 7 ? &kProTracker2 : data[0x32] == 0x01 ? &kSoundTracker : data[0x32] == 0x02 ? &kFastTracker : &kProTracker2;

    // Конец задействованных данных (учёт ZXTune): заголовок, позиции с
    // маркером, записи паттернов, потоки каналов, сэмплы, орнаменты.
    uint32_t end = kHeader, used = 0;
    for (;; ++positions_) {
        const uint32_t at = kHeader + 2 * positions_;
        if (at + 2u > size_) return false;
        end = at + 2u;
        if (data[at] == 0xFF) break;
        if (data[at] >= kMaxPatterns) return false;
        used |= 1u << data[at];
    }
    uint32_t max_pat = 0;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) != 0) max_pat = p;
    }
    const uint32_t min_cell = pat_off_ + max_pat * 6u;
    uint32_t used_samples = 1u << 0, used_orns[2] = {1u << 0, 0};
    bool any_pattern = false, broken = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const uint32_t entry = pat_off_ + 6u * p;
        if (entry + 6u > size_) return false;
        end = entry + 6u > end ? entry + 6u : end;
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t word = le16(data + entry + 2 * c);
            if (word < base_ || word - base_ < min_cell || word - base_ >= size_) return false;
        }
        any_pattern = scan(p, rows_, &used_samples, used_orns, &broken, &end) >= 1 || any_pattern;
    }
    if (!any_pattern || broken) return false;

    // Сэмплы: хоть один не пустой - длиннее строки или первая строка не из
    // нулей.
    bool any_sample = false;
    for (uint32_t i = 0; i < 32; ++i) {
        if ((used_samples & (1u << i)) == 0) continue;
        Object& o = samples_[i];
        if (!object(le16(data + 0x52 + 2 * i), 5, o, end)) return false;
        any_sample = any_sample || o.size > 1 || std::memcmp(o.lines, "\0\0\0\0\0", 5) != 0;
    }
    if (!any_sample) return false;
    uint32_t max_orn = 0;
    for (uint32_t i = 0; i < 33; ++i) {
        if ((used_orns[i >> 5] & (1u << (i & 31))) == 0) continue;
        max_orn = i;
        if (!object(le16(data + 0x92 + 2 * i), 2, orns_[i], end)) return false;
    }
    // Орнаменты за наибольшим используемым - только для размера модуля.
    for (uint32_t i = max_orn + 1u; i < 33; ++i) {
        const uint32_t word = le16(data + 0x92 + 2 * i);
        if (word < base_ || word - base_ + 5u > size_) continue;
        const uint32_t off = word - base_, need = 3u + (data[off] + 1u) * 2u;
        if (need <= size_ - off && off + need > end) end = off + need;
    }
    if (end < kMinSize) return false;
    for (Chan& c : ch_) {
        c.smp     = &samples_[0];
        c.smp_pos = samples_[0].size; // сэмпл выключен
        c.orn     = &orns_[0];
    }
    tempo_ = data[0x45];
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость строки 0 действует сразу.
void Ftc::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kHeader + 2 * pos], rows_, nullptr, nullptr, nullptr, nullptr);
    line_  = 0;
    quirk_ = 0;
    if (rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
}

void Ftc::frame(ChipRegs& out) {
    regs_.env  = false;
    regs_.r[7] = 0;
    if (quirk_ == 0) {
        if (line_ == 0) transposition_ = static_cast<int8_t>(data_[kHeader + 2 * pos_ + 1]);
        for (uint32_t c = 0; line_ < rows_.size && c < 3; ++c) {
            const uint32_t at = rows_.cell[line_][c];
            if (at == 0) continue;
            Cell cell;
            uint32_t period = 0;
            decode(at, cell, period);
            new_cell(ch_[c], cell);
        }
    }
    if (env_dirty_) {
        regs_.r[13] = static_cast<uint8_t>(env_type_);
        regs_.env   = true;
        env_dirty_  = false;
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
    ++loops_;
    enter(data_[0x46] < positions_ ? data_[0x46] : 0u);
}

// Ячейка на первом кадре строки. Пауза
// выключает сэмпл по длине прежнего: номер сэмпла меняется позже.
void Ftc::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) {
        c.smp_pos       = cell.enabled != 0 ? 0u : c.smp->size;
        c.smp_noise_acc = c.noise_acc = c.note_acc = c.tone_acc = c.env_acc = 0;
        c.volume_slide                                                      = 0;
        c.orn_pos                                                           = 0;
        c.sliding = c.glissade = c.direction = 0;
    }
    if (cell.note >= 0) {
        c.prev_note = c.note;
        c.note      = cell.note + transposition_;
    }
    if (cell.sample >= 0) c.smp = &samples_[cell.sample];
    if (cell.orn >= 0) {
        c.orn       = &orns_[cell.orn];
        c.orn_pos   = 0;
        c.noise_acc = c.note_acc = 0;
    }
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Envelope:
                env_type_     = static_cast<uint32_t>(k.p1);
                env_dirty_    = true;
                c.envelope    = static_cast<uint16_t>(k.p2);
                c.env_enabled = true;
                break;
            case EnvelopeOff:
                c.env_enabled = false;
                break;
            case Noise:
                c.noise = k.p1;
                break;
            case Retrig:
                env_dirty_ = true;
                break;
            case Slide:
                c.glissade = k.p2;
                break;
            default: { // SlideNote
                const int32_t slide = note_period(*table_, c.prev_note) - note_period(*table_, c.note);
                c.sliding           = slide;
                c.glissade          = slide >= 0 ? -k.p1 : k.p1;
                c.direction         = slide >= 0 ? -1 : 1;
                break;
            }
        }
    }
}

// Кадр канала.
void Ftc::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    // Строка орнамента: шум (биты 0-4), копить ноту (бит 6) и шум (бит 7),
    // добавка ноты; за концом - нули.
    uint8_t orn[2] = {0, 0};
    if (c.orn_pos < c.orn->size) std::memcpy(orn, c.orn->lines + 2u * c.orn_pos, 2);
    const int32_t note_addon  = c.note_acc + static_cast<int8_t>(orn[1]);
    const int32_t noise_addon = c.noise_acc + (orn[0] & 31);
    if ((orn[0] & 0x40) != 0) c.note_acc = note_addon;
    if ((orn[0] & 0x80) != 0) c.noise_acc = noise_addon;
    if (++c.orn_pos == c.orn->size) c.orn_pos = c.orn->loop;

    if (c.smp_pos < c.smp->size) {
        const uint8_t* l = c.smp->lines + 5u * c.smp_pos;
        // Шум: добавка строки копится по биту 7, бит 6 - выключен.
        const int32_t smp_noise = c.smp_noise_acc + (l[0] & 31);
        if ((l[0] & 0x80) != 0) c.smp_noise_acc = smp_noise;
        if ((l[0] & 0x40) != 0) {
            regs[7] |= static_cast<uint8_t>(8u << index);
        } else {
            regs[6] = static_cast<uint8_t>((c.noise + noise_addon + smp_noise) & 31);
        }
        // Тон: 12 бит добавки, копится по биту 7, бит 6 - выключен.
        c.tone_addon = c.tone_acc + ((l[2] & 15) << 8 | l[1]);
        if ((l[2] & 0x80) != 0) c.tone_acc = c.tone_addon;
        if ((l[2] & 0x40) != 0) regs[7] |= static_cast<uint8_t>(1u << index);
        // Громкость со скольжением: бит 5 - шаг на 1, бит 4 - вниз.
        c.volume_slide  += (l[3] & 0x20) != 0 ? ((l[3] & 0x10) != 0 ? -1 : 1) : 0;
        int32_t v        = static_cast<int32_t>(l[3] & 15) + c.volume_slide;
        v                = v < 0 ? 0 : v > 15 ? 15 : v;
        regs[8 + index]  = static_cast<uint8_t>(((c.volume * 17u + (c.volume > 7 ? 1u : 0u)) * static_cast<uint32_t>(v) + 128u) / 256u);
        // Огибающая: сдвиг вычитается из периода, копится по биту 7, бит 6 - разрешена.
        const int32_t env = c.env_acc + static_cast<int8_t>(l[4]);
        if ((l[3] & 0x80) != 0) c.env_acc = env;
        if ((l[3] & 0x40) != 0 && c.env_enabled) {
            const uint32_t tone  = (c.envelope - static_cast<uint32_t>(env)) & 0xFFFFu;
            regs[8 + index]     |= 0x10u;
            regs[11]             = static_cast<uint8_t>(tone & 0xFFu);
            regs[12]             = static_cast<uint8_t>(tone >> 8);
        }
        if (++c.smp_pos == c.smp->size) c.smp_pos = c.smp->loop;
    } else {
        regs[8 + index]  = 0;
        regs[7]         |= static_cast<uint8_t>(9u << index);
    }
    // Скольжение тона: при смене знака у направленного - стоп.
    c.sliding += c.glissade;
    if ((c.direction > 0 && c.sliding >= 0) || (c.direction < 0 && c.sliding < 0)) c.sliding = c.glissade = 0;
    const uint32_t tone = static_cast<uint32_t>(note_period(*table_, c.note + note_addon) + c.tone_addon + c.sliding) & 0xFFFu;
    regs[2 * index]     = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1] = static_cast<uint8_t>(tone >> 8);
}

void Ftc::title(char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ != nullptr && std::memcmp(data_, "Module: ", 8) == 0) ascii_field(data_ + 8, 42, out, cap);
}

} // namespace soundsinth::chiptune
