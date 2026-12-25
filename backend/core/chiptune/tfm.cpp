// SPDX-License-Identifier: MIT
#include "core/chiptune/tfm.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kTitleMax     = 64;
constexpr uint32_t kCommentMax   = 384;
constexpr uint32_t kTfdMinFrames = 150;
constexpr uint32_t kMaxFrames    = 1u << 20;

// ASCIIZ с at не длиннее max байт с нулём; false - нуля нет.
bool cstring(const uint8_t* d, uint32_t size, uint32_t& at, uint32_t max, const char** out) {
    for (uint32_t i = 0; i < max && at + i < size; ++i) {
        if (d[at + i] == 0) {
            if (out != nullptr) *out = reinterpret_cast<const char*>(d + at);
            at += i + 1;
            return true;
        }
    }
    return false;
}

bool strings(const uint8_t* d, uint32_t size, uint32_t& at, TfmText& t) {
    return cstring(d, size, at, kTitleMax, &t.title) && cstring(d, size, at, kTitleMax, &t.author) && cstring(d, size, at, kCommentMax, nullptr);
}

enum TfdCode : uint8_t { kFrame = 0xff, kFrames = 0xfe, kChip1 = 0xfd, kChip0 = 0xfc, kEnd = 0xfb, kLoop = 0xfa };

// Частота канала c (0..5) чипу c / 3: старший байт в 0xA4 + канал, затем
// младший в 0xA0 + канал.
void put_freq(const TfmSink* sink, uint32_t c, uint32_t freq) {
    if (sink == nullptr) return;
    const uint32_t chip = c < 3 ? 0u : 1u;
    sink->put(chip, static_cast<uint8_t>(0xa4 + c % 3u), static_cast<uint8_t>(freq >> 8));
    sink->put(chip, static_cast<uint8_t>(0xa0 + c % 3u), static_cast<uint8_t>(freq & 0xffu));
}

} // namespace

// --- TFD ---

bool Tfd::sniff(const uint8_t* d, uint32_t size) {
    return size >= 8 && std::memcmp(d, "TFMD", 4) == 0;
}

uint32_t Tfd::after_marker(uint32_t at) {
    const uint8_t m = byte(at++);
    pending_        = m == kFrames ? 2u + byte(at++) : 0u;
    return at;
}

// Проход по потоку: записи до первого маркера кадра не в счёт, кадров -
// маркеров, 0xFE n - 3 + n; кадр после последнего маркера не играется.
// Петля - кадр, в котором стоит 0xFA.
bool Tfd::open(const uint8_t* data, uint32_t size) {
    data_ = data;
    size_ = size;
    if (!sniff(data, size)) return false;
    uint32_t at = 4;
    if (!strings(data, size, at, text_)) return false;
    uint32_t started = 0, frame_at = 0;
    bool loop = false;
    for (;;) {
        if (at >= size) return false;
        const uint8_t b = data[at];
        if (b == kEnd) break;
        if (b == kFrame || b == kFrames) {
            const uint32_t rec = after_marker(at);
            if (started == 0) {
                first_         = rec;
                first_pending_ = pending_;
            }
            started  += 1u + pending_;
            frame_at  = rec;
            at        = rec;
            if (started > kMaxFrames) return false;
            continue;
        }
        ++at;
        if (b == kLoop) {
            // Петля - последний начатый кадр, то есть кадр с записями.
            if (started != 0) {
                loop        = true;
                loop_frame_ = started - 1u;
                loop_at_    = frame_at;
            }
        } else if (b != kChip0 && b != kChip1) {
            ++at;
        }
    }
    if (started < kTfdMinFrames) return false;
    total_ = started - 1u;
    if (!loop || loop_frame_ >= total_) {
        loop_frame_ = 0;
        loop_at_    = first_;
    }
    at_      = first_;
    pending_ = first_pending_;
    frame_   = 0;
    return true;
}

void Tfd::frame(const TfmSink& sink) {
    if (frame_ == total_) {
        frame_   = loop_frame_;
        at_      = loop_at_;
        pending_ = loop_frame_ == 0 ? first_pending_ : 0u;
        ++loops_;
    }
    ++frame_;
    if (pending_ != 0) {
        --pending_;
        return;
    }
    uint32_t chip = 0;
    for (;;) {
        const uint8_t b = byte(at_);
        if (b == kFrame || b == kFrames) {
            at_ = after_marker(at_);
            return;
        }
        if (b == kEnd) return;
        ++at_;
        if (b == kChip1) {
            chip = 1;
        } else if (b == kChip0) {
            chip = 0;
        } else if (b != kLoop) {
            sink.put(chip, b, byte(at_++));
        }
    }
}

// --- TFC ---

bool Tfc::sniff(const uint8_t* d, uint32_t size) {
    return size >= 43 && std::memcmp(d, "TFMcom", 6) == 0;
}

// Данные кадра: ключ выкл., частота, пары (регистр, значение), ключ вкл.
// Канал c: чип c / 3; номер канала для 0x28 у второго чипа 4-6, ядро берёт
// два младших разряда.
uint32_t Tfc::frame_data(uint32_t at, uint32_t c, State& s, const TfmSink* sink) const {
    const uint32_t chip = c < 3 ? 0u : 1u;
    const uint8_t key   = static_cast<uint8_t>(c < 3 ? c : c + 1u);
    auto put            = [&](uint8_t reg, uint8_t val) {
        if (sink != nullptr) sink->put(chip, reg, val);
    };
    const uint8_t d = byte(at++);
    if ((d & 0xc0u) != 0) put(0x28, key);
    if ((d & 0x01u) != 0) {
        s.freq  = static_cast<uint32_t>(byte(at) << 8 | byte(at + 1));
        at     += 2;
        put_freq(sink, c, s.freq);
    }
    for (uint32_t n = (d & 0x3eu) >> 1; n != 0; --n) {
        const uint8_t reg = byte(at++);
        put(reg, byte(at++));
    }
    if ((d & 0x80u) != 0) put(0x28, static_cast<uint8_t>(0xf0u | key));
    return at;
}

// Кадр канала: управляющие байты, затем команда кадра. Конец канала 0x7F -
// на метку 0x7E, если после неё есть кадры, иначе канал молчит.
void Tfc::channel_frame(uint32_t c, Chan& ch, const TfmSink* sink) {
    State& s = ch.s;
    if (ch.ended) return;
    if (s.skip != 0) {
        --s.skip;
        ++s.frame;
        return;
    }
    // Блок повтора прочитан: назад, за команду повтора.
    if (s.repeat != 0) {
        --s.repeat;
        if (s.repeat == 0) {
            s.at  = s.ret;
            s.ret = 0;
        }
    }
    for (uint32_t guard = 0;; ++guard) {
        const uint8_t cmd = byte(s.at++);
        if (cmd == 0x7f) {
            if (ch.size == 0) ch.size = s.frame;
            if (!ch.has_loop || ch.loop.frame >= s.frame || guard > 1024) {
                ch.ended = true;
                return;
            }
            s = ch.loop;
            continue;
        }
        if (cmd == 0x7e) {
            ch.loop     = s;
            ch.has_loop = true;
            continue;
        }
        if (cmd == 0xd0) {
            if (s.repeat != 0 || s.ret != 0) bad_ = true; // вложенный повтор - ZXTune такой файл отвергает
            s.repeat           = byte(s.at++);
            const int32_t off  = static_cast<int16_t>(byte(s.at) << 8 | byte(s.at + 1));
            s.at              += 2;
            s.ret              = s.at;
            s.at               = static_cast<uint32_t>(static_cast<int32_t>(s.at) + off);
            break;
        }
        --s.at;
        break;
    }
    const uint8_t cmd = byte(s.at++);
    if (cmd == 0xbf) {
        const int32_t off  = static_cast<int16_t>(byte(s.at) << 8 | byte(s.at + 1));
        s.at              += 2;
        frame_data(static_cast<uint32_t>(static_cast<int32_t>(s.at) + off), c, s, sink);
    } else if (cmd == 0xff) {
        const uint32_t o = byte(s.at++);
        frame_data(s.at - 256u + o, c, s, sink);
    } else if (cmd >= 0xe0) {
        s.skip = 255u - cmd; // этот кадр и ещё 255 - cmd пустых
    } else if (cmd >= 0xc0) {
        // Сдвиг младшего байта частоты без переноса.
        s.freq = (s.freq & 0xff00u) | ((s.freq + cmd + 0x30u) & 0xffu);
        put_freq(sink, c, s.freq);
    } else {
        s.at = frame_data(s.at - 1u, c, s, sink);
    }
    ++s.frame;
}

void Tfc::restart_channel(uint32_t c) {
    Chan& ch             = ch_[c];
    const uint32_t start = static_cast<uint32_t>(byte(10 + 2 * c) | byte(11 + 2 * c) << 8);
    ch.s                 = State{};
    ch.s.at              = start;
    ch.has_loop          = false;
    ch.ended             = start == 0;
}

void Tfc::restart() {
    for (uint32_t c = 0; c < kChannels; ++c) {
        restart_channel(c);
    }
}

bool Tfc::open(const uint8_t* data, uint32_t size) {
    data_ = data;
    size_ = size;
    if (!sniff(data, size)) return false;
    std::memcpy(version_, data + 6, 3);
    rate_ = data[9] != 0 ? data[9] : 50u;
    for (uint32_t c = 0; c < kChannels; ++c) {
        if (static_cast<uint32_t>(data[10 + 2 * c] | data[11 + 2 * c] << 8) >= size) return false;
    }
    uint32_t at = 0x22;
    if (!strings(data, size, at, text_)) return false;
    // Длины каналов - проходом без записей; трек - самый длинный канал.
    restart();
    for (uint32_t c = 0; c < kChannels; ++c) {
        Chan& ch = ch_[c];
        for (uint32_t n = 0; n < kMaxFrames && !ch.ended && ch.size == 0 && !bad_; ++n) {
            channel_frame(c, ch, nullptr);
        }
        if (ch.size == 0 && !ch.ended) ch.size = ch.s.frame;
        total_ = ch.size > total_ ? ch.size : total_;
    }
    if (bad_ || total_ == 0) return false;
    restart();
    return true;
}

// Кадр трека: каналы 0..5 по порядку. Короткие каналы крутятся на своих
// метках 0x7E. После самого длинного канала: есть у него метка - каналы с
// метками идут на неё сами (0x7F), без метки - с начала, трек - с кадра
// метки (как пара TFD той же песни); метки нет - все каналы с начала.
void Tfc::frame(const TfmSink& sink) {
    if (frame_ == total_) {
        ++loops_;
        const Chan* longest = nullptr;
        for (const Chan& ch : ch_) {
            if (ch.size == total_ && (longest == nullptr || ch.has_loop)) longest = &ch;
        }
        if (longest != nullptr && longest->has_loop) {
            frame_ = longest->loop.frame;
            for (uint32_t c = 0; c < kChannels; ++c) {
                if (!ch_[c].has_loop) restart_channel(c);
            }
        } else {
            restart();
            frame_ = 0;
        }
    }
    for (uint32_t c = 0; c < kChannels; ++c) {
        channel_frame(c, ch_[c], &sink);
    }
    ++frame_;
}

} // namespace soundsinth::chiptune
