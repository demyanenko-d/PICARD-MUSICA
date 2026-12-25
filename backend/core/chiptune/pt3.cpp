// SPDX-License-Identifier: MIT
#include "core/chiptune/pt3.h"

#include <cctype>
#include <cstring>
#include <iterator>
#include <type_traits>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader     = 201; // байт до списка позиций
constexpr uint32_t kSingleMode = 0x20;
constexpr uint32_t kMinSize    = 200;
// Поля заголовка: таблица частот, темп, позиция петли, начала таблиц
// паттернов, сэмплов (32 слова) и орнаментов (16 слов).
constexpr uint32_t kFreqTableAt = 99;
constexpr uint32_t kTempoAt     = 100;
constexpr uint32_t kLoopAt      = 102;
constexpr uint32_t kPatternsAt  = 103;
constexpr uint32_t kSamplesAt   = 105;
constexpr uint32_t kOrnsAt      = 169;

using util::le16;

// Виды команд ячейки.
enum class Cmd : uint8_t { Gliss, GlissNote, SampleOffset, OrnamentOffset, Vibrate, SlideEnv, EnvelopeOff, Envelope, NoiseBase };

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
    const uint8_t o = static_cast<uint8_t>((a & 0x3eu) >> 1);
    l.env_mask      = (a & 1u) != 0;
    l.noe           = static_cast<int8_t>((o & 0x10u) != 0 ? (o | 0xf0u) : o);
    l.vol_slide     = (a & 0x80u) != 0 ? ((a & 0x40u) != 0 ? 1 : -1) : 0;
    l.level         = b & 0x0fu;
    l.tone_mask     = (b & 0x10u) != 0;
    l.keep_noe      = (b & 0x20u) != 0;
    l.keep_tone     = (b & 0x40u) != 0;
    l.noise_mask    = (b & 0x80u) != 0;
    l.tone          = static_cast<int16_t>(le16(p + 2));
    return l;
}

} // namespace

// Ячейка канала: нота или пауза, номера, команды в порядке исполнения и
// скорость строки (-1 - кода 9 нет).
struct Pt3::Cell {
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
    Command cmd[9];
    static_assert(std::extent_v<decltype(cmd)> >= static_cast<uint32_t>(Cmd::NoiseBase) + 1u, "a cell holds one command of each kind");

    void drop(Cmd type) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        count = w;
    }
    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(Cmd type, int32_t p1 = 0, int32_t p2 = 0) {
        drop(type);
        cmd[count++] = {type, p1, p2};
    }
    bool has(Cmd type) const {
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

bool Pt3::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize + 3u || data[kTempoAt] == 0 || data[kPatternsAt + 1] > 1) return false;
    for (uint32_t i = 0; i < 32; ++i) {
        if (data[kSamplesAt + 1 + 2 * i] > 0xbf) return false;
    }
    for (uint32_t i = 0; i < 16; ++i) {
        if (data[kOrnsAt + 1 + 2 * i] > 0xd9) return false;
    }
    // Позиции кратны 3 и кончаются 0xFF, их от 1 до 255.
    const uint32_t lim = size < kHeader + 256u ? size : kHeader + 256u;
    uint32_t n         = 0;
    while (kHeader + n < lim && data[kHeader + n] != 0xff) {
        if (data[kHeader + n] % 3u != 0) return false;
        ++n;
    }
    if (kHeader + n >= lim || n == 0) return false;
    const uint32_t header = kHeader + n + 1u;
    return le16(data + kPatternsAt) == header && header <= size;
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
    // Огибающая формы type, период - два байта за кодом.
    auto envelope = [&](uint32_t type) {
        const uint32_t tone  = static_cast<uint32_t>(byte(at) << 8 | byte(at + 1));
        at                  += 2;
        cell.drop(Cmd::EnvelopeOff);
        cell.put(Cmd::Envelope, static_cast<int32_t>(type), static_cast<int32_t>(tone));
    };
    // Сэмпл байтом за кодом: нечётный или от 64 - сэмпл 0.
    auto sample = [&]() {
        const uint32_t s = byte(at++);
        cell.sample      = static_cast<int8_t>(s < 64 && (s & 1u) == 0 ? s / 2u : 0u);
    };
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd < 0x10) {
            if (ncodes < std::size(codes)) codes[ncodes++] = static_cast<uint8_t>(cmd);
        } else if (cmd == 0x10) {
            cell.put(Cmd::EnvelopeOff);
            sample();
        } else if (cmd < 0x20) {
            envelope(cmd - 0x10);
            sample();
        } else if (cmd < 0x40) {
            cell.put(Cmd::NoiseBase, static_cast<int32_t>(cmd - 0x20));
        } else if (cmd < 0x50) {
            cell.orn = static_cast<int8_t>(cmd - 0x40);
        } else if (cmd < 0xb0) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd - 0x50);
            break;
        } else if (cmd == 0xb0) {
            cell.put(Cmd::EnvelopeOff);
        } else if (cmd == 0xb1) {
            period = static_cast<uint8_t>(byte(at++) - 1u);
        } else if (cmd < 0xc0) {
            envelope(cmd - 0xb1);
        } else if (cmd == 0xc0) {
            cell.enabled = 0;
            break;
        } else if (cmd < 0xd0) {
            cell.volume = static_cast<int8_t>(cmd - 0xc0);
        } else if (cmd == 0xd0) {
            break;
        } else if (cmd < 0xf0) {
            cell.sample = static_cast<int8_t>(cmd - 0xd0);
        } else {
            cell.put(Cmd::EnvelopeOff);
            cell.orn = static_cast<int8_t>(cmd - 0xf0);
            sample();
        }
    }
    // Аргументы эффектов - за ячейкой, начиная с последнего кода.
    for (uint32_t i = ncodes; i-- > 0;) {
        switch (codes[i]) {
            case 1: {
                const uint32_t p  = byte(at);
                const int32_t s   = static_cast<int16_t>(byte(at + 1) | byte(at + 2) << 8);
                at               += 3;
                cell.put(Cmd::Gliss, static_cast<int32_t>(p), s);
                break;
            }
            case 2: { // предел портаменто отбрасывается, как в ZXTune
                const uint32_t p  = byte(at);
                const int32_t s   = static_cast<int16_t>(byte(at + 3) | byte(at + 4) << 8);
                at               += 5;
                cell.put(Cmd::GlissNote, static_cast<int32_t>(p), s);
                break;
            }
            case 3:
                cell.put(Cmd::SampleOffset, byte(at++));
                break;
            case 4:
                cell.put(Cmd::OrnamentOffset, byte(at++));
                break;
            case 5:
                cell.put(Cmd::Vibrate, byte(at), byte(at + 1));
                at += 2;
                break;
            case 8: {
                const uint32_t p  = byte(at);
                const int32_t s   = static_cast<int16_t>(byte(at + 1) | byte(at + 2) << 8);
                at               += 3;
                cell.put(Cmd::SlideEnv, static_cast<int32_t>(p), s);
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
int32_t Pt3::scan(uint32_t pattern, Rows& rows, ScanUse* use) const {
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
            if (use != nullptr && cell.sample >= 0) use->samples |= 1u << cell.sample;
            if (use != nullptr && cell.orn >= 0) use->orns |= 1u << cell.orn;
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
    version_  = std::isdigit(data[kVersionAt]) != 0 ? data[kVersionAt] - '0' : 6u; // нет цифры - версия 6, как у ZXTune
    tempo0_   = data[kTempoAt];
    loop_pos_ = data[kLoopAt];
    pat_off_  = le16(data + kPatternsAt);
    while (data[kHeader + positions_] != 0xff) {
        ++positions_;
    }

    const bool old = version_ <= 3;
    switch (data[kFreqTableAt]) {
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
        used[p >> 5] |= 1u << (p & 0x1fu);
        max_pat       = p > max_pat ? p : max_pat;
    }
    // TurboSound по полю Mode: второй чип на паттерне Mode - 1 - p.
    const uint32_t mode = data[98];
    if (mode != kSingleMode && mode > max_pat && mode < 2u * max_pat) {
        ts_base_          = mode;
        const uint32_t m0 = max_pat;
        for (uint32_t p = 0; p <= m0; ++p) {
            if ((used[p >> 5] & (1u << (p & 0x1fu))) == 0) continue;
            const uint32_t q = mode - 1u - p;
            if (q >= kMaxPatterns) return false;
            used[q >> 5] |= 1u << (q & 0x1fu);
            max_pat       = q > max_pat ? q : max_pat;
        }
    }
    min_cell_ = pat_off_ + max_pat * 6u;

    ScanUse use{1u << 1, 1u << 0};
    bool any_lines = false;
    for (uint32_t p = 0; p < kMaxPatterns; ++p) {
        if ((used[p >> 5] & (1u << (p & 0x1fu))) == 0) continue;
        const int32_t lines = scan(p, rows_[0], &use);
        if (lines < 0) return false;
        any_lines = any_lines || lines >= 1;
    }
    if (!any_lines) return false;

    // Сэмплы и орнаменты, на которые ссылаются паттерны; хоть один сэмпл
    // обязан разобраться.
    bool any_sample = false;
    for (uint32_t i = 0; i < 32; ++i) {
        if ((use.samples & (1u << i)) == 0) continue;
        samples_[i] = object(le16(data + kSamplesAt + 2 * i), 4);
        any_sample  = any_sample || samples_[i].lines != nullptr;
    }
    if (!any_sample) return false;
    for (uint32_t i = 0; i < 16; ++i) {
        if ((use.orns & (1u << i)) != 0) orns_[i] = object(le16(data + kOrnsAt + 2 * i), 1);
    }

    tempo_ = tempo0_;
    enter(0);
    return true;
}

// Новая позиция с первой строки; скорость строки 0 действует сразу.
void Pt3::enter(uint32_t pos) {
    pos_             = pos;
    const uint32_t p = data_[kHeader + pos] / 3u;
    scan(p, rows_[0], nullptr);
    if (ts_base_ != 0) scan(ts_base_ - 1u - p, rows_[1], nullptr);
    line_ = 0;
    tick_ = 0;
    load_tempo();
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
        if (tick_ == 0) new_line(chips_[i], rows_[i]);
        synth(chips_[i]);
        out[i] = chips_[i].regs;
    }
    if (++tick_ < tempo_) return;
    ++line_;
    tick_ = 0;
    load_tempo();
    if (line_ < rows_[0].size && (ts_base_ == 0 || line_ < rows_[1].size)) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    // Петля. Повтор с позиции 0 - это перезапуск трека: каналы, регистры и
    // скорость как при старте, иначе состояние конца трека (включённая
    // огибающая, сэмплы) звучит во втором круге. Повтор с середины - как в
    // плеерах на Z80 (ProTracker 3.67, VTII): только переход, каналы и
    // текущая скорость остаются.
    ++loops_;
    const uint32_t loop = loop_pos_ < positions_ ? loop_pos_ : 0u;
    if (loop == 0) {
        for (Chip& c : chips_) {
            c = Chip{};
        }
        tempo_ = tempo0_;
    }
    enter(loop);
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
    const int32_t prev_note  = c.note;
    if (cell.enabled >= 0) {
        c.pos_sample    = 0;
        c.pos_orn       = 0;
        c.vol_slide     = 0;
        c.env_sliding   = 0;
        c.noise_sliding = 0;
        c.tone.counter  = 0;
        c.tone.value    = 0;
        c.tone_acc      = 0;
        c.vib_counter   = 0;
        c.enabled       = cell.enabled != 0;
    }
    if (cell.note >= 0) c.note = cell.note;
    if (cell.sample >= 0) c.sample = static_cast<uint32_t>(cell.sample);
    if (cell.orn >= 0) {
        c.orn     = static_cast<uint32_t>(cell.orn);
        c.pos_orn = 0;
    }
    if (cell.volume >= 0) c.volume = static_cast<uint32_t>(cell.volume);
    for (uint32_t i = 0; i < cell.count; ++i) {
        const Cell::Command& k = cell.cmd[i];
        switch (k.type) {
            case Cmd::Gliss:
                c.tone.period = c.tone.counter = static_cast<uint32_t>(k.p1);
                c.tone.delta                   = k.p2;
                c.target                       = -1;
                c.vib_counter                  = 0;
                if (c.tone.counter == 0 && version_ >= 7) ++c.tone.counter;
                break;
            case Cmd::GlissNote:
                c.vib_counter = 0;
                c.tone.period = c.tone.counter = static_cast<uint32_t>(k.p1);
                c.tone.delta                   = k.p2 < 0 ? -k.p2 : k.p2;
                // Как у Z80: цель - нота после разбора ячейки (без ноты - звучащая,
                // и идущее портаменто идёт обратно), звучит нота до разбора.
                c.target      = c.note;
                c.note        = prev_note;
                c.slide_delta = note_period(*table_, c.target) - note_period(*table_, prev_note);
                if (version_ >= 6) c.tone.value = prev_slide;
                if (c.slide_delta - c.tone.value < 0) c.tone.delta = -c.tone.delta;
                break;
            case Cmd::SampleOffset:
                c.pos_sample = static_cast<uint32_t>(k.p1);
                break;
            case Cmd::OrnamentOffset:
                c.pos_orn = static_cast<uint32_t>(k.p1);
                break;
            case Cmd::Vibrate:
                c.vib_counter = c.vib_on = static_cast<uint32_t>(k.p1);
                c.vib_off                = static_cast<uint32_t>(k.p2);
                c.tone.value             = 0;
                c.tone.counter           = 0;
                break;
            case Cmd::SlideEnv:
                chip.env_slider.period = chip.env_slider.counter = static_cast<uint32_t>(k.p1);
                chip.env_slider.delta                            = k.p2;
                break;
            case Cmd::Envelope:
                chip.regs.r[kAyRegEnvShape] = static_cast<uint8_t>(k.p1);
                chip.regs.env               = true;
                chip.env_base               = static_cast<uint16_t>(k.p2);
                c.envelope                  = true;
                chip.env_slider.counter     = 0;
                chip.env_slider.value       = 0;
                c.pos_orn                   = 0;
                break;
            case Cmd::EnvelopeOff:
                c.envelope = false;
                c.pos_orn  = 0;
                break;
            case Cmd::NoiseBase:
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
    int32_t env_addon        = 0;
    chip.regs.r[kAyRegMixer] = 0;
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
    chip.regs.r[kAyRegNoise] = static_cast<uint8_t>((chip.noise_base + chip.noise_addon) & 0x1fu);
    const uint32_t env       = static_cast<uint32_t>(env_addon + chip.env_slider.value) + chip.env_base;
    chip.regs.set_env_period(env);
    chip.env_slider.update();
}

void Pt3::synth_channel(Chip& chip, uint32_t index, int32_t& env_addon) {
    Chan& c       = chip.ch[index];
    uint8_t* regs = chip.regs.r;
    if (!c.enabled) {
        regs[kAyRegVolumeA + index] = 0;
        return;
    }
    const Object& smp = samples_[c.sample];
    const Object& orn = orns_[c.orn];
    SampleLine line;
    if (c.pos_sample < smp.size && c.pos_sample < smp.parsed) line = sample_line(smp.lines + 4u * (c.pos_sample % 64u));
    const int32_t orn_shift = c.pos_orn < orn.size && c.pos_orn < orn.parsed ? static_cast<int8_t>(orn.lines[c.pos_orn & 0xffu]) : 0;

    const int32_t tone_addon = line.tone + c.tone_acc;
    if (line.keep_tone) c.tone_acc = tone_addon;
    const uint32_t tone = static_cast<uint32_t>(note_period(*table_, c.note + orn_shift) + c.tone.value + tone_addon) & 0xfffu;
    chip.regs.set_tone(index, tone);
    if (line.tone_mask) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << index);

    c.vol_slide                 = clamp(c.vol_slide + line.vol_slide, -15, 15);
    const uint32_t level        = static_cast<uint32_t>(clamp(c.vol_slide + static_cast<int32_t>(line.level), 0, 15));
    regs[kAyRegVolumeA + index] = version_ <= 4 ? pt3_volume34(c.volume, level) : pt3_volume35(c.volume, level);
    if (c.envelope && !line.env_mask) regs[kAyRegVolumeA + index] |= kAyVolumeEnvelope;

    if (line.noise_mask) {
        // Байты, как у плеера Z80 (CrEnSl, AddToEn): долгая нота с накоплением
        // даёт пилу периода огибающей, а не уход через 0.
        const int32_t a = static_cast<int8_t>(line.noe + c.env_sliding);
        if (line.keep_noe) c.env_sliding = a;
        env_addon          = static_cast<int8_t>(env_addon + a);
        regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << index);
    } else {
        chip.noise_addon = static_cast<uint32_t>(line.noe + c.noise_sliding);
        if (line.keep_noe) c.noise_sliding = static_cast<int32_t>(chip.noise_addon);
    }

    if (c.tone.update() && c.target >= 0) {
        if ((c.tone.delta < 0 && c.tone.value <= c.slide_delta) || (c.tone.delta >= 0 && c.tone.value >= c.slide_delta)) {
            c.note         = c.target;
            c.target       = -1;
            c.tone.value   = 0;
            c.tone.counter = 0;
        }
    }
    if (++c.pos_sample >= smp.size) c.pos_sample = smp.loop;
    if (++c.pos_orn >= orn.size) c.pos_orn = orn.loop;
}

// Поля заголовка: при " by " между ними - название и автор по 32 байта, иначе
// название - все 68 байт.
void Pt3::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (data_ == nullptr) return;
    // Поле 62..65 со словом "by": есть - название 30..61, автор 66..97; нет -
    // название 30..97, автора нет.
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
    uint32_t from     = 0;
    const uint32_t by = trimmed(data_ + 62, 4, from);
    const bool has_by = by == 2 && (data_[62 + from] | 0x20) == 'b' && (data_[63 + from] | 0x20) == 'y';
    if (author && !has_by) return;
    ascii_field(data_ + (author ? 66 : 30), author || has_by ? 32u : 68u, out, cap);
}

} // namespace soundsinth::chiptune
