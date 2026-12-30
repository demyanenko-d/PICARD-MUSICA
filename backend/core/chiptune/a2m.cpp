// SPDX-License-Identifier: MIT
#include "core/chiptune/a2m.h"

#include <cstring>

#include "util/le_bytes.h"
#include "core/sample_rate.h"

namespace soundsinth::chiptune {

namespace {

// Эффекты ячейки; знак трекера - в скобках, где он не цифра и не буква.
enum Fx : uint8_t {
    kNone,
    kSlideUp,
    kSlideDown,
    kToNote,
    kVibrato,
    kToNoteVolume,
    kVibratoVolume,
    kFineUp,
    kFineDown,
    kModulatorVolume,
    kVolumeSlide,
    kJump,
    kVolume,
    kBreak,
    kTempo,
    kSpeed,
    kToNoteFine, // G: частота каждый тик, громкость раз в строку
    kVibratoFine,
    kCarrierVolume,
    kWaves,
    kFineVolume,
    kRetrig,
    kTremolo,
    kTremor,
    kArpVolume,
    kArpFine,
    kMultiRetrig,
    kUpVolume,
    kDownVolume,
    kFineUpVolume,
    kFineDownVolume,
    kUpFine,
    kDownFine,
    kFineUpFine,
    kFineDownFine,
    kExtended,     // Z
    kExtended2,    // (&)
    kGlobalVolume, // (%)
    kSwapArp,      // (!)
    kSwapVibrato,  // (@)
    kForceVolume,  // (=)
    kExtended3,    // (#)
    kFourthArp,    // ($): здесь и дальше - каждый четвёртый тик
    kFourthVibrato,
    kFourthTremolo,
    kWaveTable,
    kGlobalUp,
    kGlobalDown,
    kFourthUp,
    kFourthDown,
    kArpeggio = 0x80, // в ячейке - 0 с параметром
};

// Параметры Z, на которые смотрит соседний столбец.
constexpr uint8_t kTempoSlide = 0xe7, kByModulator = 0xf6, kByCarrier = 0xf7, kFineWave = 0xfd, kFineWave2 = 0xfe, kNoRestart = 0xff;

constexpr uint32_t kOctaveNotes = 12, kTopNote = 97; // ноты 1-97
constexpr uint8_t kOff = 0x80, kRelease = 0xff, kFixed = 0x90;
constexpr uint32_t kKey = 0x2000, kFreqMask = 0x1fff; // октава - разряды 10-12
constexpr int32_t kFnumLow = 0x156, kFnumHigh = 0x2ae;
constexpr int32_t kQuiet       = 63;
constexpr uint8_t kNever       = 0xff; // счётчика нет
constexpr uint32_t kNoRegister = 0xffff;
constexpr uint32_t kMaxHertz   = 1000;
constexpr uint32_t kArpSteps   = 3;
constexpr uint32_t kWait = 0xfff, kFinished = 0xffff; // макрос ждёт отпускания, кончился
constexpr uint32_t kMacroHead = 6, kStepBytes = 15;
constexpr uint32_t kArpData = 5, kVibratoAt = 260, kVibratoData = 6;
constexpr uint32_t kDrumsFlag   = 0x40;
constexpr uint32_t kStopSeconds = 10; // строка дольше - конец песни

constexpr uint32_t frequency(uint32_t note) {
    constexpr uint16_t kFnum[kOctaveNotes] = {0x157, 0x16b, 0x181, 0x198, 0x1b0, 0x1ca, 0x1e5, 0x202, 0x220, 0x241, 0x263, 0x287};
    return note >= 8 * kOctaveNotes ? 7u << 10 | static_cast<uint32_t>(kFnumHigh) : note / kOctaveNotes << 10 | kFnum[note % kOctaveNotes];
}
constexpr uint32_t kLowest = frequency(0), kHighest = frequency(kTopNote);

// Частота, сдвинутая с переходом через октаву.
constexpr uint32_t shifted(uint32_t freq, uint32_t by, bool up) {
    const int32_t step = static_cast<int32_t>(by);
    int32_t octave = static_cast<int32_t>(freq >> 10 & 7u), fnum = static_cast<int32_t>(freq & 0x3ffu) + (up ? step : -step);
    if (up && fnum >= kFnumHigh) {
        if (octave == 7) {
            fnum = kFnumHigh;
        } else {
            ++octave;
            fnum -= kFnumHigh - kFnumLow;
        }
    } else if (!up && fnum <= kFnumLow) {
        if (octave == 0) {
            fnum = kFnumLow;
        } else {
            --octave;
            fnum += kFnumHigh - kFnumLow;
        }
    }
    return static_cast<uint32_t>((octave << 10) + fnum) & 0xffffu;
}

constexpr bool plays(uint32_t note) {
    return note >= 1 && note <= kTopNote;
}

// Затухание a поверх затухания b.
constexpr int32_t scaled(int32_t a, int32_t b) {
    return kQuiet - ((kQuiet - a) * (kQuiet - b) + kQuiet / 2) / kQuiet;
}

constexpr int32_t clip(int32_t v, int32_t low, int32_t high) {
    return v < low ? low : v > high ? high : v;
}

// Родственные эффекты: параметр 0 берёт параметр прошлого.
constexpr uint32_t family(uint32_t fx) {
    switch (fx) {
        case kArpVolume:
        case kArpFine:
            return 1;
        case kUpVolume:
        case kDownVolume:
        case kFineUpVolume:
        case kFineDownVolume:
        case kUpFine:
        case kDownFine:
        case kFineUpFine:
        case kFineDownFine:
            return 2;
        case kToNote:
            return 3;
        case kVibrato:
        case kFourthVibrato:
            return 4;
        case kTremolo:
        case kFourthTremolo:
            return 5;
        case kVibratoVolume:
        case kVibratoFine:
            return 6;
        case kToNoteVolume:
        case kToNoteFine:
            return 7;
        case kRetrig:
        case kMultiRetrig:
            return 8;
        default:
            return 0;
    }
}

constexpr bool to_note_fx(uint32_t fx) {
    return family(fx) == family(kToNote) || family(fx) == family(kToNoteFine);
}
constexpr bool vibrato_fx(uint32_t fx) {
    return family(fx) == family(kVibrato) || family(fx) == family(kVibratoFine);
}
constexpr bool arpeggio_fx(uint32_t fx) {
    return fx == kArpeggio || fx == kFourthArp || family(fx) == family(kArpFine);
}

// Разовые: вытесняют из столбца общий слайд.
constexpr bool instant(uint32_t fx) {
    return fx == kModulatorVolume || (fx >= kJump && fx <= kSpeed) || fx == kCarrierVolume || fx == kWaves || fx == kGlobalVolume || fx == kForceVolume;
}

// Регистры дорожек без ударных; ударные - ниже.
constexpr uint8_t kChannel[18]    = {3, 0, 4, 1, 5, 2, 6, 7, 8, 3, 0, 4, 1, 5, 2, 6, 7, 8};
constexpr uint8_t kModulator[9]   = {0, 1, 2, 8, 9, 10, 16, 17, 18}; // несущая - через 3
constexpr uint8_t kDrumChannel[5] = {6, 7, 8, 8, 7}, kDrumOperator[5] = {0x10, 0x14, 0x12, 0x15, 0x11};

// Канал дорожки, банк OPL3 - разряд 8.
constexpr uint32_t channel_of(uint32_t t, bool drums) {
    if (drums && t >= 15) return kDrumChannel[t - 15u];
    if (t >= 18) return kNoRegister;
    return kChannel[t] | (t >= 9 || (drums && t >= 6) ? 0x100u : 0u);
}
constexpr uint32_t operator_of(uint32_t t, uint32_t op, bool drums) {
    if (drums && t >= 15) return op == 0 ? kDrumOperator[t - 15u] : t == 15 ? 0x13u : kNoRegister;
    if (t >= 18) return kNoRegister;
    const uint32_t channel = channel_of(t, drums);
    return (channel & 0x100u) + kModulator[channel & 15u] + op * 3u;
}

// Пары дорожек с четырьмя операторами: первая - 0, 2, 4, 9, 11, 13.
constexpr bool first_of_pair(uint32_t t) {
    return t < 6 ? t % 2u == 0 : t % 2u != 0;
}
constexpr uint32_t partner(uint32_t t) {
    return first_of_pair(t) ? t + 1u : t - 1u;
}

// Столбцы макроса: байт инструмента и разряды.
constexpr struct {
    uint8_t at, mask;
} kColumn[26]                      = {{4, 0xf0}, {4, 0x0f}, {6, 0xf0}, {6, 0x0f}, {8, 0x07}, {2, 0x3f}, {2, 0xc0},  {0, 0x0f}, {0, 0x80},
                                      {0, 0x40}, {0, 0x10}, {0, 0x20}, {5, 0xf0}, {5, 0x0f}, {7, 0xf0}, {7, 0x0f},  {9, 0x07}, {3, 0x3f},
                                      {3, 0xc0}, {1, 0x0f}, {1, 0x80}, {1, 0x40}, {1, 0x10}, {1, 0x20}, {10, 0x01}, {10, 0x0e}};
constexpr uint32_t kModulatorLevel = 5, kCarrierLevel = 17, kFeedback = 25, kFreqColumn = 26, kPanColumn = 27;
constexpr uint32_t kModulatorWave = 4, kCarrierWave = 16;
constexpr uint32_t kEnvelopeColumns = 0xf00f;

} // namespace

const uint8_t* A2m::instrument(uint32_t n) const {
    static constexpr uint8_t kBlank[kInstrument] = {};
    return n - 1u < insts_ ? insts_at_ + (n - 1u) * inst_bytes_ : kBlank;
}

bool A2m::blank(uint32_t n) const {
    const uint8_t* const p = instrument(n);
    for (uint32_t i = 0; i < inst_bytes_; ++i) {
        if (p[i] != 0) return false;
    }
    return true;
}

bool A2m::paired(uint32_t t) const {
    if (t >= 15 || (t >= 6 && t < 9)) return false;
    return (pairs_ >> (t < 6 ? t / 2u : (t - 3u) / 2u) & 1u) != 0;
}

uint32_t A2m::period() const {
    const uint32_t hertz = tempo_ * speedup_ < kMaxHertz ? tempo_ * speedup_ : kMaxHertz / tempo_ * tempo_;
    return static_cast<uint32_t>((static_cast<uint64_t>(kSampleRateHz) << 16) / hertz);
}

// Регистры.

void A2m::put(uint32_t base, uint32_t offset, uint32_t v) {
    if (offset != kNoRegister) log_->put(base + offset, static_cast<uint8_t>(v));
}

// Частота пары - в канале второй дорожки.
void A2m::write_freq(uint32_t t, uint32_t freq) {
    const uint16_t v = static_cast<uint16_t>((ch_[t].freq & ~kFreqMask) | (freq & kFreqMask));
    ch_[t].freq      = v;
    if (paired(t)) {
        ch_[partner(t)].freq = v;
        if (first_of_pair(t)) ++t;
    }
    const uint32_t channel = channel_of(t, drums_);
    put(0xa0, channel, v & 0xffu);
    put(0xb0, channel, v >> 8);
}

// Новая частота - макрос вибрато с начала от неё.
void A2m::set_freq(uint32_t t, uint32_t freq) {
    write_freq(t, freq);
    auto restart = [&](Macro& m) {
        m.vib_count = 1;
        m.vib_pos   = 0;
        m.vib_freq  = static_cast<uint16_t>(freq);
    };
    restart(ch_[t].macro);
    if (paired(t)) restart(ch_[partner(t)].macro);
}

void A2m::write_envelope(uint32_t t, uint32_t op) {
    const Track& c           = ch_[t];
    const uint32_t operator_ = operator_of(t, op, drums_);
    put(0x60, operator_, c.fm[4u + op]);
    put(0x80, operator_, c.fm[6u + op]);
    put(0xe0, operator_, c.fm[8u + op]);
}

void A2m::write_voice(uint32_t t) {
    static constexpr uint8_t kPan[4] = {0x30, 0x10, 0x20, 0x30};
    const Track& c                   = ch_[t];
    put(0x20, operator_of(t, 0, drums_), c.fm[0]);
    put(0x20, operator_of(t, 1, drums_), c.fm[1]);
    put(0xc0, channel_of(t, drums_), c.fm[10] | kPan[c.pan & 3u]);
    set_volume(t, c.fm[2] & kQuiet, c.fm[3] & kQuiet);
}

void A2m::key_cut(uint32_t t) {
    put(0xb0, channel_of(paired(t) && first_of_pair(t) ? t + 1u : t, drums_), 0);
}

void A2m::key_off(uint32_t t) {
    Track& c = ch_[t];
    c.freq   = static_cast<uint16_t>(c.freq & ~kKey);
    set_freq(t, c.freq);
    c.note |= kOff;
}

// Нота смолкает сразу; инструмент дорожки - заново.
void A2m::silence(uint32_t t) {
    Track& c = ch_[t];
    std::memset(c.fm + 4, 0, 6);
    key_cut(t);
    for (uint32_t op = 0; op < 2; ++op) {
        const uint32_t operator_ = operator_of(t, op, drums_);
        put(0x40, operator_, kQuiet);
        put(0x60, operator_, 0xff);
        put(0x80, operator_, 0xff);
    }
    key_off(t);
    c.ins   = 0;
    c.reset = true;
}

// Громкость: затухание, как в регистре.

void A2m::set_volume(uint32_t t, int32_t mod, int32_t car, bool pair) {
    Track& c                  = ch_[t];
    const uint8_t* const inst = instrument(c.voice);
    auto level                = [&](uint32_t op, int32_t v, bool sounds) {
        uint8_t& own = c.fm[2u + op];
        own          = static_cast<uint8_t>((own & 0xc0u) | static_cast<uint32_t>(v));
        if (sounds) {
            if (scaled_ || pair) v = scaled(inst[2u + op] & kQuiet, v);
            v = scaled(v, kQuiet - volume_);
        }
        put(0x40, operator_of(t, op, drums_), (own & 0xc0u) | static_cast<uint32_t>(v));
        return static_cast<uint8_t>(kQuiet - v);
    };
    if (mod != kKeep) c.mod_loud = level(0, mod, pair || (inst[10] & 1u) != 0 || single(t));
    if (car != kKeep) c.car_loud = level(1, car, true);
}

// Пара: одна громкость всем слышимым операторам; kKeep - каждому своя.
void A2m::set_pair_volume(uint32_t t, int32_t volume) {
    const uint32_t a = first_of_pair(t) ? t : t - 1u, b = a + 1u;
    auto own         = [&](uint32_t of, uint32_t op) { return volume != kKeep ? volume : ch_[of].fm[2u + op] & kQuiet; };
    const bool sum_a = connection(sounding(a)) != 0, sum_b = connection(sounding(b)) != 0;
    set_volume(a, sum_a && sum_b ? own(a, 0) : kKeep, own(a, 1), true);
    set_volume(b, sum_b ? own(b, 0) : kKeep, sum_a && !sum_b ? own(b, 1) : kKeep, true);
}

void A2m::instrument_volume(uint32_t t) {
    const uint8_t* const p = instrument(ch_[t].voice);
    const bool own         = !scaled_; // со scaled_ громкость инструмента прибавит set_volume
    set_volume(t, own || (p[10] & 1u) == 0 ? p[2] & kQuiet : 0, own ? p[3] & kQuiet : 0);
}

// Эффекты C и = (force): громкость val.
void A2m::command_volume(uint32_t t, uint32_t val, bool force) {
    const uint32_t n     = ch_[t].voice;
    const int32_t volume = clip(kQuiet - static_cast<int32_t>(val), 0, kQuiet);
    if (blank(n)) return;
    if (!force && joined(t)) return set_pair_volume(t, volume);
    if (single(t)) return set_volume(t, volume, kKeep);
    if (connection(n) != 0) return set_volume(t, volume, volume);
    set_volume(t, force ? scaled(instrument(n)[2] & kQuiet, volume) : kKeep, volume);
}

void A2m::global_volume(int32_t volume) {
    volume_ = static_cast<uint8_t>(clip(volume, 0, kQuiet));
    for (uint32_t t = 0; t < tracks_; ++t) {
        const Track& c = ch_[t];
        if (joined(t)) {
            set_pair_volume(t, kKeep);
        } else if ((c.mod_loud | c.car_loud) != 0) {
            set_volume(t, connection(c.voice) != 0 ? c.fm[2] & kQuiet : kKeep, c.fm[3] & kQuiet);
        }
    }
}

// При замке пика громче инструмента peak не станет.
void A2m::slide_operator(uint32_t t, uint32_t op, bool louder, int32_t by, uint32_t peak) {
    const Track& c      = ch_[t];
    const int32_t now   = c.fm[2u + op] & kQuiet;
    const int32_t limit = c.peak_lock ? instrument(peak)[2u + op] & kQuiet : 0;
    const int32_t v     = louder ? (now - by > limit ? now - by : limit) : (now + by < kQuiet ? now + by : kQuiet);
    set_volume(t, op == 0 ? v : kKeep, op == 0 ? kKeep : v);
}

void A2m::slide_volume(uint32_t t, bool louder, int32_t by) {
    const Track& c = ch_[t];
    if (joined(t) && c.slide_type == 0) {
        const uint32_t a = first_of_pair(t) ? t : t - 1u, b = a + 1u;
        const bool sum_a = connection(sounding(a)) != 0, sum_b = connection(sounding(b)) != 0;
        slide_operator(a, 1, louder, by, sounding(a));
        if (sum_a && sum_b) slide_operator(a, 0, louder, by, sounding(a));
        if (sum_b) slide_operator(b, 0, louder, by, sounding(b));
        if (sum_a && !sum_b) slide_operator(b, 1, louder, by, sounding(b));
        return;
    }
    const uint32_t peak = joined(t) ? 0u : c.ins;
    const bool both     = connection(c.voice) != 0 || single(t);
    if (c.slide_type != 2) slide_operator(t, 1, louder, by, peak);
    if (c.slide_type == 2 || c.slide_type == 3 || (c.slide_type == 0 && both)) slide_operator(t, 0, louder, by, peak);
}

// Половины параметра: старшая - громче, без неё младшая - тише.
void A2m::slide_by(uint32_t t, uint32_t val) {
    const int32_t up = static_cast<int32_t>(val >> 4), down = static_cast<int32_t>(val & 15u);
    if (val != 0) slide_volume(t, up != 0, up != 0 ? up : down);
}

int32_t A2m::loudness(uint32_t t) const {
    const Track& c    = ch_[t];
    const int32_t car = c.fm[3] & kQuiet;
    return kQuiet - (connection(c.voice) == 0 ? car : ((c.fm[2] & kQuiet) + car + 1) / 2);
}

// Частота.

void A2m::slide_freq(uint32_t t, uint32_t by, bool up, uint32_t limit) {
    const uint32_t freq = ch_[t].freq & kFreqMask;
    if (freq == 0) return;
    const uint32_t to = shifted(freq, by, up);
    set_freq(t, (to < limit) == up ? to : limit);
}

void A2m::slide_up(uint32_t t, uint32_t by) {
    slide_freq(t, by, true, kHighest);
}

void A2m::slide_down(uint32_t t, uint32_t by) {
    slide_freq(t, by, false, kLowest);
}

void A2m::to_note(uint32_t t, const Slot& s) {
    const uint32_t freq = ch_[t].freq & kFreqMask;
    if (freq != s.to_freq) slide_freq(t, s.to_speed, freq < s.to_freq, s.to_freq);
}

void A2m::arpeggio(uint32_t t, Slot& s) {
    const uint32_t up = s.arp_state == 0 ? 0u : s.arp_up[s.arp_state - 1u];
    s.arp_state       = static_cast<uint8_t>((s.arp_state + 1u) % kArpSteps);
    set_freq(t, static_cast<uint32_t>(static_cast<int32_t>(frequency(s.arp_note - 1u + up)) + fine_tune(ch_[t].ins)));
}

// Следующий сдвиг; up - вторая половина волны. Таблица - эффектом `:
// 0 - синус, до 239 - треугольник высотой wave_, дальше - длиной 32-256.
uint32_t A2m::wave(Wave& w, bool& up) const {
    static constexpr uint8_t kSine[17] = {0, 24, 49, 74, 97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253, 255};
    constexpr uint32_t kFirstLong      = 240;
    const uint32_t half                = wave_ < kFirstLong ? 16u : 16u << (wave_ - kFirstLong) / 4u;
    w.pos                              = static_cast<uint8_t>(w.pos + w.speed * wave_speed_);
    up                                 = (w.pos & 2u * half) != 0;
    const uint32_t at = w.pos & (2u * half - 1u), rise = at <= half ? at : 2u * half - at;
    const uint32_t height = wave_ == 0 ? kSine[rise] : wave_ < kFirstLong ? (rise * wave_ + 8u) / 16u : rise != 0 ? rise * (256u / half) - 1u : 0u;
    return w.depth * height >> 7;
}

void A2m::vibrato(uint32_t t, Slot& s) {
    const uint16_t freq = ch_[t].freq;
    bool up             = false;
    const uint32_t by   = wave(s.vibrato, up);
    slide_freq(t, by, up, up ? kHighest : kLowest);
    ch_[t].freq = freq;
}

void A2m::tremolo(uint32_t t, uint32_t column) {
    Track& c          = ch_[t];
    Wave& w           = c.slot[column].tremolo;
    const uint8_t mod = c.fm[2], car = c.fm[3];
    bool up          = false;
    const int32_t by = static_cast<int32_t>(wave(w, up));
    if (column == 1) up = w.pos != 0; // второй столбец трекер ведёт так
    slide_volume(t, up, by);
    c.fm[2] = mod;
    c.fm[3] = car;
}

// Параметр: x тиков звука, y тиков тишины.
void A2m::tremor(uint32_t t, Slot& s) {
    if (s.tremor >= 0) {
        if (s.tremor + 1 <= s.now.val >> 4) {
            ++s.tremor;
        } else {
            slide_volume(t, false, kQuiet);
            s.tremor = -1;
        }
    } else if (s.tremor - 1 >= -(s.now.val & 15)) {
        --s.tremor;
    } else {
        set_volume(t, s.tremor_mod, s.tremor_car);
        s.tremor = 1;
    }
}

// Нота заново каждые every тиков; volume - изменение громкости у Q.
void A2m::retrigger(uint32_t t, Slot& s, uint32_t every, uint32_t volume) {
    if (s.retrig < every) {
        ++s.retrig;
        return;
    }
    const int32_t now = loudness(t);
    int32_t by        = 0;
    switch (volume) {
        case 0:
        case 8:
            break;
        case 6:
            by = now - now * 2 / 3;
            break;
        case 7:
            by = now - now / 2;
            break;
        case 14:
            by = now * 3 / 2 - now;
            break;
        case 15:
            by = now;
            break;
        default:
            by = 1 << ((volume & 7u) - 1u);
            break;
    }
    if (volume % 8u != 0) slide_volume(t, volume > 8, by);
    s.retrig       = 0;
    const Track& c = ch_[t];
    strike(t, c.note, c.ins, true, true);
}

// Инструмент и нота.

void A2m::set_instrument(uint32_t t, uint32_t n) {
    if (n == 0) return;
    Track& c               = ch_[t];
    const uint8_t* const p = instrument(n);
    if (blank(n)) silence(t);
    const bool changed = n != c.ins || c.reset;
    c.voice            = static_cast<uint8_t>(n);
    if (changed) {
        std::memcpy(c.fm, p, kFmBytes);
        c.fm[8]  &= 7u;
        c.fm[9]  &= 7u;
        c.fm[10] &= 15u;
        c.pan     = c.pan_lock ? locks_[t] & 3u : p[11] & 3u;
        write_envelope(t, 0);
        write_envelope(t, 1);
        if (!c.reset) c.loop_after_release = false;
        c.reset             = false;
        const uint32_t note = c.note & ~kOff;
        start_macros(t, plays(note) ? note : 0u, n, c.freq);
        c.ins = static_cast<uint8_t>(n);
    }
    if (changed || !c.volume_lock) instrument_volume(t);
    if (changed) write_voice(t);
}

void A2m::start_macros(uint32_t t, uint32_t note, uint32_t ins, uint32_t freq) {
    const uint8_t* const m = macro(ins);
    const uint32_t vibrato = m != nullptr ? m[5] : 0u;
    const uint8_t* const v = table(vibrato);
    Macro& to              = ch_[t].macro;
    to                     = {};
    to.ins                 = static_cast<uint8_t>(ins);
    to.arp_count           = 1;
    to.arp_table           = m != nullptr ? m[4] : uint8_t{0};
    to.arp_note            = static_cast<uint8_t>(note);
    to.vib_count           = 1;
    to.vib_table           = static_cast<uint8_t>(vibrato);
    to.vib_freq            = static_cast<uint16_t>(freq);
    to.vib_delay           = v != nullptr && v[kVibratoAt] != 0 ? v[kVibratoAt + 2u] : uint8_t{0};
    ch_[t].parked_freq     = 0;
}

// note 0 - только подстройка частоты строки. macros - макросы инструмента
// ins с начала, envelope - нажать клавишу заново.
void A2m::strike(uint32_t t, uint32_t note, uint32_t ins, bool macros, bool envelope) {
    Track& c = ch_[t];
    if (note == 0 && c.tune == 0) return;
    int32_t freq = c.freq;
    if (plays(note)) {
        freq = static_cast<int32_t>(frequency(note - 1u)) + fine_tune(ins);
        if (envelope) key_cut(t);
        c.freq = static_cast<uint16_t>(c.freq | kKey);
    }
    freq += c.tune;
    set_freq(t, static_cast<uint32_t>(freq));
    if (note == 0) return;
    c.note = static_cast<uint8_t>(note);
    if (t != 0 && paired(t)) ch_[t - 1u].note = c.note;
    if (!macros) return;
    if (c.cmd[0].is(kExtended, kNoRestart) || c.cmd[1].is(kExtended, kNoRestart)) {
        c.macro.arp_note = c.note;
    } else {
        start_macros(t, note, ins, static_cast<uint32_t>(freq));
    }
}

void A2m::set_column(Track& c, uint32_t column, uint32_t v) {
    const auto& to    = kColumn[column];
    const uint32_t up = v * (to.mask & (0u - to.mask)); // к младшему разряду маски
    c.fm[to.at]       = static_cast<uint8_t>((c.fm[to.at] & ~to.mask) | (up & to.mask));
}

// Строка.

bool A2m::outside_loops(uint32_t t) const {
    for (uint32_t i = 0; i < t; ++i) {
        const uint8_t left = loops_left_[i * kMaxRows + row_];
        if (left != 0 && left != kNever) return false;
    }
    return true;
}

void A2m::row() {
    Event e[kTracks];
    for (uint32_t t = 0; t < tracks_; ++t) {
        e[t] = order_[order_at_] < patterns_ ? events_[(order_[order_at_] * tracks_ + t) * rows_ + row_] : Event{};
        prepare(t, e[t]);
    }
    for (uint32_t column = 0; column < 2; ++column) {
        for (uint32_t t = 0; t < tracks_; ++t) {
            command(t, column, e[t]);
            Slot& s = ch_[t].slot[column];
            if (!e[t].cmd[column].any() && !s.global.any()) s.now = {};
        }
    }
    for (uint32_t t = 0; t < tracks_; ++t) {
        note(t, e[t]);
        swap_table(t, e[t].cmd[0], e[t].cmd[1]);
        swap_table(t, e[t].cmd[1], e[t].cmd[0]);
        once_a_row(t, 0);
        once_a_row(t, 1);
    }
}

// Ячейка до эффектов: инструмент и конец эффектов прошлых строк.
void A2m::prepare(uint32_t t, Event& e) {
    Track& c = ch_[t];
    for (Slot& s : c.slot) {
        if (s.now.any()) s.last = s.now;
        s.now = s.global.any() ? s.global : Command{kNone, s.now.val};
    }
    c.tune = 0;
    if (e.note == kRelease) {
        e.note = c.note | kOff;
    } else if (e.note > kFixed && e.note <= kFixed + kTopNote) {
        e.note = static_cast<uint8_t>(e.note - kFixed);
    }
    for (Command& cmd : e.cmd) {
        if (cmd.fx == kNone && cmd.val != 0) cmd.fx = kArpeggio;
    }
    if (e.note != 0 || e.ins != 0 || e.cmd[0].any() || e.cmd[1].any()) std::memcpy(c.cmd, e.cmd, sizeof(c.cmd));
    set_instrument(t, e.ins);

    for (uint32_t i = 0; i < 2; ++i) {
        Slot& s           = c.slot[i];
        const uint32_t fx = e.cmd[i].fx;
        if (!vibrato_fx(fx)) s.vibrato = {};
        if (family(fx) != family(kRetrig)) s.retrig = 0;
        if (family(fx) != family(kTremolo)) s.tremolo = {};
        if (fx != kArpeggio && fx != kFourthArp && s.arp_note != 0 && s.arp_state != 1) {
            s.arp_state = 1;
            set_freq(t, static_cast<uint32_t>(static_cast<int32_t>(frequency(s.arp_note - 1u)) + fine_tune(c.ins)));
        }
    }
    for (uint32_t i = 0; i < 2; ++i) {
        global_slide(t, i, e);
    }
    for (uint32_t i = 0; i < 2; ++i) {
        Slot& s = c.slot[i];
        if (s.tremor == 0 || e.cmd[i].fx == kTremor) continue;
        s.tremor = 0;
        set_volume(t, s.tremor_mod, s.tremor_car);
    }
}

// Слайд частоты этой дорожки и всех следующих. Слайда темпа (ZE7) нет.
void A2m::global_slide(uint32_t t, uint32_t column, const Event& e) {
    const Command cmd = e.cmd[column], other = e.cmd[column ^ 1u];
    if ((cmd.fx != kGlobalUp && cmd.fx != kGlobalDown) || other.is(kExtended, kTempoSlide)) return;
    const bool up = cmd.fx == kGlobalUp;
    Command slide{static_cast<uint8_t>(up ? kSlideUp : kSlideDown), cmd.val};
    if (other.is(kExtended, kFineWave)) slide.fx = up ? kFineUp : kFineDown;
    if (other.is(kExtended, kFineWave2)) slide.fx = up ? kFourthUp : kFourthDown;
    ch_[t].slot[column].now = slide;
    for (; t < tracks_; ++t) {
        ch_[t].slot[column].slide  = cmd.val;
        ch_[t].slot[column].global = slide;
    }
}

void A2m::command(uint32_t t, uint32_t column, const Event& e) {
    Track& c          = ch_[t];
    Slot& s           = c.slot[column];
    const Command cmd = e.cmd[column], other = e.cmd[column ^ 1u];
    const int32_t volume = clip(kQuiet - cmd.val, 0, kQuiet);
    // Параметр 0 - параметр прошлого эффекта того же рода.
    const uint8_t kept = family(cmd.fx) != 0 && family(cmd.fx) == family(s.last.fx) ? s.last.val : uint8_t{0};
    const Command full{cmd.fx, cmd.val != 0 ? cmd.val : kept};
    if (instant(cmd.fx)) s.now.fx = kNone;
    switch (cmd.fx) {
        case kArpeggio:
        case kFourthArp:
        case kArpVolume:
        case kArpFine:
            s.now = full;
            start_arpeggio(t, column, e);
            break;
        case kSlideUp:
        case kSlideDown:
        case kFineUp:
        case kFineDown:
            s.now   = cmd;
            s.slide = cmd.val;
            break;
        case kToNote:
            if (!plays(e.note) && s.last.fx != kToNote) break;
            s.now = full;
            start_to_note(t, s, e);
            break;
        case kUpVolume:
        case kDownVolume:
        case kFineUpVolume:
        case kFineDownVolume:
        case kUpFine:
        case kDownFine:
        case kFineUpFine:
        case kFineDownFine:
        case kToNoteVolume:
        case kToNoteFine:
            s.now = full;
            break;
        case kVibrato:
        case kFourthVibrato:
            s.vibrato.speed = full.val >> 4;
            s.vibrato.depth = full.val & 15u;
            [[fallthrough]];
        case kVibratoVolume:
        case kVibratoFine:
            s.now = full;
            if (other.is(kExtended, kFineWave)) s.vibrato.fine = true;
            break;
        case kTremolo:
        case kFourthTremolo:
            s.now           = full;
            s.tremolo.speed = full.val >> 4;
            s.tremolo.depth = full.val & 15u;
            if (other.is(kExtended, kFineWave2)) s.tremolo.fine = true;
            break;
        case kVolumeSlide:
        case kFineVolume:
            s.now = cmd;
            break;
        case kCarrierVolume:
            set_volume(t, kKeep, volume);
            break;
        case kModulatorVolume:
            set_volume(t, volume, kKeep);
            break;
        case kVolume:
        case kForceVolume:
            command_volume(t, cmd.val, cmd.fx == kForceVolume);
            break;
        case kGlobalVolume:
            global_volume(cmd.val);
            break;
        case kJump:
        case kBreak:
            if (!outside_loops(t)) break;
            move_    = cmd.fx == kJump ? Move::Jump : Move::Break;
            move_to_ = cmd.fx == kJump || cmd.val < rows_ ? cmd.val : rows_ - 1u;
            break;
        case kSpeed:
            speed_ = cmd.val;
            break;
        case kTempo:
            if (cmd.val != 0) tempo_ = cmd.val;
            break;
        case kWaves:
            if (cmd.val >> 4 < 8) {
                set_column(c, kCarrierWave, cmd.val >> 4);
                write_envelope(t, 1);
            }
            if ((cmd.val & 15u) < 8) {
                set_column(c, kModulatorWave, cmd.val);
                write_envelope(t, 0);
            }
            break;
        case kRetrig:
        case kMultiRetrig:
            if ((cmd.fx == kRetrig ? cmd.val : cmd.val >> 4) == 0) break;
            if (family(s.last.fx) != family(kRetrig)) s.retrig = 1;
            s.now = cmd;
            break;
        case kTremor:
            if (cmd.val == 0) break;
            if (s.last.fx != kTremor) {
                s.tremor     = 0;
                s.tremor_mod = c.fm[2] & kQuiet;
                s.tremor_car = c.fm[3] & kQuiet;
            }
            s.now = cmd;
            break;
        case kExtended:
            extended(t, cmd.val, other);
            break;
        case kExtended2:
            extended2(t, s, cmd.val);
            break;
        case kExtended3: {
            static constexpr uint8_t kColumns3[13] = {24, 7, 6, 8, 9, 10, 11, 19, 18, 20, 21, 22, 23};
            if (cmd.val >> 4 >= sizeof(kColumns3)) break;
            set_column(c, kColumns3[cmd.val >> 4], cmd.val & 15u);
            write_voice(t);
            break;
        }
        default:
            break;
    }
}

void A2m::start_arpeggio(uint32_t t, uint32_t column, const Event& e) {
    Slot& s            = ch_[t].slot[column];
    const uint32_t own = e.note & ~kOff, held = ch_[t].note & ~kOff;
    const uint32_t note = plays(own) ? own : held;
    if (!plays(note)) {
        s.now = {};
        return;
    }
    if (plays(own) || !arpeggio_fx(s.last.fx)) s.arp_state = 0;
    s.arp_note = static_cast<uint8_t>(note);
    if (family(s.now.fx) != 0) return; // O и P - с прежними полутонами
    s.arp_up[0] = s.now.val >> 4;
    s.arp_up[1] = s.now.val & 15u;
}

void A2m::start_to_note(uint32_t t, Slot& s, const Event& e) {
    s.to_speed = s.now.val;
    if (plays(e.note)) s.to_freq = static_cast<uint16_t>(static_cast<int32_t>(frequency(e.note - 1u)) + fine_tune(ch_[t].ins));
}

// Эффект Z.
void A2m::extended(uint32_t t, uint32_t val, Command other) {
    Track& c         = ch_[t];
    const uint32_t y = val & 15u;
    switch (val >> 4) {
        case 0:
        case 1: {
            const uint32_t bit = 0x80u >> (val >> 4); // глубина тремоло и вибрато
            if (y > 1) break;
            depths_ = static_cast<uint8_t>(y != 0 ? depths_ | bit : depths_ & ~bit);
            put(0xbd, 0, depths_);
            break;
        }
        case 2:
        case 3:
        case 4:
        case 5:
            set_column(c, (val >> 4) - 2u, y);
            write_envelope(t, 0);
            break;
        case 6:
        case 7:
        case 8:
        case 9:
            set_column(c, (val >> 4) + 6u, y);
            write_envelope(t, 1);
            break;
        case 10:
            set_column(c, kFeedback, y);
            write_voice(t);
            break;
        case 11:
            c.pan = static_cast<uint8_t>(y);
            write_voice(t);
            break;
        case 12:
        case 13:
            loop(t, val);
            break;
        case 14:
            switch (y) {
                case 0:
                case 1:
                    c.loop_after_release = y != 0;
                    break;
                case 2:
                case 3:
                    c.restart_on_slide = y != 2;
                    break;
                case 4:
                    key_cut(t);
                    write_freq(t, c.freq);
                    break;
                case 5:
                case 6:
                    if (paired(t)) c.pair_lock = ch_[partner(t)].pair_lock = y == 6;
                    break;
                default:
                    break;
            }
            break;
        default:
            switch (y) {
                case 0:
                    silence(t);
                    break;
                case 1:
                    instrument_volume(t);
                    break;
                case 2:
                case 3:
                    c.volume_lock = y == 2;
                    break;
                case 4:
                case 5:
                    c.peak_lock = y == 4;
                    break;
                case 6:
                    c.slide_type = other.is(kExtended, kByCarrier) ? 3 : 2;
                    break;
                case 7:
                    c.slide_type = other.is(kExtended, kByModulator) ? 3 : 1;
                    break;
                case 8:
                    c.slide_type = 0;
                    break;
                case 9:
                case 10:
                    c.pan_lock = y == 9;
                    break;
                case 11:
                    set_freq(t, c.freq);
                    break;
                case 12:
                    if (joined(t)) {
                        set_pair_volume(t, kKeep);
                    } else if (!paired(t)) {
                        set_volume(t, c.fm[2] & kQuiet, c.fm[3] & kQuiet);
                    }
                    break;
                default:
                    break;
            }
            break;
    }
}

// Петля дорожки: ZC и ZD (повторная).
void A2m::loop(uint32_t t, uint32_t val) {
    Track& c = ch_[t];
    if ((val & 15u) == 0) {
        c.loop_row = static_cast<uint8_t>(row_);
        return;
    }
    if (c.loop_row == kNever) return;
    uint8_t& left = loops_left_[t * kMaxRows + row_];
    if (left == kNever) left = val & 15u;
    if (left != 0) {
        move_    = Move::Loop;
        move_to_ = t;
    } else if (val >> 4 == 13) {
        left = kNever;
    }
}

// Эффект &.
void A2m::extended2(uint32_t t, Slot& s, uint32_t val) {
    Track& c         = ch_[t];
    const uint32_t y = val & 15u;
    const uint32_t x = val >> 4;
    switch (x) {
        case 0:
        case 1:
            delay_ = x == 0 ? y : y * speed_;
            if (delay_ == 0) delay_ = 1;
            break;
        case 4:
            c.tune = static_cast<int8_t>(c.tune + static_cast<int32_t>(y));
            break;
        case 5:
            c.tune = static_cast<int8_t>(c.tune - static_cast<int32_t>(y));
            break;
        default:
            s.now = {kExtended2, static_cast<uint8_t>(val)};
            if (x == 2) c.delay = static_cast<uint8_t>(y);
            if (x == 3) c.cut = static_cast<uint8_t>(y);
            break;
    }
}

void A2m::note(uint32_t t, const Event& e) {
    Track& c = ch_[t];
    if (e.note == 0) return strike(t, 0, c.voice, true, true);
    if ((e.note & kOff) != 0) return key_off(t);
    const bool slides = to_note_fx(e.cmd[0].fx) || to_note_fx(e.cmd[1].fx);
    auto waits        = [](Command cmd) { return cmd.fx == kExtended2 && cmd.val >> 4 == 2; };
    auto swaps        = [](Command cmd, Command other) { return (cmd.fx == kSwapArp || cmd.fx == kSwapVibrato) && other.is(kExtended, kNoRestart); };
    if (!slides && !waits(e.cmd[0]) && !waits(e.cmd[1])) {
        strike(t, e.note, c.voice, true, !swaps(e.cmd[0], e.cmd[1]) && !swaps(e.cmd[1], e.cmd[0]));
    } else if (slides && (c.note & kOff) != 0) {
        strike(t, c.note & ~kOff, c.voice, false, true);
    } else if (slides && c.restart_on_slide) {
        strike(t, e.note, e.ins, false, true);
    } else {
        c.note = e.note;
    }
}

// Эффекты !, @ и `; с ZFF в соседнем столбце макрос не начинается заново.
void A2m::swap_table(uint32_t t, Command cmd, Command other) {
    Macro& m               = ch_[t].macro;
    const bool goes_on     = other.is(kExtended, kNoRestart);
    const uint8_t* const p = table(cmd.val);
    if (cmd.fx == kSwapArp) {
        m.arp_table = cmd.val;
        if (goes_on) {
            const uint16_t length = p != nullptr ? p[0] : uint8_t{0};
            if (m.arp_pos > length) m.arp_pos = length;
        } else {
            m.arp_count = 1;
            m.arp_pos   = 0;
            m.arp_note  = ch_[t].note;
        }
    } else if (cmd.fx == kSwapVibrato) {
        if (goes_on) {
            const uint16_t length = p != nullptr ? p[kVibratoAt] : uint8_t{0};
            if (m.vib_pos > length) m.vib_pos = length;
        } else {
            const uint8_t* const was = table(m.vib_table); // задержка - прежней таблицы
            m.vib_count              = 1;
            m.vib_pos                = 0;
            m.vib_delay              = was != nullptr && was[kVibratoAt] != 0 ? was[kVibratoAt + 2u] : uint8_t{0};
        }
        m.vib_table = cmd.val;
    } else if (cmd.fx == kWaveTable) {
        wave_ = cmd.val;
        if (wave_ >= 240) wave_speed_ = static_cast<uint8_t>(wave_ % 4u + 1u);
    }
}

// Эффекты между строками.

void A2m::each_tick(uint32_t t, uint32_t column) {
    Track& c           = ch_[t];
    Slot& s            = c.slot[column];
    const uint32_t val = s.now.val;
    switch (s.now.fx) {
        case kArpeggio:
            if (val != 0) arpeggio(t, s);
            break;
        case kArpVolume:
            slide_by(t, val);
            [[fallthrough]];
        case kArpFine:
            arpeggio(t, s);
            break;
        case kSlideUp:
            slide_up(t, s.now.val);
            break;
        case kSlideDown:
            slide_down(t, s.now.val);
            break;
        case kUpVolume:
        case kUpFine:
            slide_up(t, s.slide);
            break;
        case kDownVolume:
        case kDownFine:
            slide_down(t, s.slide);
            break;
        case kToNoteVolume:
            slide_by(t, val);
            [[fallthrough]];
        case kToNote:
        case kToNoteFine:
            to_note(t, s);
            break;
        case kVibratoVolume:
            slide_by(t, val);
            [[fallthrough]];
        case kVibrato:
        case kVibratoFine:
            if (!s.vibrato.fine) vibrato(t, s);
            break;
        case kTremolo:
            if (!s.tremolo.fine) tremolo(t, column);
            break;
        case kVolumeSlide:
        case kFineUpVolume:
        case kFineDownVolume:
            slide_by(t, val);
            break;
        case kRetrig:
            retrigger(t, s, val, 0);
            break;
        case kMultiRetrig:
            retrigger(t, s, val >> 4, val & 15u);
            break;
        case kTremor:
            tremor(t, s);
            break;
        case kExtended2:
            switch (val >> 4) {
                case 2:
                    if (c.delay == 0) strike(t, c.note, c.ins, true, true);
                    if (c.delay != kNever) --c.delay;
                    break;
                case 3:
                    if (c.cut == 0) key_off(t);
                    if (c.cut != kNever) --c.cut;
                    break;
                case 6:
                    global_volume(volume_ + static_cast<int32_t>(val & 15u));
                    break;
                case 7:
                    global_volume(volume_ - static_cast<int32_t>(val & 15u));
                    break;
                default:
                    break;
            }
            break;
        default:
            break;
    }
    if (s.now.fx == kUpVolume || s.now.fx == kDownVolume) slide_by(t, val);
}

void A2m::once_a_row(uint32_t t, uint32_t column) {
    Slot& s            = ch_[t].slot[column];
    const uint32_t val = s.now.val;
    switch (s.now.fx) {
        case kFineUp:
            slide_up(t, s.now.val);
            break;
        case kFineDown:
            slide_down(t, s.now.val);
            break;
        case kFineUpVolume:
        case kFineUpFine:
            slide_up(t, s.slide);
            break;
        case kFineDownVolume:
        case kFineDownFine:
            slide_down(t, s.slide);
            break;
        default:
            break;
    }
    switch (s.now.fx) {
        case kArpFine:
        case kUpFine:
        case kDownFine:
        case kFineUpFine:
        case kFineDownFine:
        case kToNoteFine:
        case kVibratoFine:
        case kFineVolume:
            slide_by(t, val);
            break;
        case kExtended2:
            if (val >> 4 == 8) global_volume(volume_ + static_cast<int32_t>(val & 15u));
            if (val >> 4 == 9) global_volume(volume_ - static_cast<int32_t>(val & 15u));
            break;
        case kTremolo:
            if (s.tremolo.fine) tremolo(t, column);
            break;
        default:
            break;
    }
    if (s.vibrato.fine && vibrato_fx(s.now.fx) && s.now.fx != kFourthVibrato) vibrato(t, s);
}

void A2m::each_fourth(uint32_t t, uint32_t column) {
    Slot& s           = ch_[t].slot[column];
    const int32_t y   = s.now.val & 15;
    const uint32_t by = s.now.val & 15u;
    switch (s.now.fx) {
        case kFourthUp:
            slide_up(t, s.now.val);
            break;
        case kFourthDown:
            slide_down(t, s.now.val);
            break;
        case kFourthArp:
            arpeggio(t, s);
            break;
        case kFourthVibrato:
            if (!s.vibrato.fine) vibrato(t, s);
            break;
        case kFourthTremolo:
            if (!s.tremolo.fine) tremolo(t, column);
            break;
        case kExtended2:
            switch (s.now.val >> 4) {
                case 10:
                    global_volume(volume_ + y);
                    break;
                case 11:
                    global_volume(volume_ - y);
                    break;
                case 12:
                    if (y != 0) slide_volume(t, true, y);
                    break;
                case 13:
                    if (y != 0) slide_volume(t, false, y);
                    break;
                case 14:
                    slide_up(t, by);
                    break;
                case 15:
                    slide_down(t, by);
                    break;
                default:
                    break;
            }
            break;
        default:
            break;
    }
}

// Макросы.

// Следующий шаг макроса с единицы: петля, место отпускания. wait - дойдя до
// конца, ждать отпускания.
uint16_t A2m::next_step(uint32_t pos, const Cycle& c, bool key, bool wait) {
    const uint32_t end = wait ? kWait : kFinished;
    if (c.begin != 0 && c.size != 0 && pos == c.begin + c.size - 1u && pos <= c.length) {
        pos = c.begin;
    } else {
        pos = pos < c.length ? pos + 1u : end;
    }
    if (c.release != 0) {
        if (key && pos >= c.release) pos = kWait;
        if (!key && (pos < c.release || pos == kWait)) pos = c.release;
    }
    return static_cast<uint16_t>(pos);
}

void A2m::macros(uint32_t t) {
    Macro& m = ch_[t].macro;
    if (speed_ != 0) {
        if (const uint8_t* const p = macro(m.ins); p != nullptr && p[0] != 0) fm_macro(t, p);
    }
    if (const uint8_t* const p = table(m.arp_table); p != nullptr && p[0] != 0 && p[1] != 0) arp_macro(t, p);
    if (const uint8_t* const p = table(m.vib_table); p != nullptr && p[kVibratoAt] != 0 && p[kVibratoAt + 1u] != 0) vib_macro(t, p + kVibratoAt);
}

void A2m::fm_macro(uint32_t t, const uint8_t* p) {
    const Track& c = ch_[t];
    Macro& m       = ch_[t].macro;
    if (m.fm_left > 1) {
        --m.fm_left;
        return;
    }
    m.fm_pos = next_step(m.fm_pos, {p[0], p[1], p[2], p[3]}, (c.freq & kKey) != 0, c.loop_after_release);
    if (m.fm_pos >= kWait) return;
    const uint8_t* const step = p + kMacroHead + (m.fm_pos - 1u) * kStepBytes;
    m.fm_left                 = step[14];
    if (m.fm_left != 0) fm_step(t, step, m.fm_pos == 1);
}

void A2m::fm_step(uint32_t t, const uint8_t* step, bool first) {
    constexpr uint32_t kStrike = 0x80, kRestart = 0x40, kPark = 0x20;
    Track& c     = ch_[t];
    uint32_t off = 0;
    if (off_ != nullptr) {
        const uint8_t* const p = off_ + (c.macro.ins - 1u) * kColumns;
        for (uint32_t i = 0; i < kColumns; ++i) {
            off |= (p[i] & 1u) << i;
        }
    }
    for (uint32_t i = 0; i < sizeof(kColumn) / sizeof(kColumn[0]); ++i) {
        if ((off >> i & 1u) != 0) continue;
        const uint32_t mask = kColumn[i].mask;
        uint32_t v          = step[kColumn[i].at];
        if (i == kModulatorLevel || i == kCarrierLevel) v = ~v; // в макросе - громкость
        uint8_t& to = c.fm[kColumn[i].at];
        to          = static_cast<uint8_t>((to & ~mask) | (v & mask));
    }
    if ((off >> kPanColumn & 1u) == 0 && !c.pan_lock) c.pan = step[13];
    write_envelope(t, 0);
    write_envelope(t, 1);
    write_voice(t);

    // Инструмент без огибающих звучит только с первого шага макроса.
    const uint8_t* const inst = instrument(c.voice);
    const bool silent         = first && (off & kEnvelopeColumns) == 0 && util::le32(inst + 4) == 0;
    if (silent || (step[10] & kStrike) != 0) {
        const bool pair = paired(t);
        if (!pair || !first_of_pair(t)) {
            strike(t, c.note, c.ins, false, true);
            if (pair) start_macros(t - 1u, 0, ch_[t - 1u].voice, 0);
        }
    } else if ((step[10] & kRestart) != 0) {
        key_cut(t);
        write_freq(t, c.freq);
    } else if ((step[10] & kPark) != 0) {
        if (c.freq != 0) {
            c.parked_freq = c.freq;
            write_freq(t, 0);
        }
    } else if (c.parked_freq != 0) {
        c.freq        = c.parked_freq;
        c.parked_freq = 0;
        write_freq(t, c.freq);
    }
    const int32_t slide = static_cast<int16_t>(util::le16(step + 11));
    if ((off >> kFreqColumn & 1u) != 0) return;
    if (slide > 0) slide_up(t, static_cast<uint32_t>(slide));
    if (slide < 0) slide_down(t, static_cast<uint32_t>(-slide));
}

// Шаг арпеджио: 0 - нота, 1-96 - полутоны вверх, с 0x81 - нота сама по себе.
void A2m::arp_macro(uint32_t t, const uint8_t* p) {
    const Track& c = ch_[t];
    Macro& m       = ch_[t].macro;
    if (m.arp_count != p[1]) {
        ++m.arp_count;
        return;
    }
    m.arp_count = 1;
    m.arp_pos   = next_step(m.arp_pos, {p[0], p[2], p[3], p[4]}, (c.freq & kKey) != 0, c.loop_after_release);
    if (m.arp_pos >= kWait) return;
    const uint32_t v = p[kArpData + m.arp_pos - 1u];
    uint32_t note    = m.arp_note + v;
    if (v >= kOff) {
        note = v - kOff;
    } else if (v != 0 && note > kTopNote) {
        note = kTopNote;
    }
    if (v > kOff + kTopNote || (v < kOff && v > 96)) return;
    set_freq(t, static_cast<uint32_t>(static_cast<int32_t>(frequency((note - 1u) & 0xffu)) + fine_tune(c.ins)));
}

void A2m::vib_macro(uint32_t t, const uint8_t* p) {
    const Track& c = ch_[t];
    Macro& m       = ch_[t].macro;
    if (m.vib_count != p[1]) {
        ++m.vib_count;
        return;
    }
    if (m.vib_delay != 0) {
        --m.vib_delay;
        return;
    }
    m.vib_count = 1;
    m.vib_pos   = next_step(m.vib_pos, {p[0], p[3], p[4], p[5]}, (c.freq & kKey) != 0, c.loop_after_release);
    if (m.vib_pos >= kWait) return;
    const int32_t by    = static_cast<int8_t>(p[kVibratoData + m.vib_pos - 1u]);
    const uint32_t base = m.vib_freq & kFreqMask, to = by != 0 ? shifted(base, static_cast<uint32_t>(by < 0 ? -by : by), by > 0) : base;
    write_freq(t, by > 0 && to > kHighest ? kHighest : by < 0 && to < kLowest ? kLowest : to);
}

// Песня.

void A2m::start(OplLog& log) {
    enum : uint8_t { kLockVolume = 2, kLockPeak = 4, kDepths = 0x18, kLockPan = 0x20, kScaled = 0x80 };
    log_    = &log;
    drums_  = (flags_ & kDrumsFlag) != 0;
    scaled_ = (flags_ & kScaled) != 0;
    volume_ = kQuiet;
    tempo_  = song_tempo_;
    speed_  = song_speed_;
    std::memset(loops_left_, kNever, kTracks * kMaxRows);

    log.put(0x105, 1); // OPL3
    log.put(0x104, pairs_);
    log.put(0x01, 0x20); // формы волны разрешены
    log.put(0x08, 0x40);
    // Тремоло и вибрато чипа - разряды 7 и 6, у флагов песни - 3 и 4.
    depths_ = static_cast<uint8_t>((flags_ & 8u) << 4 | (flags_ & 16u) << 2 | (drums_ ? 0x20u : 0u));
    log.put(0xbd, depths_);
    for (uint32_t t = 0; t < kTracks; ++t) {
        Track& c      = ch_[t];
        c.volume_lock = (flags_ & kLockVolume) != 0 && (locks_[t] & 0x10u) != 0;
        c.peak_lock   = (flags_ & kLockPeak) != 0 && (locks_[t] & 0x20u) != 0;
        c.pan_lock    = (flags_ & kLockPan) != 0;
        c.pan         = c.pan_lock ? locks_[t] & 3u : 0u;
        c.pair_lock   = (locks_[t] & 0x40u) != 0;
        c.slide_type  = locks_[t] >> 2 & 3u;
        c.voice       = static_cast<uint8_t>(t + 1u);
        c.cut = c.delay = c.loop_row = kNever;
        c.slot[0].arp_state = c.slot[1].arp_state = 1;
    }
    first_order_ = order_at_;
}

// Позиция order; по переходам списка - дальше. false - играть нечего.
bool A2m::set_order(uint32_t order) {
    order_at_ = order < kOrders ? order : 0u;
    for (uint32_t i = 0; i < kOrders; ++i) {
        if (order_[order_at_] < kOrders) return true;
        order_at_ = order_[order_at_] - kOrders;
    }
    return false;
}

void A2m::advance() {
    const bool stop = speed_ >= kStopSeconds * tempo_;
    const Move move = stop ? Move::Jump : move_;
    move_           = Move::None;
    if (stop) {
        move_to_ = 0;
        tempo_   = song_tempo_;
        speed_   = song_speed_;
    }
    if (move == Move::None && row_ + 1u < rows_) {
        ++row_;
    } else if (move == Move::Loop) {
        uint8_t& left = loops_left_[move_to_ * kMaxRows + row_];
        if (left != 0) --left;
        row_ = ch_[move_to_].loop_row;
    } else {
        std::memset(loops_left_, kNever, kTracks * kMaxRows);
        for (Track& c : ch_) {
            c.loop_row = kNever;
        }
        const uint32_t was = order_at_;
        set_order(move == Move::Jump ? move_to_ : was + 1u);
        row_ = move == Move::Break ? move_to_ : 0u;
        if (order_at_ <= was) ++loops_;
        if (order_at_ == 0 && was != 0) global_volume(kQuiet);
    }
    for (Track& c : ch_) {
        c.slot[0].global = c.slot[1].global = {};
    }
    if ((flags_ & 1u) != 0 && row_ == 0 && order_at_ == first_order_) {
        tempo_ = song_tempo_;
        speed_ = song_speed_;
    }
}

void A2m::track_tick() {
    const bool delayed = delay_ != 0;
    if (!delayed && since_row_ + 1u >= speed_) {
        row();
        since_row_ = 0;
        for (uint32_t t = 0; t < tracks_; ++t) {
            each_tick(t, 0);
            each_tick(t, 1);
        }
        if (delay_ == 0) advance();
    } else {
        for (uint32_t t = 0; t < tracks_; ++t) {
            each_tick(t, 0);
            each_tick(t, 1);
        }
        if (!delayed) {
            ++since_row_;
        } else if (--delay_ == 0) {
            advance();
        }
    }
    if (++fourth_ < 4) return;
    fourth_ = 0;
    for (uint32_t t = 0; t < tracks_; ++t) {
        each_fourth(t, 0);
        each_fourth(t, 1);
    }
}

void A2m::tick() {
    if (order_[order_at_] >= kOrders) { // список позиций ходит по кругу
        ++loops_;
        return;
    }
    if (macro_at_ == 0) track_tick();
    for (uint32_t t = 0; t < tracks_; ++t) {
        macros(t);
    }
    const uint32_t steps = tempo_ * speedup_ < kMaxHertz ? speedup_ : kMaxHertz / tempo_;
    macro_at_            = macro_at_ + 1u < steps ? macro_at_ + 1u : 0u;
}

} // namespace soundsinth::chiptune
