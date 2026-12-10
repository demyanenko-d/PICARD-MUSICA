// SPDX-License-Identifier: MIT
#include "core/chiptune/asc.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kList      = 64; // таблица сэмплов или орнаментов: 32 слова
constexpr uint32_t kId        = 63;
constexpr uint32_t kRows      = 64;
constexpr uint32_t kUndefined = ~0u;
constexpr char kIdText[]      = "ASM COMPILATION OF ";

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

int32_t clamp(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

// Знаковое 5-битное поле младших бит.
int32_t sign5(uint8_t b) {
    return static_cast<int8_t>(static_cast<uint8_t>(b << 3)) / 8;
}

// Раскладка заголовка версии: смещение полей, предел данных.
struct Layout {
    uint32_t min_size, max_size, tempo_off, loop_off, pat_off, len_off;
};
constexpr Layout kLayout[2] = {{255, 0x2400, 0, ~0u, 1, 7}, {256, 0x3A00, 0, 1, 2, 8}};

// Виды команд ячейки.
enum Cmd : uint8_t { Envelope, EnvelopeOn, EnvelopeOff, Noise, ContSample, ContOrnament, Gliss, Slide, SlideNote, AmpSlide, BreakSample };

} // namespace

struct Asc::Cell {
    struct Command {
        uint8_t type;
        int32_t p1, p2;
    };
    int32_t note   = -1;
    int8_t enabled = -1;
    int8_t sample  = -1;
    int8_t orn     = -1;
    int8_t volume  = -1;
    int16_t tempo  = -1;
    uint32_t count = 0;
    Command cmd[12];

    Command* find(uint8_t type) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) return &cmd[i];
        }
        return nullptr;
    }
    void add(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        if (count < sizeof(cmd) / sizeof(cmd[0])) cmd[count++] = {type, p1, p2};
    }
    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        count = w;
        add(type, p1, p2);
    }
};

int32_t Asc::sniff(const uint8_t* d, uint32_t size) {
    for (int32_t v = 0; v < 2; ++v) {
        const Layout& l = kLayout[v];
        if (size < l.min_size) continue;
        const uint32_t n = size < l.max_size ? size : l.max_size;
        // Начало файла: старший байт смещения паттернов 0, смещения
        // сэмплов и орнаментов ограничены.
        const uint32_t pat = le16(d + l.pat_off), smp = le16(d + l.pat_off + 2), orn = le16(d + l.pat_off + 4);
        const uint32_t len = d[l.len_off], loop = v != 0 ? d[l.loop_off] : 0u;
        if (d[0] < 3 || d[0] > 0x32 || loop > 0x63 || len < 1 || len > 0x64) continue;
        const bool tables = (pat & 0xFF) >= 0x09u + v && (pat & 0xFF) <= 0xABu + v && pat <= 0xFF && smp >> 8 <= (v != 0 ? 0x35u : 0x21u) &&
                            orn >> 8 <= (v != 0 ? 0x37u : 0x22u);
        if (!tables) continue;
        const uint32_t header = l.len_off + 1u + len;
        bool positions        = true;
        for (uint32_t i = 0; i < len; ++i) {
            positions = positions && d[l.len_off + 1 + i] < 32;
        }
        if (!positions) continue;
        // Области: заголовок, идентификатор, паттерны, сэмплы, орнаменты, конец.
        const bool id          = header + kId <= n && std::memcmp(d + header, kIdText, sizeof(kIdText) - 1) == 0;
        const uint32_t addr[6] = {0, id ? header : kUndefined, pat, smp, orn, n};
        auto area              = [&addr](uint32_t a) {
            uint32_t best = kUndefined;
            for (uint32_t j = 0; j < 6; ++j) {
                if (j != a && addr[j] != kUndefined && addr[j] >= addr[a] && addr[j] - addr[a] < best) best = addr[j] - addr[a];
            }
            return best;
        };
        if (header > area(0) || area(5) != kUndefined || (id && area(1) < kId)) continue;
        if (smp < pat || area(3) == kUndefined || area(3) < kList || smp + kList > n || le16(d + smp) != kList) continue;
        if (orn < smp || area(4) == kUndefined || area(4) < kList || orn + kList > n || le16(d + orn) < kList) continue;
        return v;
    }
    return -1;
}

// Служебная область; учитывается и в конце задействованных данных.
bool Asc::service(uint32_t at, uint32_t bytes) {
    if (!ranges_.add(at, bytes, size_)) return false;
    end_ = at + bytes > end_ ? at + bytes : end_;
    return true;
}

// Строки до строки с битом 5, не дальше 150 (сэмпл) или 30 (орнамент) и не
// за конец данных; петля - от последней строки с битом 7 до последней с битом 6.
Asc::Object Asc::object(uint32_t offset, uint32_t line_bytes) const {
    Object o;
    if (offset + line_bytes > size_) return o;
    const uint32_t lim = line_bytes == 3 ? 150u : 30u, avail = (size_ - offset) / line_bytes;
    o.lines = data_ + offset;
    for (uint32_t i = 0; i < (avail < lim ? avail : lim); ++i) {
        const uint8_t b = o.lines[i * line_bytes];
        o.size          = i + 1;
        if ((b & 0x80) != 0) o.loop = i;
        if ((b & 0x40) != 0) o.limit = i;
        if ((b & 0x20) != 0) break;
    }
    return o;
}

// Ячейка с байта at. env - у канала за нотой идёт период огибающей (с 0xE0
// до 0xE1..0xEF в этом паттерне). broken - аргумент за концом данных.
uint32_t Asc::decode(uint32_t at, bool& env, Cell& cell, uint32_t& period, bool& broken) const {
    auto arg = [&]() -> uint32_t {
        if (at < size_) return data_[at++];
        broken = true;
        return 0;
    };
    while (at < size_ && !broken) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x55) {
            cell.note    = static_cast<int32_t>(cmd);
            cell.enabled = 1;
            if (env) {
                const int32_t tone = static_cast<int32_t>(arg());
                if (Cell::Command* e = cell.find(Envelope)) {
                    e->p2 = tone;
                } else {
                    cell.add(Envelope, 0xFF, tone);
                }
            }
            break;
        }
        if (cmd <= 0x5D) break;
        if (cmd == 0x5E) {
            cell.put(BreakSample);
            break;
        }
        if (cmd == 0x5F) {
            cell.enabled = 0;
            break;
        }
        if (cmd <= 0x9F) {
            period = cmd - 0x60;
        } else if (cmd <= 0xBF) {
            cell.sample = static_cast<int8_t>(cmd - 0xA0);
        } else if (cmd <= 0xDF) {
            cell.orn = static_cast<int8_t>(cmd - 0xC0);
        } else if (cmd <= 0xEF) {
            cell.volume = static_cast<int8_t>(cmd == 0xE0 ? 15u : cmd - 0xE0);
            env         = cmd == 0xE0;
            cell.put(env ? EnvelopeOn : EnvelopeOff);
        } else if (cmd == 0xF0) {
            const int32_t v = static_cast<int32_t>(arg());
            if (Cell::Command* c = cell.find(Noise)) {
                c->p1 = v;
            } else {
                cell.add(Noise, v);
            }
        } else if (cmd <= 0xF3) {
            if ((cmd & 1u) != 0) cell.put(ContSample);
            if ((cmd & 2u) != 0) cell.put(ContOrnament);
        } else if (cmd == 0xF4) {
            cell.tempo = static_cast<int16_t>(arg());
        } else if (cmd <= 0xF6) {
            cell.put(Gliss, 0, (cmd == 0xF5 ? -16 : 16) * static_cast<int32_t>(arg()));
        } else if (cmd == 0xF7 || cmd == 0xF9) {
            const int32_t steps = static_cast<int8_t>(arg());
            if (at < size_ && data_[at] <= 0x55) {
                cell.add(SlideNote, cmd == 0xF7 ? 1 : 0, steps);
            } else {
                cell.add(Slide, 0, steps);
            }
            if (cmd == 0xF7) cell.put(ContSample);
        } else if ((cmd & 0xF9u) == 0xF8) {
            if (Cell::Command* e = cell.find(Envelope)) {
                e->p1 = static_cast<int32_t>(cmd & 15u);
            } else {
                cell.add(Envelope, static_cast<int32_t>(cmd & 15u), -1);
            }
        } else if (cmd == 0xFB) {
            const uint32_t step = arg();
            cell.put(AmpSlide, static_cast<int32_t>(step & 31u), (step & 32u) != 0 ? -1 : 1);
        }
    }
    return at;
}

// Проход по паттерну: конец - канал A ждёт ячейку и видит 0xFF, либо ждущий
// канал за концом данных; длина не меньше 1. -1 - аргумент за концом данных,
// иначе номер строки на выходе.
int32_t Asc::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns) {
    const uint32_t entry = pat_off_ + pattern * 6u;
    if (entry + 6u > size_) return -1;
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    bool env[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = start[c] = pat_off_ + le16(data_ + entry + 2 * c);
    }
    rows.count    = 0;
    uint32_t line = 0, last = 0;
    bool ended = false, broken = false;
    for (; line < kRows && !broken; ++line) {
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
        last             = line;
        const uint32_t r = rows.count++;
        rows.line[r]     = static_cast<uint16_t>(line);
        rows.env[r]      = 0;
        rows.tempo[r]    = 0;
        for (uint32_t c = 0; c < 3; ++c) {
            rows.cell[r][c] = 0;
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            rows.cell[r][c]  = static_cast<uint16_t>(at[c]);
            rows.env[r]     |= static_cast<uint8_t>(env[c] ? 1u << c : 0u);
            Cell cell;
            at[c]      = decode(at[c], env[c], cell, period[c], broken);
            counter[c] = period[c];
            // Скорость - свойство строки: последний по каналам код 0xF4.
            if (cell.tempo >= 0) rows.tempo[r] = static_cast<uint8_t>(cell.tempo);
            if (used_samples != nullptr && cell.sample >= 0) *used_samples |= 1u << cell.sample;
            if (used_orns != nullptr && cell.orn >= 0) *used_orns |= 1u << cell.orn;
        }
    }
    rows.size = ended ? (line > 1 ? line : 1u) : last + 1u;
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        if (start[c] < size_ && stop > end_) end_ = stop;
    }
    return broken ? -1 : static_cast<int32_t>(line);
}

bool Asc::open(const uint8_t* data, uint32_t size) {
    const int32_t v = sniff(data, size);
    if (v < 0) return false;
    const Layout& l = kLayout[v];
    data_           = data;
    size_           = size < l.max_size ? size : l.max_size;
    version_        = static_cast<uint32_t>(v);
    pat_off_        = le16(data + l.pat_off);
    header_         = l.len_off + 1u + data[l.len_off];
    if (!service(0, header_) || header_ + kId > size_) return false;
    end_ = header_ + kId;
    if (std::memcmp(data + header_, kIdText, sizeof(kIdText) - 1) == 0 && !service(header_, kId)) return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < data[l.len_off]; ++i) {
        used |= 1u << data[l.len_off + 1 + i];
    }
    uint32_t used_samples = 1u << 0, used_orns = 1u << 0;
    bool any = false;
    for (uint32_t p = 0; p < 32; ++p) {
        if ((used & (1u << p)) == 0) continue;
        if (!service(pat_off_ + 6u * p, 6)) return false;
        const int32_t lines = scan(p, rows_, &used_samples, &used_orns);
        if (lines < 0) return false;
        any = any || lines >= 1;
    }
    if (!any) return false;
    // Таблицы сэмплов и орнаментов: смещения используемых номеров растут на
    // кратное длине строки.
    const uint32_t smp = le16(data + l.pat_off + 2), orn = le16(data + l.pat_off + 4);
    for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t base = k == 0 ? smp : orn, line = k == 0 ? 3u : 2u, mask = k == 0 ? used_samples : used_orns;
        if (!service(base, kList)) return false;
        uint32_t prev = le16(data + base) - line;
        for (uint32_t i = 0; i < 32; ++i) {
            if ((mask & (1u << i)) == 0) continue;
            const uint32_t cur = le16(data + base + 2 * i);
            if (cur <= prev || (cur - prev) % line != 0) return false;
            prev           = cur;
            const Object o = object(base + cur, line);
            if (k == 0 && o.lines == nullptr) return false; // сэмпл обязан быть в данных
            (k == 0 ? samples_ : orns_)[i] = o;
            const uint32_t stop            = base + cur + o.size * line;
            end_                           = o.lines != nullptr && stop > end_ ? stop : end_;
        }
    }
    if (end_ < l.min_size) return false;
    tempo_ = data[0];
    enter(0);
    return true;
}

void Asc::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kLayout[version_].len_off + 1 + pos], rows_, nullptr, nullptr);
    line_ = row_ = quirk_ = 0;
    if (rows_.count != 0 && rows_.line[0] == 0 && rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
    const uint32_t loop = version_ != 0 ? data_[1] : 0u;
    if (pos == loop && loop_temp_ == 0) loop_temp_ = tempo_;
}

void Asc::Slider::set(int32_t s, int32_t range) {
    steps    = s;
    glissade = -range / (s != 0 ? s : 1);
    sliding  = s != 0 ? -glissade * s : 0;
}

void Asc::Slider::update() {
    if (steps == 0) return;
    if (steps > 0) {
        --steps;
        if (steps == 0) sliding = glissade = 0;
    }
    sliding += glissade;
}

// Ячейка на первом кадре строки.
void Asc::new_cell(Chan& c, const Cell& cell) {
    // Ячейка без данных (только период или 0x56..0x5D) скольжений не снимает.
    if (cell.enabled < 0 && cell.note < 0 && cell.sample < 0 && cell.orn < 0 && cell.volume < 0 && cell.count == 0) return;
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    c.vol_count   = 0;
    c.slide.steps = 0;
    bool cont_smp = false, cont_orn = false;
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Envelope:
                if (k.p1 != 0xFF) {
                    regs_.r[13] = static_cast<uint8_t>(k.p1);
                    regs_.env   = true;
                }
                if (k.p2 != -1) {
                    env_tone_   = static_cast<uint32_t>(k.p2);
                    regs_.r[11] = static_cast<uint8_t>(env_tone_ & 0xFFu);
                    regs_.r[12] = static_cast<uint8_t>(env_tone_ >> 8);
                }
                break;
            case EnvelopeOn:
                c.envelope = true;
                break;
            case EnvelopeOff:
                c.envelope = false;
                break;
            case Noise:
                c.base_noise = k.p1;
                break;
            case ContSample:
                cont_smp = true;
                break;
            case ContOrnament:
                cont_orn = true;
                break;
            case Gliss:
                c.slide.glissade = k.p2;
                c.slide.steps    = -1;
                break;
            case Slide:
                c.slide.set(k.p2, c.slide.sliding / 16 * 16);
                break;
            case SlideNote: {
                const int32_t cur = c.slide.sliding / 16 * 16;
                const int32_t range =
                    cell.note >= 0 ? -16 * (note_period(kAsm, cell.note) - note_period(kAsm, static_cast<int32_t>(c.note))) + (k.p1 != 0 ? cur : 0) : cur;
                c.slide.set(k.p2, range);
                break;
            }
            case AmpSlide:
                c.vol_count = c.vol_delay = static_cast<uint32_t>(k.p1);
                c.vol_step                = k.p2;
                break;
            case BreakSample:
                c.brk = true;
                break;
            default:
                break;
        }
    }
    if (cell.orn >= 0) c.orn = static_cast<uint32_t>(cell.orn);
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.note >= 0) {
        c.note  = static_cast<uint32_t>(cell.note);
        c.noise = c.base_noise;
        if (c.slide.steps <= 0) c.slide.sliding = 0;
        if (!cont_smp) {
            c.cur_sample = c.sample;
            c.pos_smp    = 0;
            c.vol_addon = c.deviation = 0;
            c.brk                     = false;
        }
        if (!cont_orn) {
            c.cur_orn    = c.orn;
            c.pos_orn    = 0;
            c.note_addon = 0;
        }
    }
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
}

void Asc::frame(ChipRegs& out) {
    regs_.env  = false;
    regs_.r[7] = 0;
    if (quirk_ == 0) {
        if (line_ == 0) {
            for (Chan& c : ch_) {
                c.base_noise = 0;
            }
        }
        if (row_ < rows_.count && rows_.line[row_] == line_) {
            for (uint32_t i = 0; i < 3; ++i) {
                const uint32_t at = rows_.cell[row_][i];
                if (at == 0) continue;
                Cell cell;
                bool env = (rows_.env[row_] & (1u << i)) != 0, broken = false;
                uint32_t period = 0;
                decode(at, env, cell, period, broken);
                new_cell(ch_[i], cell);
            }
            ++row_;
        }
    }
    for (uint32_t i = 0; i < 3; ++i) {
        synth(ch_[i], i);
    }
    out = regs_;
    if (++quirk_ < tempo_) return;
    quirk_ = 0;
    if (++line_ < rows_.size) {
        if (row_ < rows_.count && rows_.line[row_] == line_ && rows_.tempo[row_] != 0) tempo_ = rows_.tempo[row_];
        return;
    }
    const uint32_t len = data_[kLayout[version_].len_off];
    if (pos_ + 1u < len) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    const uint32_t saved = loop_temp_, loop = version_ != 0 ? data_[1] : 0u;
    enter(loop < len ? loop : 0u);
    if (saved != 0) tempo_ = saved;
}

// Кадр канала.
void Asc::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[8 + index] = 0;
        return;
    }
    const Object& smp = samples_[c.cur_sample];
    const Object& orn = orns_[c.cur_orn];
    // Строка за концом: тишина, тон и шум выключены (b2 = 0x09).
    const uint8_t* s = c.pos_smp < smp.size ? smp.lines + 3 * c.pos_smp : nullptr;
    const uint8_t* o = c.pos_orn < orn.size ? orn.lines + 2 * c.pos_orn : nullptr;
    const uint8_t s0 = s != nullptr ? s[0] : 0, s1 = s != nullptr ? s[1] : 0, s2 = s != nullptr ? s[2] : 0x09;
    const uint32_t command = (s2 & 6u) >> 1;
    const bool env_enable  = command == 1;
    const bool noise_mask  = (s2 & 8u) != 0;

    if (c.vol_count >= 2) {
        --c.vol_count;
    } else if (c.vol_count != 0) {
        c.vol_addon += c.vol_step;
        c.vol_count  = c.vol_delay;
    }
    c.vol_addon            = clamp(c.vol_addon + (command == 2 ? -1 : command == 3 ? 1 : 0), -15, 15);
    c.deviation           += static_cast<int8_t>(s1);
    c.note_addon           = static_cast<int8_t>(c.note_addon + (o != nullptr ? static_cast<int8_t>(o[1]) : 0));
    const int8_t ht        = static_cast<int8_t>(static_cast<int8_t>(c.note) + c.note_addon);
    const int32_t half     = clamp(ht, 0, 0x55);
    const int32_t sliding  = c.slide.sliding;
    const uint32_t tone    = static_cast<uint32_t>(note_period(kAsm, half) + c.deviation + sliding / 16) & 0xFFFu;
    regs[2 * index]        = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1]    = static_cast<uint8_t>(tone >> 8);
    regs[8 + index]        = static_cast<uint8_t>((c.volume + 1u) * static_cast<uint32_t>(clamp(c.vol_addon + static_cast<int32_t>(s2 >> 4), 0, 15)) / 16u);
    if (c.envelope && env_enable) regs[8 + index] |= 0x10u;
    c.noise += o != nullptr ? sign5(o[0]) : 0;
    if ((s2 & 1u) != 0) regs[7] |= static_cast<uint8_t>(1u << index);
    if (noise_mask && env_enable) {
        env_tone_ += static_cast<uint32_t>(sign5(s0));
        regs[11]   = static_cast<uint8_t>(env_tone_ & 0xFFu);
        regs[12]   = static_cast<uint8_t>(env_tone_ >> 8);
    } else {
        c.noise += sign5(s0);
    }
    if (!noise_mask) {
        regs[6] = static_cast<uint8_t>(static_cast<uint32_t>(c.noise + sliding / 256) & 31u);
    } else {
        regs[7] |= static_cast<uint8_t>(8u << index);
    }
    c.slide.update();
    if (c.pos_smp++ >= smp.limit) {
        if (!c.brk) {
            c.pos_smp = smp.loop;
        } else if (c.pos_smp >= smp.size) {
            c.enabled = false;
        }
    }
    if (c.pos_orn++ >= orn.limit) c.pos_orn = orn.loop;
}

void Asc::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ == nullptr || header_ + kId > size_ || std::memcmp(data_ + header_, kIdText, sizeof(kIdText) - 1) != 0) return;
    const uint8_t* id = data_ + header_;
    // " BY " между названием и автором - без пробелов и без учёта регистра.
    uint32_t from = 39, to = 43;
    while (from < to && id[from] == ' ') {
        ++from;
    }
    while (to > from && id[to - 1] == ' ') {
        --to;
    }
    const bool by = to - from == 2 && (id[from] | 0x20) == 'b' && (id[from + 1] | 0x20) == 'y';
    if (author) {
        if (by) ascii_field(id + 43, 20, out, cap);
        return;
    }
    ascii_field(id + 19, by ? 20u : 44u, out, cap);
}

} // namespace soundsinth::chiptune
