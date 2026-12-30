// SPDX-License-Identifier: MIT
#include "core/chiptune/rad.h"

#include <cstring>
#include <new>

#include "core/sample_rate.h"

namespace soundsinth::chiptune {

namespace {

constexpr char kSign[]        = "RAD by REALiTY!!";
constexpr uint32_t kSignBytes = 16;
constexpr uint8_t kSlowTimer  = 0x40;
constexpr uint8_t kHasBpm     = 0x20;
constexpr uint8_t kHasText    = 0x80;
constexpr uint32_t kMaxDepth  = 8;
// Пределы испорченного файла: нот за тик со всеми риффами (у музыки до 11) и
// нот в поиске строки.
constexpr uint32_t kMaxTickNotes = 256;
constexpr uint32_t kMaxSeekNotes = 4096;
constexpr uint32_t kFreqLow = 0x156, kFreqHigh = 0x2ae; // октава слайда
constexpr uint32_t kFullVolume = 64;
constexpr uint16_t kFreq[12]   = {0x16b, 0x181, 0x198, 0x1b0, 0x1ca, 0x1e5, 0x202, 0x220, 0x241, 0x263, 0x287, 0x2ae};

// Эффекты: цифры и буквы трекера.
enum : uint8_t {
    kSlideUp       = 1,
    kSlideDown     = 2,
    kToSlide       = 3,
    kToVolumeSlide = 5,
    kVolumeSlide   = 10,
    kSetVolume     = 12,
    kJumpLine      = 13,
    kSetSpeed      = 15,
    kIgnore        = 'I' - 55,
    kMultiplier    = 'M' - 55,
    kRiff          = 'R' - 55,
    kTranspose     = 'T' - 55,
    kFeedback      = 'U' - 55,
    kOpVolume      = 'V' - 55
};

// Регистры каналов v2: пара каналов OPL3 на канал трекера; у пар 0-5 первый -
// ведущий четырёхоператорного режима. Операторы - от несущей.
constexpr uint16_t kFirst[9]    = {0, 1, 2, 0x100, 0x101, 0x102, 6, 7, 8};
constexpr uint16_t kSecond[9]   = {3, 4, 5, 0x103, 0x104, 0x105, 0x106, 0x107, 0x108};
constexpr uint16_t kOps3[9][4]  = {{0x00b, 0x008, 0x003, 0x000}, {0x00c, 0x009, 0x004, 0x001}, {0x00d, 0x00a, 0x005, 0x002},
                                   {0x10b, 0x108, 0x103, 0x100}, {0x10c, 0x109, 0x104, 0x101}, {0x10d, 0x10a, 0x105, 0x102},
                                   {0x113, 0x110, 0x013, 0x010}, {0x114, 0x111, 0x014, 0x011}, {0x115, 0x112, 0x015, 0x012}};
constexpr uint8_t kOps2[9]      = {0, 1, 2, 8, 9, 10, 16, 17, 18}; // модулятор, несущая - через 3
constexpr uint8_t kCarriers[7]  = {1, 3, 1, 9, 5, 13, 15};         // разряд на оператор
constexpr uint8_t kNoteBytes[8] = {0, 2, 1, 3, 1, 3, 2, 4};        // за байтом канала v2

} // namespace

bool Rad::sniff(const uint8_t* d, uint32_t size) {
    return size > kSignBytes && std::memcmp(d, kSign, kSignBytes) == 0 && (d[kSignBytes] == 0x10 || d[kSignBytes] == 0x21);
}

bool Rad::open(const uint8_t* d, uint32_t size) {
    new (this) Rad();
    if (!sniff(d, size)) return false;
    file_ = d;
    end_  = d + size;
    v2_   = d[kSignBytes] == 0x21;
    Reader r{d + kSignBytes + 1u, end_};
    const uint8_t flags = r.get();
    first_speed_        = flags & 0x1fu;
    // Частота тика: 50 Гц, у v2 - темп * 2 / 5, старый таймер - 18.2 Гц.
    period_ = (kSampleRateHz << 16) / 50u;
    if (v2_ && (flags & kHasBpm) != 0) {
        const uint32_t bpm = r.word();
        if (bpm < 46 || bpm > 300) return false;
        period_ = static_cast<uint32_t>((static_cast<uint64_t>(kSampleRateHz) << 16) * 5u / (2u * bpm));
    }
    if ((flags & kSlowTimer) != 0) period_ = static_cast<uint32_t>((static_cast<uint64_t>(kSampleRateHz) << 16) * 10u / 182u);
    if (v2_ || (flags & kHasText) != 0) {
        text_ = r.p;
        read_title();
        while (!r.done() && r.get() != 0) {
        }
    }
    for (uint32_t prev = 0;;) {
        if (r.done()) return false;
        const uint32_t number = r.get();
        if (number == 0) break;
        if (number > kInstruments || number <= prev) return false;
        prev                  = number;
        inst_at_[number - 1u] = r.p;
        if (!v2_) {
            r.skip(11);
            continue;
        }
        r.skip(r.get());
        const uint8_t alg = r.get();
        r.skip((alg & 7u) == 7 ? 6 : 23);
        if ((alg & 0x80u) != 0) r.skip(r.word());
    }
    orders_ = r.get();
    order_  = r.p;
    if (orders_ == 0 || orders_ > 128) return false;
    r.skip(orders_);
    if (!v2_) {
        for (uint32_t i = 0; i < 32; ++i) {
            const uint32_t at = r.word();
            if (at != 0 && at < size) tracks_[i] = d + at;
        }
        return true;
    }
    while (!r.done()) {
        const uint32_t number = r.get();
        if (number >= kTracks) break;
        const uint32_t bytes = r.word();
        tracks_[number]      = r.p;
        r.skip(bytes);
    }
    while (!r.done()) {
        const uint32_t id   = r.get();
        const uint32_t riff = id >> 4, ch = id & 15u;
        if (riff >= kRiffs || ch == 0 || ch > kChannels) break;
        const uint32_t bytes  = r.word();
        riffs_[riff][ch - 1u] = r.p;
        r.skip(bytes);
    }
    return true;
}

void Rad::read_title() {
    char* const out = title_;
    uint32_t n      = 0;
    // Байт меньше 0x20 - столько пробелов, 1 - новая строка.
    for (const uint8_t* p = text_; p != nullptr && p < end_ && *p != 0 && n + 1u < sizeof(title_); ++p) {
        if (*p == 1 && n != 0) break;
        if (*p > ' ') {
            out[n++] = static_cast<char>(*p);
        } else if (*p != 1 && n != 0 && out[n - 1u] != ' ') {
            out[n++] = ' ';
        }
    }
    out[n] = '\0';
}

void Rad::start(OplLog& log) {
    log_ = &log;
    log.put(0x105, 1); // второй банк открыт только при NEW
    // Затухания до конца, формы волны разрешены.
    for (uint32_t reg = 0x20; reg < 0xf6; ++reg) {
        const uint8_t v = reg >= 0x60 && reg < 0xa0 ? 0xff : 0;
        log.put(reg, v);
        log.put(reg + 0x100u, v);
    }
    log.put(0x01, 0x20);
    speed_ = first_speed_;
    left_  = 1;
    at_    = track();
}

uint32_t Rad::op_reg(uint32_t ch, uint32_t n) const {
    return v2_ ? kOps3[ch][n] : kOps2[ch] + (n == 0 ? 3u : 0u);
}

// Канал OPL, который звучит и у двух операторов.
uint32_t Rad::main_reg(uint32_t ch) const {
    return v2_ ? kSecond[ch] : ch;
}

Rad::Instrument Rad::instrument(uint32_t number) const {
    Instrument i;
    i.number               = static_cast<uint8_t>(number);
    const uint8_t* const p = number != 0 && number <= kInstruments ? inst_at_[number - 1u] : nullptr;
    if (p == nullptr) return i;
    Reader r = reader(p);
    if (!v2_) {
        i.ops         = p;
        i.alg         = p + 11 <= end_ ? p[8] & 1u : 0u;
        i.feedback[0] = p + 11 <= end_ ? p[8] >> 1 & 7u : 0u;
        i.volume      = kFullVolume;
        return i;
    }
    r.skip(r.get());
    const uint8_t alg = r.get();
    i.alg             = alg & 7u;
    i.pan[0]          = alg >> 3 & 3u;
    i.pan[1]          = alg >> 5 & 3u;
    if (i.alg < 7) {
        const uint8_t feedback = r.get();
        const uint8_t detune   = r.get();
        i.feedback[0]          = feedback & 15u;
        i.feedback[1]          = feedback >> 4;
        i.detune               = detune >> 4;
        i.riff_speed           = detune & 15u;
        i.volume               = r.get();
        i.ops                  = r.p;
        r.skip(20);
    } else {
        r.skip(6); // инструмент MIDI
    }
    if ((alg & 0x80u) != 0) {
        r.word();
        i.riff = r.p;
    }
    return i;
}

// Поле field (регистры 20, 40, 60, 80, E0) оператора n.
uint8_t Rad::op(const Instrument& i, uint32_t n, uint32_t field) const {
    static constexpr uint8_t kV1[5]    = {0, 2, 4, 6, 9};
    static constexpr uint8_t kBlank[5] = {0, 0x3f, 0, 0xf0, 0};
    if (i.alg < 2 && n >= 2) return kBlank[field];
    if (i.ops == nullptr) return 0;
    const uint8_t* const p = i.ops + (v2_ ? n * 5u + field : kV1[field] + n);
    return p < end_ ? *p : uint8_t{0};
}

Rad::Note Rad::note(Reader& r, uint8_t& last) const {
    Note n;
    const uint8_t id = r.get();
    n.last           = (id & 0x80u) != 0 || r.done();
    n.column         = id & 15u;
    uint8_t pitch    = 0;
    if (v2_) {
        if ((id & 0x40u) != 0) {
            pitch = r.get();
            if ((pitch & 0x80u) != 0) n.inst = last;
        }
        if ((id & 0x20u) != 0) last = n.inst = r.get();
        if ((id & 0x10u) != 0) {
            n.effect = r.get();
            n.param  = r.get();
        }
    } else {
        pitch           = r.get();
        const uint8_t b = r.get();
        n.inst          = static_cast<uint8_t>((pitch & 0x80u) >> 3 | b >> 4);
        n.effect        = b & 15u;
        if (n.effect != 0) n.param = r.get();
    }
    n.note   = static_cast<int8_t>(pitch & 15u);
    n.octave = static_cast<int8_t>(pitch >> 4 & 7u);
    return n;
}

// Перенос ноты риффа; "до" трекера - нота 12 октавы 3.
void Rad::transpose(Note& n, int32_t note, int32_t octave) {
    if (n.note < 1 || n.note > 12) return;
    int32_t o = n.octave + octave - 3;
    int32_t k = n.note + note - 12;
    o         = o < 0 ? 0 : o > 7 ? 7 : o;
    if (k < 1) {
        k = o > 0 ? k + 12 : 1;
        o = o > 0 ? o - 1 : 0;
    }
    n.octave = static_cast<int8_t>(o);
    n.note   = static_cast<int8_t>(k);
}

// Паттерн текущей позиции; разряд 7 позиции - переход. Повтор позиции -
// песня пошла по кругу.
const uint8_t* Rad::track() {
    if (pos_ >= orders_) pos_ = 0;
    uint32_t number = reader(order_ + pos_).peek();
    if ((number & 0x80u) != 0) {
        pos_   = (number & 0x7fu) < orders_ ? number & 0x7fu : 0u;
        number = reader(order_ + pos_).peek() & 0x7fu;
    }
    uint32_t& word     = played_[pos_ >> 5];
    const uint32_t bit = 1u << (pos_ & 31u);
    if ((word & bit) != 0) {
        ++loops_;
        std::memset(played_, 0, sizeof(played_));
    }
    word |= bit;
    return number < kTracks ? tracks_[number] : nullptr;
}

// Строка line или ближайшая за ней; nullptr - нет.
const uint8_t* Rad::line_at(const uint8_t* p, uint32_t line, bool one_channel) const {
    if (p == nullptr) return nullptr;
    uint32_t notes = 0;
    for (Reader r = reader(p); !r.done() && notes < kMaxSeekNotes;) {
        const uint8_t id = r.peek();
        if ((id & 0x7fu) >= line) return r.p;
        if ((id & 0x80u) != 0) break;
        r.get();
        uint8_t ch = 0;
        do {
            ++notes;
            ch = r.get();
            if (v2_) {
                r.skip(kNoteBytes[ch >> 4 & 7u]);
            } else {
                r.get();
                r.skip((r.get() & 15u) != 0 ? 1 : 0);
            }
        } while ((ch & 0x80u) == 0 && !one_channel && !r.done() && notes < kMaxSeekNotes);
    }
    return nullptr;
}

void Rad::tick() {
    notes_ = 0;
    for (uint32_t i = 0; i < kChannels; ++i) {
        tick_riff(i, ch_[i].inst_riff, false);
        tick_riff(i, ch_[i].riff, true);
    }
    play_line();
    for (uint32_t i = 0; i < kChannels; ++i) {
        slides(i, ch_[i].inst_riff.fx);
        slides(i, ch_[i].riff.fx);
        slides(i, ch_[i].fx);
    }
}

void Rad::play_line() {
    if (--left_ != 0) return;
    left_ = speed_;
    for (Channel& c : ch_) {
        reset(c.fx);
    }
    jump_ = -1;
    if (at_ != nullptr && at_ < end_ && (*at_ & 0x7fu) <= line_) {
        Reader r         = reader(at_);
        const uint8_t id = r.get();
        for (bool last = false; !last && notes_ < kMaxTickNotes; ++notes_) {
            const uint32_t ch = r.peek() & 15u;
            uint8_t none      = 0;
            const Note n      = note(r, ch < kChannels ? ch_[ch].last : none);
            last              = n.last;
            if (ch < kChannels) play(ch, n, From::Track);
        }
        at_ = (id & 0x80u) != 0 ? nullptr : r.p;
    }
    ++line_;
    if (line_ < kLines && jump_ < 0) return;
    line_ = jump_ >= 0 ? static_cast<uint8_t>(jump_) : uint8_t{0};
    ++pos_;
    at_ = track();
    if (line_ != 0) at_ = line_at(at_, line_, false);
}

void Rad::begin_riff(Riff& r, const uint8_t* at, uint32_t speed, const Note& n, bool transposed) {
    r.at = r.begin = at;
    r.line         = 0;
    r.speed        = static_cast<uint8_t>(speed);
    r.last         = 0;
    r.octave       = transposed ? n.octave : int8_t{3};
    r.note         = transposed ? n.note : int8_t{12};
    r.left         = 1;
}

// Нота с инструментом и эффектом. Риффы запускают ноты и другие риффы:
// вложенность ограничена kMaxDepth.
// NOLINTNEXTLINE(misc-no-recursion)
void Rad::play(uint32_t ch, const Note& n, From from, uint32_t op_index) {
    if (depth_ >= kMaxDepth) return;
    ++depth_;
    Channel& c      = ch_[ch];
    Effects& fx     = from == From::Riff ? c.riff.fx : from == From::InstRiff ? c.inst_riff.fx : c.fx;
    const bool tone = n.note >= 1 && n.note <= 12;
    bool moved      = false; // нота ушла на перенос риффа
    if (n.effect == kToSlide) {
        // Нота - цель слайда, инструмент не меняется.
        if (tone) {
            fx.tone_oct  = static_cast<uint8_t>(n.octave);
            fx.tone_freq = kFreq[n.note - 1];
        }
        effect(ch, n, from, op_index, fx);
        --depth_;
        return;
    }
    if (n.inst != 0) {
        const uint8_t old = c.inst.number;
        c.inst            = instrument(n.inst);
        if (c.inst.alg == 7) {
            c.inst = Instrument();
        } else {
            load(ch);
            c.key_off = c.key_on = true;
            reset(c.inst_riff.fx);
            if (from != From::InstRiff || old != n.inst) {
                c.inst_riff.left = 0;
                if (c.inst.riff != nullptr && c.inst.riff_speed != 0) {
                    begin_riff(c.inst_riff, c.inst.riff, c.inst.riff_speed, n, tone);
                    moved = tone;
                    tick_riff(ch, c.inst_riff, false);
                }
            }
        }
    }
    if (n.effect == kRiff || n.effect == kTranspose) {
        reset(c.riff.fx);
        const uint32_t riff = n.param / 10u, column = n.param % 10u;
        const uint8_t* const at = riff < kRiffs && column != 0 ? riffs_[riff][column - 1u] : nullptr;
        c.riff.left             = 0;
        if (at != nullptr) {
            const bool by_note = n.effect == kTranspose && tone;
            begin_riff(c.riff, at, speed_, n, by_note);
            moved |= by_note;
            tick_riff(ch, c.riff, true);
        }
    }
    if (!moved && n.note > 0) {
        if (n.note == 15) c.key_off = true;
        key(ch, static_cast<uint32_t>(n.octave), static_cast<uint32_t>(n.note));
    }
    effect(ch, n, from, op_index, fx);
    --depth_;
}

void Rad::effect(uint32_t ch, const Note& n, From from, uint32_t op_index, Effects& fx) {
    Channel& c = ch_[ch];
    switch (n.effect) {
        case kSetVolume:
            set_volume(ch, n.param);
            break;
        case kSetSpeed:
            if (from == From::Track) {
                speed_ = left_ = n.param;
            } else {
                Riff& r = from == From::Riff ? c.riff : c.inst_riff;
                r.speed = r.left = n.param;
            }
            break;
        case kSlideUp:
            fx.port = static_cast<int8_t>(n.param);
            break;
        case kSlideDown:
            fx.port = static_cast<int8_t>(-n.param);
            break;
        case kToVolumeSlide: // параметр - и громкость, и скорость портаменто
            if (n.param != 0) fx.tone_speed = n.param;
            [[fallthrough]];
        case kVolumeSlide:
            fx.volume = static_cast<int8_t>(n.param >= 50 ? 50 - n.param : n.param);
            if (n.effect == kToVolumeSlide) aim(c, fx);
            break;
        case kToSlide:
            if (n.param != 0) fx.tone_speed = n.param;
            aim(c, fx);
            break;
        case kJumpLine:
            // Переход внутри риффа - в tick_riff.
            if (n.param < kLines && from == From::Track) jump_ = static_cast<int8_t>(n.param);
            break;
        default:
            break;
    }
    if (from != From::InstRiff) return;
    // Правка операторов - только из риффа инструмента.
    if (n.effect == kMultiplier) {
        const uint32_t reg = 0x20u + op_reg(ch, op_index);
        log_->put(reg, static_cast<uint8_t>((log_->get(reg) & 0xf0u) | (n.param & 15u)));
    } else if (n.effect == kOpVolume) {
        const uint32_t reg = 0x40u + op_reg(ch, op_index);
        log_->put(reg, static_cast<uint8_t>((log_->get(reg) & 0xc0u) | ((n.param & 0x3fu) ^ 0x3fu)));
    } else if (n.effect == kFeedback && n.param < 20) {
        const uint32_t reg = 0xc0u + (n.param < 10 ? kSecond[ch] : kFirst[ch]);
        log_->put(reg, static_cast<uint8_t>((log_->get(reg) & 0x31u) | (n.param % 10u & 7u) << 1));
    }
}

// Тик риффа: строка канала (channel_riff) или колонки эффектов инструмента.
// NOLINTNEXTLINE(misc-no-recursion): предел - в play
void Rad::tick_riff(uint32_t ch, Riff& r, bool channel_riff) {
    r.updated = true;
    if (r.left == 0) {
        reset(r.fx);
        return;
    }
    if (--r.left != 0) return;
    r.left             = r.speed;
    const uint8_t line = r.line++;
    if (r.line >= kLines) r.left = 0;
    reset(r.fx);
    const uint8_t* at = r.at;
    if (at != nullptr && at < end_ && (*at & 0x7fu) == line) {
        Reader in        = reader(at);
        const uint8_t id = in.get();
        // Ноты риффа могут запустить на его месте другой: тогда этот кончается.
        r.updated = false;
        for (bool last = false; !last && notes_ < kMaxTickNotes; ++notes_) {
            Note n = note(in, r.last);
            last   = n.last || channel_riff;
            if (channel_riff || n.effect != kIgnore) transpose(n, r.note, r.octave);
            const uint32_t column = n.column != 0 ? (n.column - 1u) & 3u : 0u;
            play(ch, n, channel_riff ? From::Riff : From::InstRiff, column);
        }
        if (r.updated) return;
        r.updated = true;
        at        = (id & 0x80u) != 0 ? nullptr : in.p;
        r.at      = at;
    }
    // Переход в следующей строке исполняется сейчас.
    if (at == nullptr) return;
    Reader in = reader(at);
    if ((in.get() & 0x7fu) != r.line) return;
    uint8_t none = 0;
    const Note n = note(in, none);
    if (n.effect == kJumpLine && n.param < kLines) {
        r.line = n.param;
        r.at   = line_at(r.begin, n.param, channel_riff);
    }
}

// Регистры инструмента канала.
void Rad::load(uint32_t ch) {
    Channel& c          = ch_[ch];
    const Instrument& i = c.inst;
    c.volume            = i.volume;
    c.detune_a          = static_cast<uint8_t>((i.detune + 1u) >> 1);
    c.detune_b          = i.detune >> 1;
    auto pan            = [&i](uint32_t side) { return (i.pan[side] ^ 3u) << 4 | static_cast<uint32_t>(i.feedback[side]) << 1; };
    if (v2_) {
        // Четыре оператора - у алгоритмов 2 и 3, прочие - двумя каналами.
        if (ch < 6) {
            const uint32_t four = i.alg == 2 || i.alg == 3 ? 1u : 0u;
            log_->put(0x104, static_cast<uint8_t>((log_->get(0x104) & ~(1u << ch)) | four << ch));
        }
        log_->put(0xc0u + kFirst[ch], static_cast<uint8_t>(pan(1) | (i.alg == 3 || i.alg >= 5 ? 1u : 0u)));
        log_->put(0xc0u + kSecond[ch], static_cast<uint8_t>(pan(0) | (i.alg == 1 || i.alg == 6 ? 1u : 0u)));
    } else {
        log_->put(0xc0u + ch, static_cast<uint8_t>(pan(0) | i.alg));
    }
    for (uint32_t n = 0; n < (v2_ ? 4u : 2u); ++n) {
        const uint32_t reg  = op_reg(ch, n);
        const uint8_t level = op(i, n, 1);
        uint32_t loud       = ~level & 0x3fu;
        if ((kCarriers[i.alg] >> n & 1u) != 0) loud = loud * i.volume / kFullVolume;
        log_->put(reg + 0x20u, op(i, n, 0));
        log_->put(reg + 0x40u, static_cast<uint8_t>((level & 0xc0u) | ((loud ^ 0x3fu) & 0x3fu)));
        log_->put(reg + 0x60u, op(i, n, 2));
        log_->put(reg + 0x80u, op(i, n, 3));
        log_->put(reg + 0xe0u, op(i, n, 4));
    }
}

void Rad::key(uint32_t ch, uint32_t octave, uint32_t note) {
    Channel& c          = ch_[ch];
    const uint32_t main = main_reg(ch);
    if (c.key_off) {
        c.key_off = c.keyed = false;
        if (v2_) log_->put(0xb0u + kFirst[ch], log_->get(0xb0u + kFirst[ch]) & 0xdfu);
        log_->put(0xb0u + main, log_->get(0xb0u + main) & 0xdfu);
    }
    if (note > 12) return;
    c.freq              = kFreq[note - 1u];
    c.octave            = static_cast<uint8_t>(octave);
    const bool four     = v2_ && c.inst.number != 0 && c.inst.alg >= 2;
    const uint32_t high = c.freq + c.detune_a, low = static_cast<uint32_t>(c.freq - c.detune_b);
    if (four) log_->put(0xa0u + kFirst[ch], static_cast<uint8_t>(low));
    log_->put(0xa0u + main, static_cast<uint8_t>(high));
    if (c.key_on) {
        c.key_on = false;
        c.keyed  = true;
    }
    const uint32_t rest = octave << 2 | (c.keyed ? 0x20u : 0u);
    if (v2_) log_->put(0xb0u + kFirst[ch], static_cast<uint8_t>(four ? low >> 8 | rest : 0u));
    log_->put(0xb0u + main, static_cast<uint8_t>(high >> 8 | rest));
}

void Rad::slides(uint32_t ch, Effects& fx) {
    if (fx.port != 0) slide(ch, fx, fx.port, false);
    if (fx.volume != 0) {
        const int32_t v = ch_[ch].volume - fx.volume;
        set_volume(ch, v < 0 ? 0u : static_cast<uint32_t>(v));
    }
    if (fx.tone != 0) slide(ch, fx, fx.tone, true);
}

void Rad::set_volume(uint32_t ch, uint32_t volume) {
    Channel& c = ch_[ch];
    if (volume > kFullVolume) volume = kFullVolume;
    c.volume = static_cast<uint8_t>(volume);
    if (c.inst.number == 0) return;
    for (uint32_t n = 0; n < 4; ++n) {
        if ((kCarriers[c.inst.alg] >> n & 1u) == 0) continue;
        const uint32_t loud = ((op(c.inst, n, 1) & 63u) ^ 63u) * volume / kFullVolume;
        const uint32_t reg  = 0x40u + op_reg(ch, n);
        log_->put(reg, static_cast<uint8_t>((log_->get(reg) & 0xc0u) | (loud ^ 0x3fu)));
    }
}

// Сторона слайда к ноте.
void Rad::aim(const Channel& c, Effects& fx) const {
    const int32_t now = c.octave << 16 | c.freq, to = fx.tone_oct << 16 | fx.tone_freq;
    fx.tone = static_cast<int8_t>(now == to ? 0 : now > to ? -fx.tone_speed : fx.tone_speed);
}

void Rad::slide(uint32_t ch, const Effects& fx, int32_t amount, bool to_tone) {
    Channel& c              = ch_[ch];
    constexpr int32_t kSpan = kFreqHigh - kFreqLow;
    int32_t freq            = c.freq + amount;
    int32_t octave          = c.octave;
    if (freq < static_cast<int32_t>(kFreqLow)) {
        freq = octave > 0 ? freq + kSpan : static_cast<int32_t>(kFreqLow);
        if (octave > 0) --octave;
    } else if (freq > static_cast<int32_t>(kFreqHigh)) {
        freq = octave < 7 ? freq - kSpan : static_cast<int32_t>(kFreqHigh);
        if (octave < 7) ++octave;
    }
    if (to_tone) {
        const int32_t now = octave << 16 | freq, to = fx.tone_oct << 16 | fx.tone_freq;
        if (amount >= 0 ? now >= to : now <= to) {
            freq   = fx.tone_freq;
            octave = fx.tone_oct;
        }
    }
    c.freq     = static_cast<uint16_t>(freq);
    c.octave   = static_cast<uint8_t>(octave);
    auto write = [this, octave](uint32_t reg, uint32_t f) {
        log_->put(0xa0u + reg, static_cast<uint8_t>(f));
        log_->put(0xb0u + reg, static_cast<uint8_t>((f >> 8 & 3u) | static_cast<uint32_t>(octave) << 2 | (log_->get(0xb0u + reg) & 0xe0u)));
    };
    write(main_reg(ch), static_cast<uint32_t>(freq) + c.detune_a);
    if (v2_) write(kFirst[ch], static_cast<uint32_t>(freq - c.detune_b));
}

} // namespace soundsinth::chiptune
