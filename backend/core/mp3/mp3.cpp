// SPDX-License-Identifier: MIT
#include "core/mp3/mp3.h"

#include <cstring>

namespace soundsinth::mp3 {

namespace {

constexpr uint32_t kRingMask = kRingBytes - 1u;
constexpr uint32_t kOne      = 0x10000; // единица шага интерполяции, Q16
// Окон мусора подряд, которые рендер пробует за вызов, прежде чем отдать
// тишину: тег или обломок в середине файла.
constexpr uint32_t kDecodeTries = 16;

constexpr uint16_t kKbps1[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
constexpr uint16_t kKbps2[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
constexpr uint32_t kHz[3]     = {44100, 48000, 32000};

uint32_t be32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}

constexpr uint32_t align8(uint32_t v) {
    return (v + 7u) & ~7u;
}

uint32_t min3(uint32_t a, uint32_t b, uint32_t c) {
    const uint32_t m = a < b ? a : b;
    return m < c ? m : c;
}

} // namespace

bool parse_header(const uint8_t* h, Header& out) {
    if (h[0] != 0xff || (h[1] & 0xe0) != 0xe0) return false;
    const uint32_t version = (h[1] >> 3) & 3u; // 0 - MPEG-2.5, 1 - нет такой, 2 - MPEG-2, 3 - MPEG-1
    const uint32_t layer   = (h[1] >> 1) & 3u; // 1 - Layer III
    const uint32_t rate    = h[2] >> 4;
    const uint32_t hz      = (h[2] >> 2) & 3u;
    if (version == 1 || layer != 1 || rate == 0 || rate == 15 || hz == 3) return false;
    out.mpeg1    = version == 3;
    out.kbps     = out.mpeg1 ? kKbps1[rate] : kKbps2[rate];
    out.hz       = kHz[hz] >> (out.mpeg1 ? 0 : version == 2 ? 1 : 2);
    out.samples  = static_cast<uint16_t>(out.mpeg1 ? 1152 : 576);
    out.bytes    = (out.mpeg1 ? 144000u : 72000u) * out.kbps / out.hz + ((h[2] >> 1) & 1u);
    out.channels = static_cast<uint8_t>((h[3] >> 6) == 3 ? 1 : 2);
    out.crc      = (h[1] & 1u) == 0;
    return true;
}

bool sniff(const uint8_t* head, uint32_t bytes) {
    Header h;
    return (bytes >= 3 && std::memcmp(head, "ID3", 3) == 0) || (bytes >= 4 && parse_header(head, h));
}

uint32_t id3_bytes(const uint8_t* head) {
    if (std::memcmp(head, "ID3", 3) != 0 || head[3] == 0xff || ((head[6] | head[7] | head[8] | head[9]) & 0x80) != 0) return 0;
    const uint32_t body = static_cast<uint32_t>(head[6]) << 21 | static_cast<uint32_t>(head[7]) << 14 | static_cast<uint32_t>(head[8]) << 7 | head[9];
    return 10u + body + ((head[5] & 0x10) != 0 ? 10u : 0u);
}

uint32_t total_frames(const uint8_t* frame, uint32_t bytes, const Header& h, uint32_t audio_bytes) {
    // Заголовок Xing или Info - за побочной информацией кадра.
    const uint32_t side = h.mpeg1 ? (h.channels == 1 ? 17u : 32u) : (h.channels == 1 ? 9u : 17u);
    const uint32_t x    = 4u + (h.crc ? 2u : 0u) + side;
    uint32_t frames     = 0;
    if (x + 12u <= bytes && (std::memcmp(frame + x, "Xing", 4) == 0 || std::memcmp(frame + x, "Info", 4) == 0) && (be32(frame + x + 4) & 1u) != 0) {
        frames = be32(frame + x + 8);
    } else if (36u + 18u <= bytes && std::memcmp(frame + 36, "VBRI", 4) == 0) {
        frames = be32(frame + 36 + 14);
    }
    if (frames != 0) return static_cast<uint32_t>(static_cast<uint64_t>(frames) * h.samples * kRate / h.hz);
    return static_cast<uint32_t>(static_cast<uint64_t>(audio_bytes) * 8u * kRate / (h.kbps * 1000u));
}

uint32_t Stream::work_bytes() {
    return align8(sizeof(mp3dec_t)) + align8(static_cast<uint32_t>(mp3dec_scratch_bytes())) + align8(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t)) +
           kWindowBytes;
}

void Stream::open(uint8_t* ring, void* work, uint32_t start, uint32_t end) {
    ring_  = ring;
    start_ = start;
    end_   = end;
    fed_.store(0, std::memory_order_relaxed);
    taken_.store(0, std::memory_order_relaxed);
    auto* p   = static_cast<uint8_t*>(work);
    dec_      = reinterpret_cast<mp3dec_t*>(p);
    p        += align8(sizeof(mp3dec_t));
    scratch_  = reinterpret_cast<mp3dec_scratch_t*>(p);
    p        += align8(static_cast<uint32_t>(mp3dec_scratch_bytes()));
    pcm_      = reinterpret_cast<int16_t*>(p);
    p        += align8(MINIMP3_MAX_SAMPLES_PER_FRAME * sizeof(int16_t));
    window_   = p;
    mp3dec_init(dec_);
    win_len_ = pcm_len_ = pcm_at_ = 0;
    // Два отсчёта вперёд: первый кадр выхода - ровно первый отсчёт файла.
    frac_  = 2u * kOne;
    ended_ = tail_ = false;
}

uint32_t Stream::feed_room(uint32_t max, uint32_t& file_offset, uint8_t*& dst) const {
    const uint32_t fed = fed_.load(std::memory_order_relaxed);
    const uint32_t at  = fed & kRingMask;
    const uint32_t n   = min3(max, kRingBytes - (fed - taken_.load(std::memory_order_acquire)), end_ - start_ - fed);
    file_offset        = start_ + fed;
    dst                = ring_ + at;
    return n < kRingBytes - at ? n : kRingBytes - at;
}

void Stream::feed_commit(uint32_t n) {
    fed_.store(fed_.load(std::memory_order_relaxed) + n, std::memory_order_release);
}

uint32_t Stream::buffered() const {
    return fed_.load(std::memory_order_relaxed) - taken_.load(std::memory_order_acquire);
}

// Дописать в окно непрочитанные байты кольца, сколько влезет.
void Stream::fill_window() {
    const uint32_t taken = taken_.load(std::memory_order_relaxed);
    const uint32_t have  = fed_.load(std::memory_order_acquire) - taken;
    const uint32_t n     = have < kWindowBytes - win_len_ ? have : kWindowBytes - win_len_;
    if (n == 0) return;
    const uint32_t at    = taken & kRingMask;
    const uint32_t first = n < kRingBytes - at ? n : kRingBytes - at;
    std::memcpy(window_ + win_len_, ring_ + at, first);
    std::memcpy(window_ + win_len_ + first, ring_, n - first);
    win_len_ += n;
    taken_.store(taken + n, std::memory_order_release);
}

// В окне всё, что осталось от файла.
bool Stream::last_bytes() const {
    const uint32_t fed = fed_.load(std::memory_order_acquire);
    return fed == end_ - start_ && taken_.load(std::memory_order_relaxed) == fed;
}

// Следующий кадр в pcm_. Декодер зовётся только на полном окне или на
// хвосте файла: в окне тогда весь кадр и заголовок за ним, и неполный
// кадр не сбрасывает декодеру резервуар бит.
Stream::Got Stream::decode() {
    for (uint32_t tries = 0; tries < kDecodeTries; ++tries) {
        fill_window();
        const bool last = last_bytes();
        if (win_len_ == 0) return last ? Got::Ended : Got::Starved;
        if (!last && win_len_ < kWindowBytes) return Got::Starved;
        mp3dec_frame_info_t info{};
        const int got = mp3dec_decode_frame(dec_, scratch_, window_, static_cast<int>(win_len_), pcm_, &info);
        uint32_t used = info.frame_bytes > 0 ? static_cast<uint32_t>(info.frame_bytes) : 0u;
        // Кадра в окне нет: на хвосте файла это конец, иначе окно - мусор.
        if (used == 0 || used > win_len_) used = win_len_;
        std::memmove(window_, window_ + used, win_len_ - used);
        win_len_ -= used;
        if (got > 0) {
            pcm_len_  = static_cast<uint32_t>(got);
            pcm_at_   = 0;
            channels_ = static_cast<uint32_t>(info.channels);
            step_     = static_cast<uint32_t>((static_cast<uint64_t>(info.hz) << 16) / kRate);
            ++decoded_;
            return Got::Frame;
        }
        if (last && win_len_ == 0) return Got::Ended;
    }
    return Got::Starved;
}

// Следующий отсчёт файла: b_ уходит в a_. За последним отсчётом файла -
// один нулевой: иначе последний не прозвучал бы, интерполяции нужен сосед.
Stream::Got Stream::advance() {
    if (pcm_at_ == pcm_len_) {
        const Got g = decode();
        if (g == Got::Ended && !tail_) {
            tail_ = true;
            a_[0] = b_[0];
            a_[1] = b_[1];
            b_[0] = b_[1] = 0;
            return Got::Frame;
        }
        if (g != Got::Frame) return g;
    }
    const int16_t* s = pcm_ + pcm_at_ * channels_;
    a_[0]            = b_[0];
    a_[1]            = b_[1];
    b_[0]            = s[0];
    b_[1]            = channels_ == 2 ? s[1] : s[0];
    ++pcm_at_;
    return Got::Frame;
}

bool Stream::render_add(int32_t* mix_l, int32_t* mix_r, uint32_t n) {
    if (ended_) return false;
    for (uint32_t i = 0; i < n; ++i) {
        while (frac_ >= kOne) {
            const Got g = advance();
            if (g == Got::Ended) {
                ended_ = true;
                return false;
            }
            if (g == Got::Starved) {
                starved_ += n - i;
                return true;
            }
            frac_ -= kOne;
        }
        const int64_t f  = frac_;
        const int32_t l  = a_[0] + static_cast<int32_t>((static_cast<int64_t>(b_[0] - a_[0]) * f) >> 16);
        const int32_t r  = a_[1] + static_cast<int32_t>((static_cast<int64_t>(b_[1] - a_[1]) * f) >> 16);
        mix_l[i]        += l * 256;
        mix_r[i]        += r * 256;
        frac_           += step_;
    }
    return true;
}

uint32_t Stream::skip(uint32_t n) {
    pcm_len_ = pcm_at_ = 0;
    uint32_t done      = 0;
    while (done < n) {
        fill_window();
        if (win_len_ == 0 || (!last_bytes() && win_len_ < kWindowBytes)) break;
        mp3dec_frame_info_t info{};
        const int got       = mp3dec_decode_frame(dec_, scratch_, window_, static_cast<int>(win_len_), nullptr, &info);
        const uint32_t used = info.frame_bytes > 0 && static_cast<uint32_t>(info.frame_bytes) <= win_len_ ? static_cast<uint32_t>(info.frame_bytes) : win_len_;
        std::memmove(window_, window_ + used, win_len_ - used);
        win_len_ -= used;
        if (got > 0 && info.hz > 0) done += static_cast<uint32_t>(static_cast<uint64_t>(got) * kRate / static_cast<uint32_t>(info.hz));
    }
    // Резервуар бит и перекрытие пропущенных кадров декодер не видел.
    mp3dec_init(dec_);
    frac_ = 2u * kOne;
    tail_ = false;
    return done;
}

} // namespace soundsinth::mp3
