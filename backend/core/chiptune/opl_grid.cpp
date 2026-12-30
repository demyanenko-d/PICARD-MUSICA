// SPDX-License-Identifier: MIT
#include "core/chiptune/opl_grid.h"

#include "core/sample_rate.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint8_t kModulator[9] = {0, 1, 2, 8, 9, 10, 16, 17, 18}; // несущая - через 3
constexpr uint32_t kLoudest     = 63;
constexpr uint32_t kTopNote     = 96;
constexpr uint32_t kOctaveNotes = 12;
constexpr uint32_t kTopOctave   = 7;
constexpr uint32_t kFreqLow = 342, kFreqHigh = 686; // границы октавы при скольжении
constexpr uint8_t kTremoloBit    = 0x80;
constexpr uint8_t kVibratoBit    = 0x40;
constexpr uint32_t kVibratoSteps = 64;
constexpr uint32_t kMaxDepth     = 14;
constexpr uint32_t kMinTempo     = 50; // kSpeedTempo: скорость - до 31
constexpr uint32_t kMaxSpeed     = 31;
constexpr uint32_t kArpSteps     = 256;
constexpr uint32_t kMaxJumps     = 128; // переходов списка позиций подряд

// Команды особого арпеджио SA2; 1-99 - волны операторов.
constexpr uint8_t kArpVolume = 252, kArpRelease = 253, kArpLoop = 254, kArpEnd = 255;

constexpr uint32_t bank(uint32_t ch) {
    return ch < 9 ? ch : 0x100u + ch % 9u;
}

constexpr uint32_t operators(uint32_t ch) {
    return (ch < 9 ? 0u : 0x100u) + kModulator[ch % 9u];
}

constexpr uint8_t clip(uint32_t volume) {
    return static_cast<uint8_t>(volume < kLoudest ? volume : kLoudest);
}

} // namespace

void OplGrid::start(OplLog& log) {
    log_ = &log;
    log.put(0x01, 0x20); // формы волны разрешены
    if (channels_ > kChipChannels) log.put(0x101, 0x20);
    set_tempo(tempo_);
    if (own_) {
        for (uint32_t i = 0; i < channels_; ++i) {
            Channel& c  = ch_[i];
            c.inst      = static_cast<uint8_t>(i);
            c.carrier   = kLoudest - (instrument(c).level[1] & 63u);
            c.modulator = kLoudest - (instrument(c).level[0] & 63u);
        }
    }
    resolve();
}

const OplGrid::Instrument& OplGrid::instrument(const Channel& c) const {
    static constexpr Instrument kBlank = {};
    return c.inst < insts_ ? inst_[c.inst] : kBlank;
}

void OplGrid::set_tempo(uint32_t tempo) {
    tempo_ = static_cast<uint16_t>(tempo);
    if (clock_ == Clock::Fixed) return;
    constexpr uint64_t kSecond = static_cast<uint64_t>(kSampleRateHz) << 16;
    // Чаще kMaxHertz - из испорченного файла: темп по умолчанию.
    if (clock_ == Clock::Hertz) {
        period_ = static_cast<uint32_t>(tempo != 0 && tempo <= kMaxHertz ? kSecond / tempo : kSecond * 10u / 182u);
    } else {
        // Ниже 2 - тоже.
        period_ = static_cast<uint32_t>(kSecond * 5u / (2u * (tempo >= 2 && tempo * 2u / 5u <= kMaxHertz ? tempo : 125u)));
    }
}

// Переходы в списке позиций и его конец.
void OplGrid::resolve() {
    bool back = false;
    for (uint32_t i = 0; i < kMaxJumps; ++i) {
        uint32_t to = restart_;
        if (pos_ < length_) {
            if ((order_[pos_] & kJumpMark) == 0) break;
            to = order_[pos_] & 0x7fu;
        }
        back = back || to <= pos_;
        pos_ = to;
    }
    if (back) ++loops_;
}

void OplGrid::tick() {
    for (uint32_t ch = 0; ch < channels_; ++ch) {
        special_arpeggio(ch);
        each_tick(ch);
    }
    if (left_ != 0) {
        --left_;
        return;
    }
    row();
}

void OplGrid::row() {
    if (pos_ >= length_ || (order_[pos_] & kJumpMark) != 0) {
        ++loops_;
        return;
    }
    const uint32_t pattern = order_[pos_], line = line_;
    uint32_t delay = 0;
    bool moved     = false;
    for (uint32_t ch = 0; ch < channels_ && pattern < patterns_; ++ch) {
        if ((active_ >> ch & 1u) == 0) continue;
        const uint32_t track = tracks_[pattern * channels_ + ch];
        if (track != 0) play_cell(ch, cell(track - 1u, line), delay, moved);
    }
    left_ = speed_ - 1u + delay;
    if (!moved && ++line_ >= rows_) {
        line_ = 0;
        ++pos_;
    }
    resolve();
}

void OplGrid::play_cell(uint32_t ch, const Cell& now, uint32_t& delay, bool& moved) {
    Channel& c = ch_[ch];
    if (now.inst != 0) {
        c.inst = static_cast<uint8_t>(now.inst - 1u);
        if (!faust_) {
            c.carrier   = kLoudest - (instrument(c).level[1] & 63u);
            c.modulator = kLoudest - (instrument(c).level[0] & 63u);
            write_volume(ch);
        }
    }
    c.cell = now;
    if (now.note != 0 && now.fx != kToNote) {
        c.note = now.note;
        set_note(ch, now.note);
        c.to_freq  = c.freq;
        c.to_oct   = c.oct;
        c.arp_at   = instrument(c).arp_start;
        c.arp_left = 0;
        if (now.note != kNoteOff) strike(ch);
    }

    const uint32_t info = decimal_ ? now.x * 10u + now.y : (now.x * 16u + now.y) & 0xffu;
    switch (now.fx) {
        case kToNote:
            if (now.note == kNoteOff) {
                c.to_freq = c.freq;
                c.to_oct  = c.oct;
            } else if (now.note != 0) {
                const uint32_t n = now.note - 1u;
                c.to_freq        = notes_[n % kOctaveNotes];
                c.to_oct         = static_cast<uint8_t>(n / kOctaveNotes);
            }
            if (info != 0) c.to_speed = static_cast<uint8_t>(info);
            break;
        case kVibrato:
            if (info == 0) break;
            c.vib_speed = now.x;
            c.vib_depth = now.y;
            break;
        case kTempo:
            if (info != 0) set_tempo(info);
            break;
        case kRelease:
            c.key = false;
            write_freq(ch);
            break;
        case kOneVolume:
            (now.x != 0 ? c.carrier : c.modulator) = clip((now.x != 0 ? now.x : now.y) * 7u);
            write_volume(ch);
            break;
        case kJump:
            if (info <= pos_) ++loops_;
            pos_  = info;
            line_ = 0;
            moved = true;
            break;
        case kBreak:
            if (moved) break;
            ++pos_;
            line_ = info < rows_ ? info : 0u;
            moved = true;
            break;
        case kVolume:
            c.carrier = c.modulator = clip(info);
            write_volume(ch);
            break;
        case kTremoloDepth:
            depth(kTremoloBit, now.y != 0);
            break;
        case kVibratoDepth:
            depth(kVibratoBit, now.y != 0);
            break;
        case kDepths:
            depth(kTremoloBit, now.x != 0);
            depth(kVibratoBit, now.y != 0);
            break;
        case kVolumeUp:
            volume(ch, now.y, false);
            break;
        case kVolumeDown:
            volume(ch, -now.y, false);
            break;
        case kFineUp:
            slide_up(ch, info);
            write_freq(ch);
            break;
        case kFineDown:
            slide_down(ch, info);
            write_freq(ch);
            break;
        case kRowDelay:
            delay = now.y * static_cast<uint32_t>(speed_);
            break;
        case kSpeedTempo:
            if (info == 0) { // конец песни - с начала
                ++loops_;
                pos_  = restart_;
                line_ = 0;
                moved = true;
            } else if (info <= kMaxSpeed || clock_ == Clock::Fixed) {
                speed_ = static_cast<uint8_t>(info);
            } else if (info >= kMinTempo) {
                set_tempo(info);
            }
            break;
        case kSpeedOrTempo:
            if (info != 0 && info <= kMaxSpeed) {
                speed_ = static_cast<uint8_t>(info);
            } else {
                set_tempo(info);
            }
            break;
        case kSpeed:
            speed_ = static_cast<uint8_t>(info != 0 ? info : 1u);
            break;
        case kLoudness:
            c.carrier = clip(info);
            if ((instrument(c).connection & 1u) != 0) c.modulator = clip(info);
            write_volume(ch);
            break;
        case kModulatorVolume:
            c.modulator = clip(info);
            write_volume(ch);
            break;
        case kCarrierVolume:
            c.carrier = clip(info);
            write_volume(ch);
            break;
        case kWaves:
            if (now.x != 15) log_->put(0xe3u + operators(ch), now.x);
            if (now.y != 15) log_->put(0xe0u + operators(ch), now.y);
            break;
        default:
            break;
    }
}

// Действие команды в каждом тике, и на строке - до неё.
void OplGrid::each_tick(uint32_t ch) {
    Channel& c          = ch_[ch];
    Cell& now           = c.cell;
    const uint32_t info = decimal_ ? now.x * 10u + now.y : (now.x * 16u + now.y) & 0xffu;
    switch (now.fx) {
        case kArpeggio:
            if (info == 0) return;
            c.phase = c.phase < 2 ? static_cast<uint8_t>(c.phase + 1u) : uint8_t{0};
            set_note(ch, c.note + (c.phase == 0 ? 0u : c.phase == 1 ? now.x : now.y));
            write_freq(ch);
            return;
        case kSlideUp:
            slide_up(ch, info);
            write_freq(ch);
            return;
        case kSlideDown:
            slide_down(ch, info);
            write_freq(ch);
            return;
        case kToNote:
            to_note(ch);
            return;
        case kVibrato:
            vibrato(ch);
            return;
        case kToNoteVolume:
        case kVibratoVolume:
            if (now.fx == kToNoteVolume) {
                to_note(ch);
            } else {
                vibrato(ch);
            }
            [[fallthrough]];
        case kVolumeSlide:
            if (left_ % 4u != 0) return;
            [[fallthrough]];
        case kFastVolume:
            volume(ch, now.x != 0 ? now.x : -now.y, true);
            return;
        case kSlideCount:
            if (now.x != 0) {
                slide_up(ch, 1);
                --now.x;
            }
            if (now.y != 0) {
                slide_down(ch, 1);
                --now.y;
            }
            write_freq(ch);
            return;
        case kRetrigger:
            if (left_ % (now.y + 1u) == 0) strike(ch);
            return;
        default:
            return;
    }
}

void OplGrid::special_arpeggio(uint32_t ch) {
    Channel& c          = ch_[ch];
    const Instrument& i = instrument(c);
    if (arps_ == nullptr || i.arp_start == 0) return;
    if (c.arp_left != 0) {
        --c.arp_left;
        return;
    }
    const uint8_t* const command = arps_ + kArpSteps;
    const uint8_t now            = command[c.arp_at];
    if (now == kArpEnd) return;
    if (now == kArpVolume) {
        c.carrier = c.modulator = clip(arps_[c.arp_at]);
        write_volume(ch);
    } else if (now == kArpRelease) {
        c.key = false;
        write_freq(ch);
    } else if (now == kArpLoop) {
        c.arp_at = arps_[c.arp_at];
    } else if (now != 0) {
        if (now >= 10) log_->put(0xe3u + operators(ch), static_cast<uint8_t>(now / 10u - 1u));
        if (now % 10u != 0) log_->put(0xe0u + operators(ch), static_cast<uint8_t>(now % 10u - 1u));
    }
    // Нота: до 96 - полутоны к ноте канала, от 100 - сама нота.
    const uint8_t note = arps_[c.arp_at];
    if (command[c.arp_at] == kArpVolume) {
        set_note(ch, c.note);
    } else if (note <= kTopNote) {
        set_note(ch, c.note + note);
    } else if (note >= 100) {
        set_note(ch, note - 100u);
    }
    write_freq(ch);
    if (command[c.arp_at] != kArpEnd) ++c.arp_at;
    c.arp_left = static_cast<uint8_t>(i.arp_speed - 1u);
}

void OplGrid::set_note(uint32_t ch, uint32_t note) {
    Channel& c = ch_[ch];
    if (note == kNoteOff) {
        c.key = false;
        write_freq(ch);
        return;
    }
    const uint32_t n = (note > kTopNote ? kTopNote : note < 1 ? 1u : note) - 1u;
    c.freq           = static_cast<uint16_t>(notes_[n % kOctaveNotes] + instrument(c).slide);
    c.oct            = static_cast<uint8_t>(n / kOctaveNotes);
}

// Нота заново. Регистр 0xBD трекер пишет с каждой нотой нулём: глубину до
// следующей команды она снимает.
void OplGrid::strike(uint32_t ch) {
    Channel& c          = ch_[ch];
    const Instrument& i = instrument(c);
    log_->put(0xb0u + bank(ch), 0);
    for (uint32_t n = 0; n < 2; ++n) {
        const uint32_t op = operators(ch) + n * 3u;
        log_->put(0x20u + op, i.mode[n]);
        log_->put(0x60u + op, i.attack[n]);
        log_->put(0x80u + op, i.sustain[n]);
        log_->put(0xe0u + op, i.wave[n]);
    }
    log_->put(0xc0u + bank(ch), i.connection);
    log_->put(ch < kChipChannels ? 0xbdu : 0x1bdu, 0);
    c.key = true;
    write_freq(ch);
    if (faust_) c.carrier = c.modulator = kLoudest;
    write_volume(ch);
}

void OplGrid::write_freq(uint32_t ch) {
    const Channel& c = ch_[ch];
    log_->put(0xa0u + bank(ch), static_cast<uint8_t>(c.freq));
    log_->put(0xb0u + bank(ch), static_cast<uint8_t>((c.freq >> 8 & 3u) | static_cast<uint32_t>(c.oct) << 2 | (c.key ? 0x20u : 0u)));
}

void OplGrid::write_volume(uint32_t ch) {
    const Channel& c    = ch_[ch];
    const Instrument& i = instrument(c);
    for (uint32_t n = 0; n < 2; ++n) {
        uint32_t quiet = kLoudest - (n == 0 ? c.modulator : c.carrier);
        if (faust_) quiet = (quiet + (i.level[n] & 63u)) >> 1;
        log_->put(0x40u + operators(ch) + n * 3u, static_cast<uint8_t>(quiet | (i.level[n] & 0xc0u)));
    }
}

void OplGrid::depth(uint8_t bit, bool on) {
    depth_ = static_cast<uint8_t>(on ? depth_ | bit : depth_ & ~bit);
    log_->put(0xbd, depth_);
}

// both - и модулятор; иначе он - только у параллельного включения.
void OplGrid::volume(uint32_t ch, int32_t by, bool both) {
    Channel& c = ch_[ch];
    auto move  = [by](uint8_t& v) {
        const int32_t to = v + by;
        v                = to < 0 ? uint8_t{0} : clip(static_cast<uint32_t>(to));
    };
    move(c.carrier);
    if (both || (instrument(c).connection & 1u) != 0) move(c.modulator);
    write_volume(ch);
}

void OplGrid::slide_up(uint32_t ch, uint32_t by) {
    Channel& c    = ch_[ch];
    uint32_t freq = c.freq + by;
    if (freq >= kFreqHigh) {
        freq = c.oct < kTopOctave ? freq >> 1 : kFreqHigh;
        if (c.oct < kTopOctave) ++c.oct;
    }
    c.freq = static_cast<uint16_t>(freq);
}

void OplGrid::slide_down(uint32_t ch, uint32_t by) {
    Channel& c    = ch_[ch];
    uint32_t freq = c.freq > by ? c.freq - by : 0u;
    if (freq <= kFreqLow) {
        freq = c.oct != 0 ? freq << 1 : kFreqLow;
        if (c.oct != 0) --c.oct;
    }
    c.freq = static_cast<uint16_t>(freq);
}

void OplGrid::to_note(uint32_t ch) {
    Channel& c        = ch_[ch];
    auto pitch        = [&c]() { return c.freq + (static_cast<uint32_t>(c.oct) << 10); };
    const uint32_t to = c.to_freq + (static_cast<uint32_t>(c.to_oct) << 10);
    const uint32_t at = pitch();
    if (at < to) slide_up(ch, c.to_speed);
    if (at > to) slide_down(ch, c.to_speed);
    if (at < to ? pitch() > to : pitch() < to) {
        c.freq = c.to_freq;
        c.oct  = c.to_oct;
    }
    write_freq(ch);
}

// Треугольник из 64 шагов: четверть вверх, половина вниз, четверть вверх.
void OplGrid::vibrato(uint32_t ch) {
    Channel& c = ch_[ch];
    if (c.vib_speed == 0 || c.vib_depth == 0) return;
    const uint32_t divisor = 16u - (c.vib_depth < kMaxDepth ? c.vib_depth : kMaxDepth);
    for (uint32_t i = 0; i < c.vib_speed; ++i) {
        c.phase            = static_cast<uint8_t>((c.phase + 1u) % kVibratoSteps);
        const uint32_t at  = (c.phase + 16u) & 31u;
        const uint32_t by  = (at < 16 ? at + 1u : 32u - at) / divisor;
        const bool falling = c.phase >= 16 && c.phase < 48;
        if (falling) {
            slide_down(ch, by);
        } else {
            slide_up(ch, by);
        }
    }
    write_freq(ch);
}

} // namespace soundsinth::chiptune
