// SPDX-License-Identifier: MIT
#include "core/chiptune/pt3.h"

#include <cctype>
#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader     = 201; // байт до списка позиций
constexpr uint32_t kSingleMode = 0x20;
constexpr uint32_t kMinSize    = 200;

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

int32_t clamp(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

// Виды команд ячейки.
enum Cmd : uint8_t { Gliss, GlissNote, SampleOffset, OrnamentOffset, Vibrate, SlideEnv, EnvelopeOff, Envelope, NoiseBase };

// Строка сэмпла; по умолчанию - тишина с выключенными тоном, шумом и
// огибающей.
struct SampleLine {
    uint32_t level    = 0;
    int32_t vol_slide = 0;
    bool tone_mask    = true;
    int32_t tone      = 0;
    bool keep_tone    = false;
    bool noise_mask   = true;
    bool env_mask     = true;
    int32_t noe       = 0; // смещение шума или огибающей
    bool keep_noe     = false;
};

SampleLine sample_line(const uint8_t* p) {
    SampleLine l;
    const uint8_t a = p[0], b = p[1];
    const uint8_t o = static_cast<uint8_t>((a & 62u) >> 1);
    l.env_mask      = (a & 1u) != 0;
    l.noe           = static_cast<int8_t>((o & 16u) != 0 ? (o | 0xF0u) : o);
    l.vol_slide     = (a & 128u) != 0 ? ((a & 64u) != 0 ? 1 : -1) : 0;
    l.level         = b & 15u;
    l.tone_mask     = (b & 16u) != 0;
    l.keep_noe      = (b & 32u) != 0;
    l.keep_tone     = (b & 64u) != 0;
    l.noise_mask    = (b & 128u) != 0;
    l.tone          = static_cast<int16_t>(le16(p + 2));
    return l;
}

} // namespace

// Ячейка канала: нота или пауза, номера, команды в порядке исполнения и
// скорость строки (-1 - кода 9 нет).
struct Pt3::Cell {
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
    Command cmd[9];

    void drop(uint8_t type) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        count = w;
    }
    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        drop(type);
        cmd[count++] = {type, p1, p2};
    }
    bool has(uint8_t type) const {
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type == type) return true;
        }
        return false;
    }
};

bool Pt3::Slider::update() {
    if (counter == 0) return false;
    --counter;
    if (counter != 0) return false;
    value   += delta;
    counter  = period;
    return true;
}

bool Pt3::sniff(const uint8_t* d, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize + 3u || d[100] == 0 || d[104] > 1) return false;
    for (uint32_t i = 0; i < 32; ++i) {
        if (d[106 + 2 * i] > 0xBF) return false;
    }
    for (uint32_t i = 0; i < 16; ++i) {
        if (d[170 + 2 * i] > 0xD9) return false;
    }
    // Позиции кратны 3 и кончаются 0xFF, их от 1 до 255.
    const uint32_t lim = size < kHeader + 256u ? size : kHeader + 256u;
    uint32_t n         = 0;
    while (kHeader + n < lim && d[kHeader + n] != 0xFF) {
        if (d[kHeader + n] % 3u != 0) return false;
        ++n;
    }
    if (kHeader + n >= lim || n == 0) return false;
    const uint32_t header = kHeader + n + 1u;
    return le16(d + 103) == header && header <= size;
}

Pt3::Object Pt3::object(uint32_t offset, uint32_t line_bytes) const {
    Object o;
    // Смещение 0 и объект без двух байт заголовка - пустые.
    if (offset == 0 || offset + 2u > size_) return o;
    const uint8_t* p     = data_ + offset;
    o.lines              = p + 2;
    o.size               = p[1];
    o.loop               = p[0] < o.size ? p[0] : o.size;
    const uint32_t used  = o.size * line_bytes < 256u ? o.size * line_bytes : 256u;
    const uint32_t avail = size_ - offset - 2u;
    // Обрезанный концом файла: уместившиеся строки, длина заявленная.
    o.parsed = used <= avail ? o.size : avail / line_bytes;
    return o;
}

// Ячейка с байта at. Возвращает начало следующей ячейки канала.
uint32_t Pt3::decode(uint32_t at, Cell& cell, uint32_t& period) const {
    uint8_t codes[32];
    uint32_t ncodes = 0;
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd < 0x10) {
            if (ncodes < sizeof(codes)) codes[ncodes++] = static_cast<uint8_t>(cmd);
        } else if (cmd < 0x20 || (cmd >= 0xB2 && cmd <= 0xBF) || cmd >= 0xF0) {
            if (cmd >= 0x11 && cmd <= 0xBF) {
                const uint32_t type  = cmd - (cmd >= 0xB2 ? 0xB1u : 0x10u);
                const uint32_t tone  = static_cast<uint32_t>(byte(at) << 8 | byte(at + 1));
                at                  += 2;
                cell.drop(EnvelopeOff);
                cell.put(Envelope, static_cast<int32_t>(type), static_cast<int32_t>(tone));
            } else {
                cell.put(EnvelopeOff);
            }
            if (cmd >= 0xF0) cell.orn = static_cast<int8_t>(cmd - 0xF0);
            if (cmd < 0xB2 || cmd > 0xBF) {
                const uint32_t s = byte(at++);
                cell.sample      = static_cast<int8_t>(s < 64 && (s & 1u) == 0 ? s / 2u : 0u);
            }
        } else if (cmd < 0x40) {
            cell.put(NoiseBase, static_cast<int32_t>(cmd - 0x20));
        } else if (cmd < 0x50) {
            cell.orn = static_cast<int8_t>(cmd - 0x40);
        } else if (cmd < 0xB0) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd - 0x50);
            break;
        } else if (cmd == 0xB0) {
            cell.put(EnvelopeOff);
        } else if (cmd == 0xB1) {
            period = static_cast<uint8_t>(byte(at++) - 1u);
        } else if (cmd == 0xC0) {
            cell.enabled = 0;
            break;
        } else if (cmd < 0xD0) {
            cell.volume = static_cast<int8_t>(cmd - 0xC0);
        } else if (cmd == 0xD0) {
            break;
        } else if (cmd < 0xF0) {
            cell.sample = static_cast<int8_t>(cmd - 0xD0);
        }
    }
    // Аргументы эффектов - за ячейкой, начиная с последнего кода.
    for (uint32_t i = ncodes; i-- > 0;) {
        switch (codes[i]) {
            case 1: {
                const uint32_t p  = byte(at);
                const int32_t s   = static_cast<int16_t>(byte(at + 1) | byte(at + 2) << 8);
                at               += 3;
                cell.put(Gliss, static_cast<int32_t>(p), s);
                break;
            }
            case 2: { // предел портаменто отбрасывается, как в ZXTune
                const uint32_t p  = byte(at);
                const int32_t s   = static_cast<int16_t>(byte(at + 3) | byte(at + 4) << 8);
                at               += 5;
                cell.put(GlissNote, static_cast<int32_t>(p), s);
                break;
            }
            case 3:
                cell.put(SampleOffset, byte(at++));
                break;
            case 4:
                cell.put(OrnamentOffset, byte(at++));
                break;
            case 5:
                cell.put(Vibrate, byte(at), byte(at + 1));
                at += 2;
                break;
            case 8: {
                const uint32_t p  = byte(at);
                const int32_t s   = static_cast<int16_t>(byte(at + 1) | byte(at + 2) << 8);
                at               += 3;
                cell.put(SlideEnv, static_cast<int32_t>(p), s);
                break;
            }
            case 9:
                cell.tempo = byte(at++);
                break;
            default:
                break;
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой строки. После ячейки канал
// пропускает период строк (код 0xB1). Конец - канал A ждёт ячейку и видит
// 0x00, либо ждущий канал за концом данных. -1 - смещение канала вне данных,
// иначе строк в паттерне.
int32_t Pt3::scan(uint32_t pattern, Rows& rows, uint32_t* used_samples, uint32_t* used_orns) const {
    const uint32_t entry = pat_off_ + pattern * 6u;
    if (entry + 6u > size_) return -1;
    uint32_t at[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = le16(data_ + entry + 2u * c);
        if (at[c] < min_cell_ || at[c] >= size_) return -1;
    }
    std::memset(rows.cell, 0, sizeof(rows.cell));
    std::memset(rows.tempo, 0, sizeof(rows.tempo));
    uint32_t line = 0;
    for (; line < kMaxRows; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        if (skip != 0) {
            for (uint32_t c = 0; c < 3; ++c) {
                counter[c] -= skip;
            }
            line += skip;
            if (line >= kMaxRows) break;
        }
        bool has = true;
        for (uint32_t c = 0; c < 3 && has; ++c) {
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0))) has = false;
        }
        if (!has) break;
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            rows.cell[line][c] = static_cast<uint16_t>(at[c]);
            Cell cell;
            at[c] = decode(at[c], cell, period[c]);
            // Скорость - свойство строки: последняя по каналам ячейка с кодом 9.
            if (cell.tempo >= 0) rows.tempo[line] = static_cast<uint8_t>(cell.tempo);
            if (used_samples != nullptr && cell.sample >= 0) *used_samples |= 1u << cell.sample;
            if (used_orns != nullptr && cell.orn >= 0) *used_orns |= 1u << cell.orn;
            counter[c] = period[c];
        }
    }
    if (line > kMaxRows) line = kMaxRows;
    rows.size = line < 1u ? 1u : line;
    return static_cast<int32_t>(line);
}

bool Pt3::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    data_     = data;
    size_     = size < kMaxSize ? size : kMaxSize;
    version_  = std::isdigit(data[13]) != 0 ? data[13] - '0' : 6u; // нет цифры - версия 6, как у ZXTune
    tempo0_   = data[100];
    loop_pos_ = data[102];
    pat_off_  = le16(data + 103);
    while (data[kHeader + positions_] != 0xFF) {
        ++positions_;
    }

    const bool old = version_ <= 3;
    switch (data[99]) {
        case 1:
            table_ = &kProTracker3St;
            break;
        case 2:
            table_ = old ? &kProTracker33Asm : &kProTracker34Asm;
            break;
        case 3:
            table_ = old ? &kProTracker33Real : &kProTracker34Real;
            break;
        case 4:
            table_ = &kNaturalScaled;
            break;
        default:
            table_ = old ? &kProTracker33 : &kProTracker34;
            break;
    }

    // Паттерны позиций; номер больше 84 - отказ, как в ZXTune.
    uint32_t used[3] = {}; // битовая маска 0..95
    uint32_t max_pat = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        const uint32_t p = data[kHeader + i] / 3u;
        if (p >= kMaxPatterns) return false;
        used[p >> 5] |= 1u << (p & 31u);
        max_pat       = p > max_pat ? p : max_pat;
    }
    // TurboSound по полю Mode: второй чип на паттерне Mode - 1 - p.
    const uint32_t mode = data[98];
    if (mode != kSingleMode && mode > max_pat && mode < 2u * max_pat) {
        ts_base_          = mode;
        const uint32_t m0 = max_pat;
        for (uint32_t p = 0; p <= m0; ++p) {
            if ((used[p >> 5] & (1u << (p & 31u))) == 0) continue;
            const uint32_t q = mode - 1u - p;
            if (q >= kMaxPatterns) return false;
            used[q >> 5] |= 1u << (q & 31u);
            max_pat       = q > max_pat ? q : max_pat;
        }
    }
    min_cell_ = pat_off_ + max_pat * 6u;

    uint32_t used_samples = 1u << 1, used_orns = 1u << 0;
    bool any_lines = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used[p >> 5] & (1u << (p & 31u))) == 0) continue;
        const int32_t lines = scan(p, rows_[0], &used_samples, &used_orns);
        if (lines < 0) return false;
        any_lines = any_lines || lines >= 1;
    }
    if (!any_lines) return false;

    // Сэмплы и орнаменты, на которые ссылаются паттерны; хоть один сэмпл
    // обязан разобраться.
    bool any_sample = false;
    for (uint32_t i = 0; i < 32; ++i) {
        if ((used_samples & (1u << i)) == 0) continue;
        samples_[i] = object(le16(data + 105 + 2 * i), 4);
        any_sample  = any_sample || samples_[i].lines != nullptr;
    }
    if (!any_sample) return false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((used_orns & (1u << i)) != 0) orns_[i] = object(le16(data + 169 + 2 * i), 1);
    }

    tempo_ = tempo0_;
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость строки 0 действует сразу.
void Pt3::enter(uint32_t pos) {
    pos_             = pos;
    const uint32_t p = data_[kHeader + pos] / 3u;
    scan(p, rows_[0], nullptr, nullptr);
    if (ts_base_ != 0) scan(ts_base_ - 1u - p, rows_[1], nullptr, nullptr);
    line_  = 0;
    quirk_ = 0;
    load_tempo();
    if (pos == loop_pos_ && loop_temp_ == 0) loop_temp_ = tempo_;
}

// Скорость новой строки: у TurboSound - второго чипа, если там задана.
void Pt3::load_tempo() {
    uint32_t t = line_ < rows_[0].size ? rows_[0].tempo[line_] : 0u;
    if (ts_base_ != 0 && line_ < rows_[1].size && rows_[1].tempo[line_] != 0) t = rows_[1].tempo[line_];
    if (t != 0) tempo_ = t;
}

void Pt3::frame(ChipRegs out[2]) {
    const uint32_t n = chips();
    for (uint32_t i = 0; i < n; ++i) {
        chips_[i].regs.env = false;
        if (quirk_ == 0) new_line(chips_[i], rows_[i]);
        synth(chips_[i]);
        out[i] = chips_[i].regs;
    }
    if (++quirk_ < tempo_) return;
    ++line_;
    quirk_ = 0;
    load_tempo();
    if (line_ < rows_[0].size && (ts_base_ == 0 || line_ < rows_[1].size)) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    // Петля: скорость - та, что была на первом входе в позицию петли.
    ++loops_;
    const uint32_t saved = loop_temp_;
    enter(loop_pos_ < positions_ ? loop_pos_ : 0u);
    if (saved != 0) tempo_ = saved;
}

void Pt3::new_line(Chip& chip, const Rows& rows) {
    if (line_ == 0) chip.noise_base = 0;
    if (line_ >= rows.size) return;
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t at = rows.cell[line_][c];
        if (at == 0) continue;
        Cell cell;
        uint32_t period = 0;
        decode(at, cell, period);
        new_cell(chip, chip.ch[c], cell);
    }
}

// Ячейка на первом кадре строки.
void Pt3::new_cell(Chip& chip, Chan& c, const Cell& cell) {
    const int32_t prev_slide = c.tone.value;
    if (cell.enabled >= 0) {
        c.pos_sample = c.pos_orn = 0;
        c.vol_slide = c.env_sliding = c.noise_sliding = 0;
        c.tone.counter                                = 0;
        c.tone.value                                  = 0;
        c.tone_acc                                    = 0;
        c.vib_counter                                 = 0;
        c.enabled                                     = cell.enabled != 0;
    }
    if (cell.note >= 0) {
        // Нота ячейки - цель портаменто; звучащая остаётся источником.
        if (cell.has(GlissNote)) {
            if (c.target < 0) c.prev_note = c.note;
        } else {
            c.prev_note = cell.note;
        }
        c.note = cell.note;
    }
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.orn >= 0) {
        c.orn     = static_cast<uint32_t>(cell.orn);
        c.pos_orn = 0;
    }
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Gliss:
                c.tone.period = c.tone.counter = static_cast<uint32_t>(k.p1);
                c.tone.delta                   = k.p2;
                c.target                       = -1;
                c.vib_counter                  = 0;
                if (c.tone.counter == 0 && version_ >= 7) ++c.tone.counter;
                break;
            case GlissNote:
                c.vib_counter = 0;
                c.tone.period = c.tone.counter = static_cast<uint32_t>(k.p1);
                c.tone.delta                   = k.p2 < 0 ? -k.p2 : k.p2;
                c.target                       = c.note;
                c.slide_delta                  = note_period(*table_, c.target) - note_period(*table_, c.prev_note);
                if (version_ >= 6) c.tone.value = prev_slide;
                if (c.slide_delta - c.tone.value < 0) c.tone.delta = -c.tone.delta;
                break;
            case SampleOffset:
                c.pos_sample = static_cast<uint32_t>(k.p1);
                break;
            case OrnamentOffset:
                c.pos_orn = static_cast<uint32_t>(k.p1);
                break;
            case Vibrate:
                c.vib_counter = c.vib_on = static_cast<uint32_t>(k.p1);
                c.vib_off                = static_cast<uint32_t>(k.p2);
                c.tone.value             = 0;
                c.tone.counter           = 0;
                break;
            case SlideEnv:
                chip.env_slider.period = chip.env_slider.counter = static_cast<uint32_t>(k.p1);
                chip.env_slider.delta                            = k.p2;
                break;
            case Envelope:
                chip.regs.r[13]         = static_cast<uint8_t>(k.p1);
                chip.regs.env           = true;
                chip.env_base           = static_cast<uint16_t>(k.p2);
                c.envelope              = true;
                chip.env_slider.counter = 0;
                chip.env_slider.value   = 0;
                c.pos_orn               = 0;
                break;
            case EnvelopeOff:
                c.envelope = false;
                c.pos_orn  = 0;
                break;
            case NoiseBase:
                chip.noise_base = static_cast<uint32_t>(k.p1);
                break;
            default:
                break;
        }
    }
}

// Кадр чипа: R7 с нуля, громкости, шум и период огибающей - каждый кадр, тон -
// у включённых каналов.
void Pt3::synth(Chip& chip) {
    int32_t env_addon = 0;
    chip.regs.r[7]    = 0;
    for (uint32_t i = 0; i < 3; ++i) {
        synth_channel(chip, i, env_addon);
        Chan& c = chip.ch[i];
        if (c.vib_counter == 0) continue;
        --c.vib_counter;
        if (c.vib_counter == 0) {
            c.enabled     = !c.enabled;
            c.vib_counter = c.enabled ? c.vib_on : c.vib_off;
        }
    }
    chip.regs.r[6]     = static_cast<uint8_t>((chip.noise_base + chip.noise_addon) & 31u);
    const uint32_t env = static_cast<uint32_t>(env_addon + chip.env_slider.value) + chip.env_base;
    chip.regs.r[11]    = static_cast<uint8_t>(env & 0xFFu);
    chip.regs.r[12]    = static_cast<uint8_t>((env >> 8) & 0xFFu);
    chip.env_slider.update();
}

void Pt3::synth_channel(Chip& chip, uint32_t index, int32_t& env_addon) {
    Chan& c       = chip.ch[index];
    uint8_t* regs = chip.regs.r;
    if (!c.enabled) {
        regs[8 + index] = 0;
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    SampleLine line;
    if (c.pos_sample < smp.size && c.pos_sample < smp.parsed) line = sample_line(smp.lines + 4u * (c.pos_sample % 64u));
    const int32_t orn_shift = c.pos_orn < orn.size && c.pos_orn < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xFFu]) : 0;

    const int32_t tone_addon = line.tone + c.tone_acc;
    if (line.keep_tone) c.tone_acc = tone_addon;
    const uint32_t tone = static_cast<uint32_t>(note_period(*table_, c.prev_note + orn_shift) + c.tone.value + tone_addon) & 0xFFFu;
    regs[2 * index]     = static_cast<uint8_t>(tone & 0xFFu);
    regs[2 * index + 1] = static_cast<uint8_t>(tone >> 8);
    if (line.tone_mask) regs[7] |= static_cast<uint8_t>(1u << index);

    c.vol_slide          = clamp(c.vol_slide + line.vol_slide, -15, 15);
    const uint32_t level = static_cast<uint32_t>(clamp(c.vol_slide + static_cast<int32_t>(line.level), 0, 15));
    regs[8 + index]      = version_ <= 4 ? kPt3Volume34[c.volume * 16u + level] : pt3_volume35(c.volume, level);
    if (c.envelope && !line.env_mask) regs[8 + index] |= 0x10u;

    if (line.noise_mask) {
        const int32_t a = line.noe + c.env_sliding;
        if (line.keep_noe) c.env_sliding = a;
        env_addon += a;
        regs[7]   |= static_cast<uint8_t>(8u << index);
    } else {
        chip.noise_addon = static_cast<uint32_t>(line.noe + c.noise_sliding);
        if (line.keep_noe) c.noise_sliding = static_cast<int32_t>(chip.noise_addon);
    }

    if (c.tone.update() && c.target >= 0) {
        if ((c.tone.delta < 0 && c.tone.value <= c.slide_delta) || (c.tone.delta >= 0 && c.tone.value >= c.slide_delta)) {
            c.prev_note = c.note = c.target;
            c.target             = -1;
            c.tone.value         = 0;
            c.tone.counter       = 0;
        }
    }
    if (++c.pos_sample >= smp.size) c.pos_sample = smp.loop;
    if (++c.pos_orn >= orn.size) c.pos_orn = orn.loop;
}

// Поля заголовка: при " by " между ними - название и автор по 32 байта, иначе
// название - все 68 байт.
void Pt3::text(bool author, char* out, uint32_t cap) const {
    out[0] = '\0';
    if (data_ == nullptr || cap == 0) return;
    auto trimmed = [](const uint8_t* p, uint32_t n, uint32_t& from) {
        from = 0;
        while (from < n && (p[from] == ' ' || p[from] == 0)) {
            ++from;
        }
        while (n > from && (p[n - 1] == ' ' || p[n - 1] == 0)) {
            --n;
        }
        return n - from;
    };
    uint32_t from      = 0;
    const uint32_t by  = trimmed(data_ + 62, 4, from);
    const bool has_by  = by == 2 && (data_[62 + from] | 0x20) == 'b' && (data_[63 + from] | 0x20) == 'y';
    const uint8_t* src = data_ + (author ? 66 : 30);
    uint32_t n         = author ? 32u : has_by ? 32u : 68u;
    if (author && !has_by) return;
    n = trimmed(src, n, from);
    if (n > cap - 1u) n = cap - 1u;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t ch = src[from + i];
        out[i]           = static_cast<char>(ch < 0x20 ? '?' : ch);
    }
    out[n] = '\0';
}

} // namespace soundsinth::chiptune
