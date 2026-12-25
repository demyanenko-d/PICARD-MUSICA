// SPDX-License-Identifier: MIT
#include "core/chiptune/tfe.h"

#include <cstring>
#include <iterator>
#include <type_traits>

namespace soundsinth::chiptune {

namespace {

// Раскладка образа по версиям: заголовок, паттерн (6 блоков каналов по arrays
// массивов из 256 строк), смещения полей заголовка.
struct Layout {
    uint16_t header; // байт до паттернов
    uint16_t arrays; // массивов в блоке канала: ноты, громкости, инструменты, эффекты
    uint16_t signature;
    uint16_t speeds; // темпы и чередование
    uint16_t count;  // число позиций
    uint16_t dates;  // две даты
    uint16_t author; // автор, за ним название
    uint16_t positions;
    uint16_t instruments;
    uint16_t sizes; // длины паттернов
    constexpr uint32_t pattern() const { return 6u * arrays * 256u; }
    constexpr uint32_t image() const { return header + 256u * pattern(); }
};
constexpr Layout kV05 = {0x3dd0, 5, 0, 0x0000, 0x0002, 0x0004, 0x000a, 0x020a, 0x12fa, 0x3cd0};
constexpr Layout kV13 = {0x3dd9, 11, 8, 0x0008, 0x000b, 0x000d, 0x0013, 0x0213, 0x1303, 0x3cd9};
static_assert(kV05.image() == 1981904 && kV13.image() == 4341209, "TFM Music Maker image sizes");

// Запись инструмента: соединение и обратная связь, затем 4 оператора.
constexpr uint32_t kInsHead       = 2;
constexpr uint32_t kInsOp         = 10;
constexpr uint32_t kInstrument    = kInsHead + 4 * kInsOp;
constexpr uint8_t kV13Signature[] = {'T', 'F', 'M', 'f', 'm', 't', 'V', '2'};

bool in(uint8_t v, uint8_t lo, uint8_t hi) {
    return v >= lo && v <= hi;
}

// Распаковка RLE: первые signature байт - как есть, дальше
// байт или маркер 0x80 со счётчиком (по 7 бит, младшие первыми, последний с
// битом 7, до 4 байт): 0 - литерал 0x80, 1 - ошибка, n - ещё n - 1 копий
// прежнего байта.
// Вывод - в out(pos, value, n). Останавливается на stop байтах вывода;
// false - поток битый или (exact) повтор перескочил stop: образ обязан
// выйти ровно.
template <class Out>
bool unpack(const uint8_t* d, uint32_t size, uint32_t signature, uint32_t stop, bool exact, Out&& out) {
    uint32_t in_at = 0, pos = 0;
    int32_t last = -1;
    for (; pos < signature; ++pos, ++in_at) {
        if (in_at >= size) return false;
        out(pos, d[in_at], 1u);
    }
    while (pos < stop) {
        if (in_at >= size) return false;
        const uint8_t b = d[in_at++];
        if (b != 0x80) {
            out(pos++, b, 1u);
            last = b;
            continue;
        }
        uint32_t counter = 0;
        for (uint32_t shift = 0;; shift += 7) {
            if (shift > 21 || in_at >= size) return false;
            const uint8_t s  = d[in_at++];
            counter         |= static_cast<uint32_t>(s & 0x7fu) << shift;
            if ((s & 0x80u) != 0) break;
        }
        if (counter == 0) {
            out(pos++, 0x80, 1u);
            continue;
        }
        if (counter == 1 || last < 0 || (exact && counter - 1u > stop - pos)) return false;
        const uint32_t n = counter - 1u < stop - pos ? counter - 1u : stop - pos;
        out(pos, static_cast<uint8_t>(last), n);
        pos  += n;
        last  = -1;
    }
    return pos == stop;
}

const Layout& layout(bool v13) {
    return v13 ? kV13 : kV05;
}

bool is_v13(const uint8_t* d, uint32_t size) {
    return size >= 8 && std::memcmp(d, kV13Signature, 8) == 0;
}

// Виды команд ячейки.
enum CmdType : uint8_t {
    Arpeggio,
    ToneSlide,
    Portamento,
    Vibrato,
    Level,
    VolSlide,
    SpecMode,
    ToneOffset,
    Multiple,
    Mixing,
    Pane,
    NoteRetrig,
    NoteCut,
    NoteDelay,
    DropEffects,
    Feedback,
    TempoInterleave,
    TempoValues,
    LoopStart,
    LoopStop
};

constexpr int32_t kNoteMax   = 0xbff; // 95.97 полутона в 1/32
constexpr int32_t kVolumeMax = 0xf8;  // 31 в 1/8

// Регистр канала index (0..5): чип index / 3, адрес base + номер канала в чипе.
void put_reg(const TfmSink& sink, uint32_t index, uint32_t base, uint32_t v) {
    sink.put(index / 3u, static_cast<uint8_t>(base + index % 3u), static_cast<uint8_t>(v));
}

// Поле DT1 регистра 0x30: расстройка -3..3 - знак в бите 2.
uint32_t dt1_field(int8_t detune) {
    return static_cast<uint32_t>(detune >= 0 ? detune : 4 - detune);
}

} // namespace

struct Tfe::Cmd {
    uint8_t type;
    int32_t p1, p2;
};

// Ячейка канала (Cell): нота (0xFF - нет, 0xFE - key off, иначе нота + 12),
// громкость, инструмент и команды в порядке исполнения.
struct Tfe::Cell {
    uint32_t note       = 0xff;
    uint32_t volume     = 0;
    uint32_t instrument = 0;
    uint32_t count      = 0;
    Cmd cmd[16];
    static_assert(std::extent_v<decltype(cmd)> >= 4 * 2, "4 effects of up to 2 commands each");

    // Повтор вида заменяет прежнюю команду и встаёт в конец.
    void put(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        uint32_t w = 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (cmd[i].type != type) cmd[w++] = cmd[i];
        }
        cmd[w] = {type, p1, p2};
        count  = w + 1;
    }
    // Каждый раз новая.
    void add(uint8_t type, int32_t p1 = 0, int32_t p2 = 0) {
        if (count < std::size(cmd)) cmd[count++] = {type, p1, p2};
    }
    // Эффект в команды.
    void effect(uint32_t code, uint32_t p) {
        const uint32_t x = p >> 4, y = p & 0x0fu;
        switch (code) {
            case 0x0:
                put(Arpeggio, static_cast<int32_t>(x), static_cast<int32_t>(y));
                break;
            case 0x1:
                add(ToneSlide, 1, static_cast<int32_t>(p));
                break;
            case 0x2:
                add(ToneSlide, 2, -static_cast<int32_t>(p));
                break;
            case 0x3:
                add(Portamento, static_cast<int32_t>(p));
                break;
            case 0x4:
                add(Vibrato, static_cast<int32_t>(x), static_cast<int32_t>(y));
                break;
            case 0x5:
                add(Portamento, 0);
                add(VolSlide, static_cast<int32_t>(x), static_cast<int32_t>(y));
                break;
            case 0x6:
                add(Vibrato, 0, 0);
                add(VolSlide, static_cast<int32_t>(x), static_cast<int32_t>(y));
                break;
            case 0x8:
            case 0x9:
                add(Level, static_cast<int32_t>(code - 0x8), static_cast<int32_t>(p & 0x7fu));
                break;
            case 0xa:
                add(VolSlide, static_cast<int32_t>(x), static_cast<int32_t>(y));
                break;
            case 0xb:
                if (x != 0) {
                    add(ToneOffset, static_cast<int32_t>(x), static_cast<int32_t>(y));
                } else {
                    put(SpecMode, y != 0 ? 1 : 0);
                }
                break;
            case 0xc:
            case 0xd:
                add(Level, static_cast<int32_t>(code - 0xc + 2), static_cast<int32_t>(p & 0x7fu));
                break;
            case 0xe:
                ext(x, y);
                break;
            case 0xf:
                if (x != 0) {
                    put(TempoValues, static_cast<int32_t>(x), static_cast<int32_t>(y));
                } else {
                    put(TempoInterleave, static_cast<int32_t>(y));
                }
                break;
            default:
                break;
        }
    }
    void ext(uint32_t x, uint32_t y) {
        const auto v = static_cast<int32_t>(y);
        switch (x) {
            case 0x0:
            case 0x1:
            case 0x2:
            case 0x3:
                add(Multiple, static_cast<int32_t>(x), v);
                break;
            case 0x5:
                put(Mixing, v);
                break;
            case 0x6:
                if (y == 0) {
                    add(LoopStart);
                } else {
                    add(LoopStop, v);
                }
                break;
            case 0x8:
                put(Pane, v);
                break;
            case 0x9:
                put(NoteRetrig, v);
                break;
            case 0xc:
                put(NoteCut, v);
                break;
            case 0xd:
                put(NoteDelay, v);
                break;
            case 0xe:
                put(DropEffects);
                break;
            case 0xf:
                put(Feedback, v);
                break;
            default:
                break;
        }
    }
};

bool Tfe::sniff(const uint8_t* data, uint32_t size) {
    if (is_v13(data, size)) {
        return size >= 128 && in(data[8], 1, 15) && (in(data[9], 1, 15) || data[9] == 0x80) && (in(data[10], 1, 15) || in(data[10], 0x81, 0x8f));
    }
    // Дешёвые поля - до цикла темпа: почти все смещения поиска отсеиваются ими.
    if (size < 80 || !in(data[1], 1, 6) || !in(data[2], 1, 0x40) || data[3] > 0x3f) return false;
    // Темпы: чётный в старшей тетраде, нечётный в младшей - по таблице.
    static constexpr uint8_t kSpeeds[][2] = {{0x11, 0x13}, {0x21, 0x25}, {0x32, 0x35}, {0x42, 0x46}, {0x52, 0x57},
                                             {0x62, 0x68}, {0x76, 0x79}, {0x87, 0x89}, {0x98, 0x9a}, {0xa6, 0xa8}};
    bool speed                            = false;
    for (const auto& r : kSpeeds) {
        speed = speed || in(data[0], r[0], r[1]);
    }
    const bool year1 = in(data[4], 0x06, 0x08) || in(data[4], 0x86, 0x88), year2 = in(data[6], 0x06, 0x08) || in(data[6], 0x86, 0x88) || data[6] == 0x80;
    return speed && year1 && (in(data[5], 0x08, 0xfd) || data[5] == 0x80) && year2;
}

// Из заголовка нужны только число позиций, позиции и длины паттернов.
uint32_t Tfe::need(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return 0;
    const Layout& l = layout(is_v13(data, size));
    uint8_t count   = 0, positions[256], sizes[256];
    auto keep       = [&](uint32_t pos, uint8_t v, uint32_t n) {
        for (; n != 0; ++pos, --n) {
            if (pos == l.count) count = v;
            if (pos >= l.positions && pos < l.positions + 256u) positions[pos - l.positions] = v;
            if (pos >= l.sizes && pos < l.sizes + 256u) sizes[pos - l.sizes] = v;
        }
    };
    if (!unpack(data, size, l.signature, l.header, false, keep)) return 0;
    uint32_t seen[8] = {}; // паттерн уже учтён
    uint32_t bytes   = l.header;
    for (uint32_t i = 0; i < (count != 0 ? count : 256u); ++i) {
        const uint32_t p = positions[i];
        if ((seen[p >> 5] & (1u << (p & 0x1fu))) != 0) continue;
        seen[p >> 5] |= 1u << (p & 0x1fu);
        bytes        += 6u * l.arrays * sizes[p];
    }
    return bytes;
}

bool Tfe::open(const uint8_t* data, uint32_t size, uint8_t* buf, uint32_t cap) {
    if (!sniff(data, size)) return false;
    v13_            = is_v13(data, size);
    const Layout& l = layout(v13_);
    if (cap < l.header) return false;
    // Заголовок первым: по нему - какие паттерны и какой длины хранить.
    if (!unpack(data, size, l.signature, l.header, false, [buf](uint32_t pos, uint8_t v, uint32_t n) { std::memset(buf + pos, v, n); })) return false;
    head_       = buf;
    positions_  = buf[l.count] != 0 ? buf[l.count] : 256u;
    uint32_t at = l.header;
    for (uint32_t& p : pat_at_) {
        p = kNoValue;
    }
    for (uint32_t i = 0; i < positions_; ++i) {
        const uint32_t p = buf[l.positions + i];
        if (pat_at_[p] != kNoValue) continue;
        pat_at_[p]  = at;
        at         += 6u * l.arrays * buf[l.sizes + p];
    }
    if (at > cap) return false;
    pats_ = buf;
    // Весь образ: распаковка обязана дать его ровно. Из паттернов в буфер -
    // строки до длины паттерна, массивы подряд: канал, массив, строка.
    const uint32_t pattern = l.pattern(), block = l.arrays * 256u;
    auto out = [&](uint32_t pos, uint8_t v, uint32_t n) {
        while (n != 0) {
            if (pos < l.header) {
                const uint32_t k  = l.header - pos < n ? l.header - pos : n;
                pos              += k;
                n                -= k;
                continue;
            }
            // Байт образа: паттерн, канал, массив, строка; в буфере у паттерна
            // строк столько, сколько в нём есть, остальные - мимо.
            const uint32_t rel = pos - l.header, pat = rel / pattern, in_pat = rel % pattern;
            const uint32_t row = in_pat % 256u, k = 256u - row < n ? 256u - row : n;
            const uint32_t rows = buf[l.sizes + pat];
            if (pat_at_[pat] != kNoValue && row < rows) {
                const uint32_t chan = in_pat / block, array = (in_pat % block) / 256u;
                const uint32_t fill = rows - row < k ? rows - row : k;
                std::memset(buf + pat_at_[pat] + (chan * l.arrays + array) * rows + row, v, fill);
            }
            pos += k;
            n   -= k;
        }
    };
    if (!unpack(data, size, l.signature, l.image(), true, out)) return false;

    // Даты: год до 99, месяц 1..12, день 1..31.
    for (uint32_t i = 0; i < 2; ++i) {
        const uint8_t* p     = buf + l.dates + 2 * i;
        const uint32_t month = 1u + (((p[1] & 7u) << 1) | (p[0] >> 7)), day = p[1] >> 3u;
        if ((p[0] & 0x7fu) > 99 || month > 12 || day < 1 || day > 31) return false;
    }
    // Нота в ячейке используемого паттерна - не ниже 12.
    for (uint32_t p = 0; p < 256; ++p) {
        const uint32_t s = used(p) ? buf[l.sizes + p] : 0u;
        for (uint32_t c = 0; c < kChannels; ++c) {
            for (uint32_t r = 0; r < s; ++r) {
                const uint32_t note = buf[pat_at_[p] + c * l.arrays * s + r] ^ 0xffu;
                if (note < 12) return false;
            }
        }
    }
    reset_cursor(cur_);
    next_ = false;
    return true;
}

uint32_t Tfe::rows(uint32_t pattern) const {
    return used(pattern) ? head_[layout(v13_).sizes + pattern] : 0u;
}

// Ячейка канала; false - пустая.
bool Tfe::cell(uint32_t pattern, uint32_t line, uint32_t chan, Cell& out) const {
    const Layout& l  = layout(v13_);
    const uint32_t s = rows(pattern);
    if (line >= s) return false;
    const uint8_t* a = pats_ + pat_at_[pattern] + chan * l.arrays * s + line;
    out              = Cell{};
    out.note         = a[0] ^ 0xffu;
    out.volume       = a[s];
    uint32_t code[4] = {}, param[4] = {};
    if (v13_) {
        for (uint32_t e = 0; e < 4; ++e) {
            code[e]  = a[(3 + 2 * e) * s];
            param[e] = a[(4 + 2 * e) * s];
        }
    } else if (a[3 * s] == 0xb && a[4 * s] != 0) {
        // 0xBXY версий 0.1-1.2: спецрежим и сдвиги операторов 1..3.
        const uint32_t p = a[4 * s];
        code[0] = code[1] = code[2] = code[3] = 0xb;
        param[0]                              = 1;
        param[1]                              = 16 | (p >> 4);
        param[2]                              = 32 | (p & 0x0fu);
        param[3]                              = 0x3c;
    } else {
        code[0]  = a[3 * s];
        param[0] = a[4 * s];
    }
    // Пустой эффект: 000, код 7, 0xE с пустым подкодом.
    auto empty = [](uint32_t c, uint32_t p) {
        if ((c == 0 && p == 0) || c == 7) return true;
        if (c != 0xe) return false;
        const uint32_t x = p >> 4;
        return x == 4 || x == 7 || x == 0xa || x == 0xb || ((x == 9 || x == 0xc || x == 0xd) && (p & 0x0fu) == 0);
    };
    bool any = out.note != 0xff || out.volume != 0;
    for (uint32_t e = 0; e < 4; ++e) {
        any = any || !empty(code[e], param[e]);
    }
    if (!any) return false;
    if (out.note != 0xff && out.note != 0xfe) {
        out.instrument  = a[2 * s];
        out.note       -= 12;
    }
    for (uint32_t e = 0; e < 4; ++e) {
        if (!empty(code[e], param[e])) out.effect(code[e], param[e]);
    }
    return true;
}

// --- Курсор ---

void Tfe::line_loaded(Cursor& c) {
    const uint32_t pattern = c.pos < positions_ ? head_[layout(v13_).positions + c.pos] : 0u;
    for (uint32_t ch = 0; ch < kChannels; ++ch) {
        Cell src;
        if (!cell(pattern, c.line, ch, src)) continue;
        for (uint32_t i = 0; i < src.count; ++i) {
            const Cmd& k = src.cmd[i];
            if (k.type == TempoInterleave) {
                c.period = static_cast<uint32_t>(k.p1);
            } else if (k.type == TempoValues) {
                c.even = static_cast<uint32_t>(k.p1);
                c.odd  = static_cast<uint32_t>(k.p2);
            } else if (k.type == LoopStart) {
                // Начало цикла: новый снимок, если строка другая.
                if (!loop_begin_ || loop_at_.line != c.line || loop_at_.pos != c.pos) {
                    loop_begin_ = true;
                    loop_at_    = c;
                    loop_count_ = 0;
                }
            } else if (k.type == LoopStop) {
                // Конец цикла: ещё p1 проходов; после последнего счётчик 16.
                next_ = false;
                if (loop_count_ < static_cast<uint32_t>(k.p1)) {
                    if (++loop_count_ >= static_cast<uint32_t>(k.p1)) loop_count_ = 16;
                    next_    = loop_begin_;
                    next_at_ = loop_at_;
                }
            }
        }
    }
}

void Tfe::set_position(Cursor& c, uint32_t pos) {
    c.pos  = pos;
    c.line = 0;
    c.tick = 0;
    line_loaded(c);
}

void Tfe::reset_cursor(Cursor& c) {
    const Layout& l = layout(v13_);
    c               = Cursor{};
    c.even          = v13_ ? head_[l.speeds] : head_[l.speeds] >> 4u;
    c.odd           = v13_ ? head_[l.speeds + 1] : head_[l.speeds] & 0x0fu;
    c.period        = v13_ ? head_[l.speeds + 2] : head_[l.speeds + 1];
    loop_begin_     = false;
    loop_count_     = 0;
    next_           = false;
    set_position(c, 0);
    next_ = false;
}

// Следующая строка: переход по циклу или строка + 1 со счётом чередования
// темпов. false - паттерн кончился.
bool Tfe::advance_line(Cursor& c) {
    if (next_) {
        const Cursor at = next_at_;
        set_position(c, at.pos);
        c.line = at.line;
        c.tick = 0;
        line_loaded(c);
        c.tick    = at.tick;
        c.even    = at.even;
        c.odd     = at.odd;
        c.period  = at.period;
        c.counter = at.counter;
        next_     = false;
        return true;
    }
    ++c.line;
    c.tick = 0;
    if (++c.counter >= 2u * c.period) c.counter -= 2u * c.period;
    const uint32_t pattern = c.pos < positions_ ? head_[layout(v13_).positions + c.pos] : 0u;
    if (c.line >= rows(pattern)) return false;
    line_loaded(c);
    return true;
}

// Кадр вперёд. Петля трека: при первом конце - проход от начала до позиции
// петли и снимок, дальше - снимок.
void Tfe::next_frame() {
    const uint32_t tempo = cur_.counter >= cur_.period ? cur_.odd : cur_.even;
    if (++cur_.tick < tempo || advance_line(cur_)) return;
    set_position(cur_, cur_.pos + 1u);
    if (cur_.pos < positions_) return;
    ++loops_;
    const uint32_t loop = head_[layout(v13_).count + 1];
    if (loop_saved_) {
        cur_.pos  = loop_saved_at_.pos;
        cur_.line = loop_saved_at_.line;
        cur_.tick = loop_saved_at_.tick;
        line_loaded(cur_);
        cur_.even    = loop_saved_at_.even;
        cur_.odd     = loop_saved_at_.odd;
        cur_.period  = loop_saved_at_.period;
        cur_.counter = loop_saved_at_.counter;
        next_        = false;
        return;
    }
    reset_cursor(cur_);
    while (cur_.pos < positions_ && cur_.pos != loop) {
        if (!advance_line(cur_)) set_position(cur_, cur_.pos + 1u);
    }
    loop_saved_    = true;
    loop_saved_at_ = cur_;
}

// --- Проигрыватель ---

void Tfe::frame(const TfmSink& sink) {
    if (cur_.tick == 0) new_line(sink);
    for (uint32_t i = 0; i < kChannels; ++i) {
        synth(i, sink);
        // Эффекты ноты по кадру строки: ретриггер, отрезание, задержка.
        const Chan& c       = ch_[i];
        const uint32_t chip = i / 3u;
        const auto key      = [&sink, chip, i](uint32_t mask) { sink.put(chip, 0x28, static_cast<uint8_t>(i % 3u | mask << 4)); };
        const uint32_t tick = cur_.tick;
        if (c.retrig != kNoValue && c.retrig != 0 && tick % c.retrig == 0) {
            key(0);
            key(15);
        }
        if (tick == c.cut) key(0);
        if (tick == c.delay) {
            key(0);
            key(15);
        }
    }
    next_frame();
}

void Tfe::new_line(const TfmSink& sink) {
    for (Chan& c : ch_) {
        c.slide_dir = 0;
        c.vib_on = c.vslide_on = c.porta_on = false;
        c.retrig = c.cut = c.delay = kNoValue;
    }
    const uint32_t pattern = cur_.pos < positions_ ? head_[layout(v13_).positions + cur_.pos] : 0u;
    for (uint32_t i = 0; i < kChannels; ++i) {
        Cell src;
        if (cell(pattern, cur_.line, i, src)) new_channel(i, src, sink);
    }
}

// Ячейка на первом кадре строки: первый проход по командам, ключ и нота,
// громкость, второй проход.
void Tfe::new_channel(uint32_t index, const Cell& src, const TfmSink& sink) {
    Chan& c             = ch_[index];
    const uint32_t chip = index / 3u, ch = index % 3u;
    int32_t multiplies[4] = {-1, -1, -1, -1};
    bool drop = false, porta = false, mixer = false;
    for (uint32_t i = 0; i < src.count; ++i) {
        const Cmd& k = src.cmd[i];
        switch (k.type) {
            case Portamento:
                porta = true;
                break;
            case SpecMode:
                if ((k.p1 != 0) != special_) {
                    special_ = k.p1 != 0;
                    sink.put(0, 0x27, special_ ? 0x40 : 0x00);
                }
                break;
            case ToneOffset:
                if (k.p1 < 4) offsets_[k.p1] = k.p2;
                break;
            case Multiple:
                multiplies[k.p1] = k.p2;
                break;
            case Mixing:
                mixer = true;
                break;
            case Pane:
                put_reg(sink, index, 0xb4, k.p1 == 1 ? 0x80u : k.p1 == 2 ? 0x40u : 0xc0u);
                break;
            case NoteRetrig:
                c.retrig = static_cast<uint32_t>(k.p1);
                break;
            case NoteCut:
                c.cut = static_cast<uint32_t>(k.p1);
                break;
            case NoteDelay:
                c.delay = static_cast<uint32_t>(k.p1);
                break;
            case DropEffects:
                drop = true;
                break;
            default:
                break;
        }
    }
    if (src.note == 0xfe) sink.put(chip, 0x28, static_cast<uint8_t>(ch));
    if (src.note != 0xff && src.note != 0xfe) {
        if (!porta) sink.put(chip, 0x28, static_cast<uint8_t>(ch));
        int32_t fresh = src.instrument != 0 ? static_cast<int32_t>(src.instrument) : -1;
        if (c.instrument < 0 && fresh < 0) fresh = 1;
        if (drop && c.instrument >= 0 && fresh < 0) fresh = c.instrument;
        if ((fresh >= 0 && fresh != c.instrument) || drop) {
            if (src.volume != 0) c.volume = static_cast<int32_t>(src.volume) * 8;
            c.instrument = fresh;
            load_instrument(multiplies, c, index, sink);
            c.volume_change = true;
        }
        if (porta) {
            c.porta_on     = true;
            c.porta_target = static_cast<int32_t>(src.note) * 32;
        } else {
            c.note    = static_cast<int32_t>(src.note) * 32;
            c.arp_pos = c.arp_value = 0;
            c.arp[0] = c.arp[1] = c.arp[2] = 0;
            c.vib_value                    = 0;
            c.tone_change                  = true;
            if (c.delay == kNoValue && !mixer) sink.put(chip, 0x28, static_cast<uint8_t>(ch | 0xf0u));
        }
    }
    if (src.volume != 0 && static_cast<int32_t>(src.volume) * 8 != c.volume) {
        c.volume        = static_cast<int32_t>(src.volume) * 8;
        c.volume_change = true;
    }
    const uint8_t* ins = c.instrument >= 0 ? head_ + layout(v13_).instruments + kInstrument * static_cast<uint32_t>(c.instrument - 1) : nullptr;
    for (uint32_t i = 0; i < src.count; ++i) {
        const Cmd& k = src.cmd[i];
        switch (k.type) {
            case Arpeggio:
                if (k.p1 == 15 && k.p2 == 15) {
                    c.arp[1] = c.arp[2] = 0;
                } else {
                    c.arp[1] = static_cast<uint32_t>(k.p1);
                    c.arp[2] = static_cast<uint32_t>(k.p2);
                }
                break;
            case ToneSlide:
                // Действует направление команды строки, память у 1xx и 2xx своя
                // (справка VGM Music Maker; ZXTune складывает оба).
                c.slide_dir = static_cast<uint8_t>(k.p1);
                if (k.p2 > 0) c.slide_up = k.p2;
                if (k.p2 < 0) c.slide_down = k.p2;
                break;
            case Portamento:
                c.porta_on = true;
                if (k.p1 != 0) c.porta_step = k.p1;
                break;
            case Vibrato: {
                const int32_t depth = k.p2 * 2; // глубина - удвоенный параметр
                c.vib_on            = true;
                if (k.p1 != 0) c.vib_speed = static_cast<uint32_t>(k.p1);
                if (depth != 0) c.vib_depth = depth;
                if (k.p1 != 0 || depth != 0) {
                    c.vib_pos   = 0;
                    c.vib_value = 0;
                }
                break;
            }
            case Level:
                c.tl[k.p1]      = static_cast<uint32_t>(k.p2);
                c.volume_change = true;
                break;
            case VolSlide:
                c.vslide_on = true;
                if (k.p1 > 0) c.vslide_up = k.p1;
                if (k.p2 > 0) c.vslide_down = -k.p2;
                break;
            case Multiple:
                if (ins != nullptr) {
                    const auto detune = static_cast<int8_t>(ins[kInsHead + kInsOp * k.p1 + 1]);
                    put_reg(sink, index, 0x30 + 4u * static_cast<uint32_t>(k.p1), dt1_field(detune) << 4 | static_cast<uint32_t>(k.p2));
                }
                break;
            case Mixing:
                sink.put(chip, 0x28, static_cast<uint8_t>(ch | static_cast<uint32_t>(k.p1) << 4));
                break;
            case Feedback:
                put_reg(sink, index, 0xb0, c.algorithm | static_cast<uint32_t>(k.p1) << 3);
                break;
            default:
                break;
        }
    }
}

// Загрузка инструмента: соединение и операторы; TL - в память канала,
// пишется при громкости.
void Tfe::load_instrument(const int32_t* multiplies, Chan& c, uint32_t index, const TfmSink& sink) {
    const uint8_t* ins = head_ + layout(v13_).instruments + kInstrument * static_cast<uint32_t>(c.instrument - 1);
    c.algorithm        = ins[0];
    put_reg(sink, index, 0xb0, ins[0] | ins[1] << 3);
    for (uint32_t op = 0; op < 4; ++op) {
        const uint8_t* o   = ins + kInsHead + kInsOp * op;
        const auto detune  = static_cast<int8_t>(o[1]);
        const uint32_t mul = multiplies[op] >= 0 ? static_cast<uint32_t>(multiplies[op]) : o[0];
        const uint32_t ar  = v13_ ? o[4] ^ 0x1fu : o[4];
        const uint32_t dr  = v13_ ? o[5] ^ 0x1fu : o[5];
        const uint32_t sr  = v13_ ? o[6] ^ 0x1fu : o[6];
        const uint32_t rr  = v13_ ? o[7] ^ 0x0fu : o[7];
        c.tl[op]           = o[2] ^ 0x7fu;
        put_reg(sink, index, 0x30 + 4 * op, dt1_field(detune) << 4 | mul);
        put_reg(sink, index, 0x50 + 4 * op, static_cast<uint32_t>(o[3]) << 6 | ar);
        put_reg(sink, index, 0x60 + 4 * op, dr);
        put_reg(sink, index, 0x70 + 4 * op, sr);
        put_reg(sink, index, 0x80 + 4 * op, static_cast<uint32_t>(o[8]) << 4 | rr);
        put_reg(sink, index, 0x90 + 4 * op, o[9]);
    }
}

// Кадр канала: портаменто, вибрато, слайд тона, арпеджио, частота при смене;
// слайд громкости, TL при смене.
void Tfe::synth(uint32_t index, const TfmSink& sink) {
    Chan& c = ch_[index];
    if (c.porta_on && c.porta_target != -1 && c.porta_target != c.note && c.porta_step != 0) {
        c.note        = c.porta_target > c.note ? (c.note + c.porta_step < c.porta_target ? c.note + c.porta_step : c.porta_target)
                                                : (c.note - c.porta_step > c.porta_target ? c.note - c.porta_step : c.porta_target);
        c.tone_change = true;
    }
    static constexpr int16_t kSine[32] = {0, 49,  97,  142,  181,  212,  236,  251,  256,  251,  236,  212,  181,  142,  97,  49,
                                          0, -49, -97, -142, -181, -212, -236, -251, -256, -251, -236, -212, -181, -142, -97, -49};
    if (!c.vib_on) {
        if (c.vib_value != 0) {
            c.vib_value   = 0;
            c.vib_pos     = 0;
            c.tone_change = true;
        }
    } else {
        const int32_t prev = c.vib_value;
        c.vib_value        = kSine[c.vib_pos / 2] * c.vib_depth / 256;
        c.vib_pos          = (c.vib_pos + c.vib_speed) & 0x3fu;
        if (prev != c.vib_value) c.tone_change = true;
    }
    if (c.slide_dir != 0) {
        const int32_t prev = c.note;
        if (c.slide_dir == 1 && c.slide_up != 0) c.note = c.note + c.slide_up < kNoteMax ? c.note + c.slide_up : kNoteMax;
        if (c.slide_dir == 2 && c.slide_down != 0) c.note = c.note + c.slide_down > 0 ? c.note + c.slide_down : 0;
        if (prev != c.note) c.tone_change = true;
    }
    const uint32_t prev_arp = c.arp_value;
    c.arp_value             = c.arp[c.arp_pos];
    if (++c.arp_pos >= 3) c.arp_pos = 0;
    if (c.arp_value != prev_arp) c.tone_change = true;
    if (c.tone_change) {
        set_tone(index, c, sink);
        c.tone_change = false;
    }
    if (c.vslide_on) {
        const int32_t prev = c.volume;
        if (c.vslide_up != 0) c.volume = c.volume + c.vslide_up < kVolumeMax ? c.volume + c.vslide_up : kVolumeMax;
        if (c.vslide_down != 0) c.volume = c.volume + c.vslide_down > 0 ? c.volume + c.vslide_down : 0;
        if (prev != c.volume) c.volume_change = true;
    }
    if (c.volume_change) {
        set_level(c, index, sink);
        c.volume_change = false;
    }
}

// Частота: тон в 1/32 полутона, F-number полутона с линейной долей; в
// спецрежиме у канала 2 - и операторы 1..3 со сдвигом.
void Tfe::set_tone(uint32_t index, const Chan& c, const TfmSink& sink) const {
    static constexpr uint16_t kFreqs[14] = {707, 749, 793, 840, 890, 943, 999, 1059, 1122, 1189, 1259, 1334, 1413, 1497};
    const int32_t note                   = c.note + static_cast<int32_t>(c.arp_value) * 32 + c.vib_value;
    const uint32_t chip = index / 3u, ch = index % 3u;
    auto write = [&sink, chip](uint32_t hi_reg, uint32_t lo_reg, int32_t t) {
        t                    = t < 0 ? 0 : t > kNoteMax ? kNoteMax : t;
        const uint32_t total = static_cast<uint32_t>(t) / 32u, frac = static_cast<uint32_t>(t) % 32u;
        const uint32_t h = total % 12u, freq = kFreqs[h] + (kFreqs[h + 1] - kFreqs[h]) * frac / 32u;
        sink.put(chip, static_cast<uint8_t>(hi_reg), static_cast<uint8_t>(total / 12u * 8u + (freq >> 8)));
        sink.put(chip, static_cast<uint8_t>(lo_reg), static_cast<uint8_t>(freq & 0xffu));
    };
    write(0xa4 + ch, 0xa0 + ch, note);
    if (index != 2 || !special_) return;
    static constexpr uint8_t kOps[3][2] = {{0xac, 0xa8}, {0xae, 0xaa}, {0xad, 0xa9}};
    for (uint32_t op = 1; op < 4; ++op) {
        write(kOps[op - 1][0], kOps[op - 1][1], note + offsets_[op] * 32);
    }
}

// Громкость: у несущих операторов TL масштабируется по таблице громкости
// канала, у прочих - как есть.
void Tfe::set_level(const Chan& c, uint32_t index, const TfmSink& sink) const {
    static constexpr uint8_t kMixer[8]   = {0x8, 0x8, 0x8, 0x8, 0xc, 0xe, 0xe, 0xf};
    static constexpr uint8_t kLevels[32] = {0x00, 0x00, 0x58, 0x5a, 0x5b, 0x5d, 0x5f, 0x60, 0x61, 0x62, 0x64, 0x66, 0x68, 0x6a, 0x6b, 0x6d,
                                            0x6e, 0x70, 0x71, 0x72, 0x73, 0x74, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x7b, 0x7c, 0x7d, 0x7e, 0x7f};
    if (c.algorithm == kNoValue) return;
    const uint32_t mix   = kMixer[c.algorithm & 7u];
    const uint32_t v     = static_cast<uint32_t>(c.volume) / 8u;
    const uint32_t level = kLevels[v < 32 ? v : 31];
    for (uint32_t op = 0; op < 4; ++op) {
        const uint32_t tl  = c.tl[op];
        const uint32_t out = (mix & (1u << op)) != 0 ? 0x7fu - (0x7fu - tl) * level / 127u : tl;
        sink.put(index / 3u, static_cast<uint8_t>(0x40 + 4 * op + index % 3u), static_cast<uint8_t>(out));
    }
}

void Tfe::text(bool author, char* out, uint32_t cap) const {
    if (cap == 0) return;
    out[0] = '\0';
    if (head_ == nullptr) return;
    // Поле до нуля, байты вне 0x20..0x7E - пробелы; пробелы по краям убраны.
    const uint8_t* p = head_ + layout(v13_).author + (author ? 0u : 64u);
    uint32_t n       = 0;
    for (uint32_t i = 0; i < 64 && p[i] != 0 && n + 1 < cap; ++i) {
        out[n++] = p[i] < 0x20 || p[i] >= 0x7f ? ' ' : static_cast<char>(p[i]);
    }
    while (n != 0 && out[n - 1] == ' ') {
        --n;
    }
    out[n]         = '\0';
    uint32_t start = 0;
    while (out[start] == ' ') {
        ++start;
    }
    if (start != 0) std::memmove(out, out + start, n - start + 1u);
}

} // namespace soundsinth::chiptune
