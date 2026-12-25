// SPDX-License-Identifier: MIT
#include "core/chiptune/asc.h"

#include <cstring>
#include <iterator>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kList = 64; // таблица сэмплов или орнаментов: 32 слова
constexpr uint32_t kId   = 63;
constexpr uint32_t kRows = 64;
// Команда огибающей без формы или без периода.
constexpr int32_t kNoEnvType = 0xff;
constexpr int32_t kNoEnvTone = -1;
// Команды 0xF8, 0xFA, 0xFC, 0xFE - огибающая формы cmd & 0x0F (8, 10, 12, 14).
constexpr bool is_envelope_type(uint32_t cmd) {
    return (cmd & 0xf9u) == 0xf8u;
}
// Скольжение копится в 1/16 периода тона и в 1/256 шага шума.
constexpr int32_t kSlideScale      = 16;
constexpr int32_t kNoiseSlideScale = 256;
constexpr char kIdText[]           = "ASM COMPILATION OF ";

using util::le16;

// Знаковое 5-битное поле младших бит.
// Код ASM до 0.12 -> код ASC; 0 - пропустить (у предшественника его нет).
uint32_t early_code(uint32_t c) {
    if (c <= 0x55 || c == 0xff || (c >= 0xf8 && (c & 1u) == 0)) return c; // нота, конец, тип огибающей
    if (c <= 0x7d) return 0x56;                                           // конец ячейки
    if (c <= 0x7f) return c - 0x20;                                       // 0x5E, 0x5F
    if (c <= 0xbf) return c + 0x20;                                       // сэмпл, орнамент
    if (c <= 0xcf) return c + 0x20;                                       // огибающая, громкость
    return 0;
}

int32_t sign5(uint8_t b) {
    return static_cast<int8_t>(static_cast<uint8_t>(b << 3)) / 8;
}

// Раскладка заголовка версии: смещение полей, предел данных.
struct Layout {
    uint32_t min_size, max_size, tempo_off, loop_off, pat_off, len_off;
};
constexpr Layout kLayout[2] = {{255, 0x2400, 0, ~0u, 1, 7}, {256, 0x3a00, 0, 1, 2, 8}};

// Виды команд ячейки.
enum class Cmd : uint8_t { Envelope, EnvelopeOn, EnvelopeOff, Noise, ContSample, ContOrnament, Gliss, Slide, SlideNote, AmpSlide, BreakSample };

} // namespace

struct Asc::Cell {
    struct Command {
        Cmd type;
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
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::BreakSample) + 1u, "a cell holds one command of each kind");

    // Без данных: только период или 0x56..0x5D.
    bool empty() const { return enabled < 0 && note < 0 && sample < 0 && orn < 0 && volume < 0 && count == 0; }
    Command* find(Cmd type) {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) return &cmd[i];
        }
        return nullptr;
    }
    void add(Cmd type, int32_t p1 = 0, int32_t p2 = 0) {
        if (count < std::size(cmd)) cmd[count++] = {type, p1, p2};
    }
    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(Cmd type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        count = w;
        add(type, p1, p2);
    }
};

int32_t Asc::sniff(const uint8_t* data, uint32_t size) {
    // Темп - один байт у обеих раскладок, и короче меньшего предела обе
    // отказывают: до цикла (отсекает 82% смещений поиска).
    static_assert(kLayout[0].tempo_off == 0 && kLayout[1].tempo_off == 0 && kLayout[0].min_size <= kLayout[1].min_size);
    if (size < kLayout[0].min_size || data[0] < 3 || data[0] > 0x32) return -1;
    for (int32_t v = 0; v < 2; ++v) {
        const Layout& l = kLayout[v];
        if (size < l.min_size) continue;
        const uint32_t n = size < l.max_size ? size : l.max_size;
        // Начало файла: старший байт смещения паттернов 0, смещения
        // сэмплов и орнаментов ограничены.
        const uint32_t pat = le16(data + l.pat_off), smp = le16(data + l.pat_off + 2), orn = le16(data + l.pat_off + 4);
        const uint32_t len = data[l.len_off], loop = v != 0 ? data[l.loop_off] : 0u;
        if (loop > 0x63 || len < 1 || len > 0x64) continue;
        const bool tables = (pat & 0xffu) >= 0x09u + v && (pat & 0xffu) <= 0xabu + v && pat <= 0xff && smp >> 8 <= (v != 0 ? 0x35u : 0x21u) &&
                            orn >> 8 <= (v != 0 ? 0x37u : 0x22u);
        if (!tables) continue;
        const uint32_t header = l.len_off + 1u + len;
        bool positions        = true;
        for (uint32_t i = 0; i < len; ++i) {
            positions = positions && data[l.len_off + 1 + i] < 32;
        }
        if (!positions) continue;
        // Области: заголовок, идентификатор, паттерны, сэмплы, орнаменты, конец.
        const bool id = header + kId <= n && std::memcmp(data + header, kIdText, sizeof(kIdText) - 1) == 0;
        enum { Header, Id, Patterns, Samples, Orns, End, Count };
        const uint32_t addr[Count] = {0, id ? header : kUndefined, pat, smp, orn, n};
        if (header > area_size(addr, Header) || area_size(addr, End) != kUndefined || (id && area_size(addr, Id) < kId)) continue;
        if (smp < pat || !area_fits(addr, Samples, kList) || smp + kList > n || le16(data + smp) != kList) continue;
        if (orn < smp || !area_fits(addr, Orns, kList) || orn + kList > n || le16(data + orn) < kList) continue;
        return v;
    }
    return -1;
}

bool Asc::service(ServiceRanges& ranges, uint32_t at, uint32_t bytes) {
    if (!ranges.add(at, bytes, size_)) return false;
    extend_end(end_, at + bytes);
    return true;
}

// Строки до строки с битом 5, не дальше 150 (сэмпл) или 30 (орнамент) и не
// за конец данных; петля - от последней строки с битом 7 до последней с битом 6.
// Без бита 6 петли нет: сэмпл после последней строки смолкает, орнамент
// больше не прибавляет (родные проигрыватели 1228-1649, Ay_Emul).
Asc::Object Asc::object(uint32_t offset, uint32_t line_bytes) const {
    Object o;
    if (offset + line_bytes > size_) return o;
    const uint32_t lim = line_bytes == 3 ? 150u : 30u, avail = (size_ - offset) / line_bytes;
    o.lines = data_ + offset;
    for (uint32_t i = 0; i < (avail < lim ? avail : lim); ++i) {
        const uint8_t b = o.lines[i * line_bytes];
        o.size          = i + 1;
        if ((b & 0x80u) != 0) o.loop = i;
        if ((b & 0x40u) != 0) {
            o.limit  = i;
            o.looped = true;
        }
        if ((b & 0x20u) != 0) break;
    }
    if (!o.looped) o.limit = o.size != 0 ? o.size - 1u : 0u;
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
        uint32_t cmd = data_[at++];
        // Поток ASM до 0.12 (Ay_Emul, as0.htm): тот же разбор после перевода
        // кода; шум и пропуск строк - другой длины.
        if (early_) {
            if (cmd >= 0xd0 && cmd <= 0xef) {
                cell.add(Cmd::Noise, static_cast<int32_t>(cmd - 0xd0));
                continue;
            }
            if (cmd == 0xf0) {
                const uint32_t n = arg();
                period           = n != 0 ? n - 1u : 0u;
                continue;
            }
            cmd = early_code(cmd);
            if (cmd == 0) continue;
        }
        if (cmd <= 0x55) {
            // Нота с продолжением сэмпла (F1, F3, F7) канал после паузы не
            // включает: у проигрывателя включение - вместе с началом сэмпла.
            cell.note = static_cast<int32_t>(cmd);
            if (cell.find(Cmd::ContSample) == nullptr) cell.enabled = 1;
            if (env) {
                const int32_t tone = static_cast<int32_t>(arg());
                if (Cell::Command* e = cell.find(Cmd::Envelope)) {
                    e->p2 = tone;
                } else {
                    cell.add(Cmd::Envelope, kNoEnvType, tone);
                }
            }
            break;
        }
        if (cmd <= 0x5d) break;
        if (cmd == 0x5e) {
            cell.put(Cmd::BreakSample);
            break;
        }
        if (cmd == 0x5f) {
            cell.enabled = 0;
            break;
        }
        if (cmd <= 0x9f) {
            period = cmd - 0x60;
        } else if (cmd <= 0xbf) {
            cell.sample = static_cast<int8_t>(cmd - 0xa0);
        } else if (cmd <= 0xdf) {
            cell.orn = static_cast<int8_t>(cmd - 0xc0);
        } else if (cmd <= 0xef) {
            cell.volume = static_cast<int8_t>(cmd == 0xe0 ? 15u : cmd - 0xe0);
            env         = cmd == 0xe0;
            cell.put(env ? Cmd::EnvelopeOn : Cmd::EnvelopeOff);
        } else if (cmd == 0xf0) {
            const int32_t v = static_cast<int32_t>(arg());
            if (Cell::Command* c = cell.find(Cmd::Noise)) {
                c->p1 = v;
            } else {
                cell.add(Cmd::Noise, v);
            }
        } else if (cmd <= 0xf3) {
            if ((cmd & 1u) != 0) cell.put(Cmd::ContSample);
            if ((cmd & 2u) != 0) cell.put(Cmd::ContOrnament);
        } else if (cmd == 0xf4) {
            cell.tempo = static_cast<int16_t>(arg());
        } else if (cmd <= 0xf6) {
            cell.put(Cmd::Gliss, 0, (cmd == 0xf5 ? -16 : 16) * static_cast<int32_t>(arg()));
        } else if (cmd == 0xf7 || cmd == 0xf9) {
            const int32_t steps = static_cast<int8_t>(arg());
            if (at < size_ && data_[at] <= 0x55) {
                cell.add(Cmd::SlideNote, cmd == 0xf7 ? 1 : 0, steps);
            } else {
                cell.add(Cmd::Slide, 0, steps);
            }
            if (cmd == 0xf7) cell.put(Cmd::ContSample);
        } else if (is_envelope_type(cmd)) {
            if (Cell::Command* e = cell.find(Cmd::Envelope)) {
                e->p1 = static_cast<int32_t>(cmd & 0x0fu);
            } else {
                cell.add(Cmd::Envelope, static_cast<int32_t>(cmd & 0x0fu), kNoEnvTone);
            }
        } else if (cmd == 0xfb) {
            const uint32_t step = arg();
            cell.put(Cmd::AmpSlide, static_cast<int32_t>(step & 0x1fu), (step & 0x20u) != 0 ? -1 : 1);
        }
    }
    return at;
}

// Проход по паттерну: конец - канал A ждёт ячейку и видит 0xFF, либо ждущий
// канал за концом данных; длина не меньше 1. -1 - аргумент за концом данных,
// иначе номер строки на выходе.
int32_t Asc::scan(uint32_t pattern, Rows& rows, ScanUse* use) {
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
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0xff))) has = false;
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
            if (use != nullptr && cell.sample >= 0) use->samples |= 1u << cell.sample;
            if (use != nullptr && cell.orn >= 0) use->orns |= 1u << cell.orn;
        }
    }
    rows.size = ended ? (line > 1 ? line : 1u) : last + 1u;
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        if (start[c] < size_ && stop > end_) end_ = stop;
    }
    return broken ? -1 : static_cast<int32_t>(line);
}

// Проигрыватель с адреса InitAddr - 83: JP INIT в байте 11, подпись с 20,
// размер - DataAddr (+113) минус начало.
bool Asc::early_player(const uint8_t* file, uint32_t at) {
    static constexpr char kSign[] = "ASM COMPILATION OF";
    for (const uint32_t size : {1144u, 1189u}) {
        if (at < size) continue;
        const uint8_t* p = file + at - size;
        if (p[11] == 0xc3 && std::memcmp(p + 20, kSign, sizeof(kSign) - 1) == 0 && le16(p + 113) - (le16(p + 12) - 83u) == size) return true;
    }
    return false;
}

bool Asc::open(const uint8_t* data, uint32_t size, bool early) {
    early_ = early;
    ServiceRanges ranges;
    const int32_t v = sniff(data, size);
    if (v < 0) return false;
    const Layout& l = kLayout[v];
    data_           = data;
    size_           = size < l.max_size ? size : l.max_size;
    version_        = static_cast<uint32_t>(v);
    pat_off_        = le16(data + l.pat_off);
    header_         = l.len_off + 1u + data[l.len_off];
    if (!service(ranges, 0, header_) || header_ + kId > size_) return false;
    end_ = header_ + kId;
    if (std::memcmp(data + header_, kIdText, sizeof(kIdText) - 1) == 0 && !service(ranges, header_, kId)) return false;
    uint32_t used = 0;
    for (uint32_t i = 0; i < data[l.len_off]; ++i) {
        used |= 1u << data[l.len_off + 1 + i];
    }
    ScanUse use{1u << 0, 1u << 0};
    bool any = false;
    for (uint32_t p = 0; p < 32; ++p) {
        if ((used & (1u << p)) == 0) continue;
        if (!service(ranges, pat_off_ + 6u * p, 6)) return false;
        const int32_t lines = scan(p, rows_, &use);
        if (lines < 0) return false;
        any = any || lines >= 1;
    }
    if (!any) return false;
    // Таблицы сэмплов и орнаментов: смещения используемых номеров растут на
    // кратное длине строки.
    const uint32_t smp = le16(data + l.pat_off + 2), orn = le16(data + l.pat_off + 4);
    for (uint32_t k = 0; k < 2; ++k) {
        const uint32_t base = k == 0 ? smp : orn, line = k == 0 ? 3u : 2u, mask = k == 0 ? use.samples : use.orns;
        if (!service(ranges, base, kList)) return false;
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
            if (o.lines != nullptr) extend_end(end_, stop);
        }
    }
    if (end_ < l.min_size) return false;
    tempo_ = data[0];
    enter(0);
    return true;
}

void Asc::enter(uint32_t pos) {
    pos_ = pos;
    scan(data_[kLayout[version_].len_off + 1 + pos], rows_, nullptr);
    line_ = row_ = tick_ = 0;
    if (rows_.count != 0 && rows_.line[0] == 0 && rows_.tempo[0] != 0) tempo_ = rows_.tempo[0];
    const uint32_t loop = version_ != 0 ? data_[1] : 0u;
    if (pos == loop && loop_tempo_ == 0) loop_tempo_ = tempo_;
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
    // Любая прочитанная ячейка, и без данных (только период или 0x56..0x5D),
    // останавливает скольжения тона и громкости; сдвиг остаётся.
    c.vol_count   = 0;
    c.slide.steps = 0;
    if (cell.empty()) return;
    if (cell.enabled >= 0) c.enabled = cell.enabled != 0;
    bool cont_smp = false, cont_orn = false;
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Cmd::Envelope:
                if (k.p1 != kNoEnvType) {
                    regs_.r[kAyRegEnvShape] = static_cast<uint8_t>(k.p1);
                    regs_.env               = true;
                }
                if (k.p2 != kNoEnvTone) {
                    env_tone_ = static_cast<uint32_t>(k.p2);
                    regs_.set_env_period(env_tone_);
                }
                break;
            case Cmd::EnvelopeOn:
                c.envelope = true;
                break;
            case Cmd::EnvelopeOff:
                c.envelope = false;
                break;
            case Cmd::Noise:
                c.base_noise = k.p1;
                break;
            case Cmd::ContSample:
                cont_smp = true;
                break;
            case Cmd::ContOrnament:
                cont_orn = true;
                break;
            case Cmd::Gliss:
                c.slide.glissade = k.p2;
                c.slide.steps    = -1;
                break;
            case Cmd::Slide:
                c.slide.set(k.p2, c.slide.sliding / kSlideScale * kSlideScale);
                break;
            case Cmd::SlideNote: {
                const int32_t cur = c.slide.sliding / kSlideScale * kSlideScale;
                const int32_t range =
                    cell.note >= 0 ? -kSlideScale * (note_period(kAsm, cell.note) - note_period(kAsm, static_cast<int32_t>(c.note))) + (k.p1 != 0 ? cur : 0)
                                   : cur;
                c.slide.set(k.p2, range);
                break;
            }
            case Cmd::AmpSlide:
                c.vol_count = c.vol_delay = static_cast<uint32_t>(k.p1);
                c.vol_step                = k.p2;
                break;
            case Cmd::BreakSample:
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
            c.vol_addon = c.tone_offset = 0;
            c.brk                       = false;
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
    regs_.env            = false;
    regs_.r[kAyRegMixer] = 0;
    if (tick_ == 0) {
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
    if (++tick_ < tempo_) return;
    tick_ = 0;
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
    const uint32_t saved = loop_tempo_, loop = version_ != 0 ? data_[1] : 0u;
    enter(loop < len ? loop : 0u);
    if (saved != 0) tempo_ = saved;
}

// Кадр канала.
void Asc::synth(Chan& c, uint32_t index) {
    uint8_t* regs = regs_.r;
    if (!c.enabled) {
        regs[kAyRegVolumeA + index] = 0;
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
    c.tone_offset         += static_cast<int8_t>(s1);
    c.note_addon           = static_cast<int8_t>(c.note_addon + (o != nullptr ? static_cast<int8_t>(o[1]) : 0));
    const int8_t ht        = static_cast<int8_t>(static_cast<int8_t>(c.note) + c.note_addon);
    const int32_t half     = clamp(ht, 0, 0x55);
    const int32_t sliding  = c.slide.sliding;
    const uint32_t tone    = static_cast<uint32_t>(note_period(kAsm, half) + c.tone_offset + sliding / kSlideScale) & 0xfffu;
    regs_.set_tone(index, tone);
    regs[kAyRegVolumeA + index] =
        static_cast<uint8_t>((c.volume + 1u) * static_cast<uint32_t>(clamp(c.vol_addon + static_cast<int32_t>(s2 >> 4), 0, 15)) / 16u);
    if (c.envelope && env_enable) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;
    c.noise += o != nullptr ? sign5(o[0]) : 0;
    if ((s2 & 1u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);
    if (noise_mask && env_enable) {
        // Прибавка меняет только R11 по модулю 256, R12 не трогается (родные
        // проигрыватели, Ay_Emul): иначе выход за 0..255 давал R12 = 1 или 0xFF.
        env_tone_ = (env_tone_ + static_cast<uint32_t>(sign5(s0))) & 0xffu;
        regs_.set_env_period(env_tone_);
    } else {
        c.noise += sign5(s0);
    }
    if (!noise_mask) {
        regs[kAyRegNoise] = static_cast<uint8_t>(static_cast<uint32_t>(c.noise + sliding / kNoiseSlideScale) & 0x1fu);
    } else {
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    }
    c.slide.update();
    if (c.pos_smp++ >= smp.limit) {
        if (!c.brk && smp.looped) {
            c.pos_smp = smp.loop;
        } else if (c.pos_smp >= smp.size) {
            c.enabled = false;
        }
    }
    if (c.pos_orn++ >= orn.limit) c.pos_orn = orn.looped ? orn.loop : orn.size;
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
