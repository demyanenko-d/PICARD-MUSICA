// SPDX-License-Identifier: MIT
#include "core/chiptune/dump.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint8_t kMask[kRegs] = {0xFF, 0x0F, 0xFF, 0x0F, 0xFF, 0x0F, 0x1F, 0xFF, 0x1F, 0x1F, 0x1F, 0xFF, 0xFF, 0x0F};

constexpr uint32_t kYm2Min = 4 + 14 * 50, kYm5Min = 34 + 16 * 25, kYm5Max = 34 + 16 * 100 * 1800;
constexpr uint32_t kYm5Header = 0x22, kAycHeader = 50, kAycRing = 1024;

uint32_t le16(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] | p[1] << 8);
}
uint32_t le32(const uint8_t* p) {
    return le16(p) | le16(p + 2) << 16;
}
uint32_t be16(const uint8_t* p) {
    return static_cast<uint32_t>(p[0] << 8 | p[1]);
}
uint32_t be32(const uint8_t* p) {
    return be16(p) << 16 | be16(p + 2);
}

bool is_ym_raw(const uint8_t* d, uint32_t head, uint32_t size) {
    if (head < 12) return false;
    if (std::memcmp(d, "YM2!", 4) == 0 || std::memcmp(d, "YM3!", 4) == 0) return size >= kYm2Min;
    if (std::memcmp(d, "YM3b", 4) == 0) return size >= kYm2Min + 4;
    return (std::memcmp(d, "YM5!", 4) == 0 || std::memcmp(d, "YM6!", 4) == 0) && std::memcmp(d + 4, "LeOnArD!", 8) == 0 && size >= kYm5Min;
}

// MYM (Marq/Lieves!Tuore, MYMPlay): число кадров u16 LE, затем поток битов
// старшим вперёд, фрагменты по 128 кадров по 14 регистров: 0 - регистр не
// меняется; 1 - по кадрам: 0 - прежнее, 11 - значение (kMymBits), 10 - 7 бит
// смещения от кадра и 7 бит числа-1: копия на 128 кадров назад.
// out - регистр за регистром с шагом stride (не меньше кадров, кратно 128);
// nullptr - только проверка. Файл без подписи годен, если поток кончается у
// конца файла (до 16 байт сверх) и ссылки в пределах кодировщика MYM.
constexpr uint32_t kMymFrag = 128, kMymOver = 16;
constexpr uint8_t kMymBits[kRegs] = {8, 4, 8, 4, 8, 4, 5, 8, 5, 5, 5, 8, 8, 8};

uint32_t mym_frames(const uint8_t* d, uint32_t size) {
    return size >= 4 ? le16(d) : 0u;
}
uint32_t mym_stride(uint32_t frames) {
    return (frames + kMymFrag - 1u) / kMymFrag * kMymFrag;
}

bool mym_unpack(const uint8_t* d, uint32_t size, uint8_t* out) {
    const uint32_t frames = mym_frames(d, size);
    if (frames < 50) return false;
    const uint32_t stride = mym_stride(frames);
    const uint32_t limit  = (size + kMymOver) * 8u;
    uint32_t pos          = 16;
    auto bits             = [&](uint32_t n) {
        uint32_t v = 0;
        for (; n != 0; --n, ++pos) {
            const uint32_t byte = pos >> 3;
            v                   = v << 1 | (byte < size ? (d[byte] >> (7u - (pos & 7u))) & 1u : 0u);
        }
        return v;
    };
    uint8_t cur[kRegs] = {};
    for (uint32_t n = 0; n < frames; n += kMymFrag) {
        for (uint32_t r = 0; r < kRegs; ++r) {
            uint8_t* row = out != nullptr ? out + r * stride + n : nullptr;
            if (bits(1) == 0) {
                if (row != nullptr) std::memset(row, cur[r], kMymFrag);
                continue;
            }
            for (uint32_t i = 0; i < kMymFrag;) {
                if (pos > limit) return false;
                if (bits(1) == 0) {
                    if (row != nullptr) row[i] = cur[r];
                    ++i;
                } else if (bits(1) != 0) {
                    cur[r] = static_cast<uint8_t>(bits(kMymBits[r]));
                    if (row != nullptr) row[i] = cur[r];
                    ++i;
                } else {
                    const uint32_t off = bits(7) + i, num = bits(7) + 1u;
                    if (n == 0 || off - i + num > kMymFrag || i + num > kMymFrag) return false; // кодировщик MYM таких ссылок не даёт: поток не MYM
                    for (uint32_t k = 0; k < num; ++k, ++i) {
                        if (row != nullptr) cur[r] = row[i] = row[static_cast<int32_t>(off + k) - static_cast<int32_t>(kMymFrag)];
                    }
                }
            }
        }
    }
    const uint32_t end = (pos + 7u) >> 3;
    return end + 2u >= size && end <= size + kMymOver;
}

// Архив LHA level 0 с одним файлом -lh5-, по размеру - распакованный YM.
bool is_ym_lha(const uint8_t* d, uint32_t head, uint32_t size) {
    if (head < 0x16 || d[0] < 0x16 || std::memcmp(d + 2, "-lh5-", 5) != 0 || (d[0x13] & 0xD8) != 0 || d[0x14] != 0) return false;
    const uint32_t packed = le32(d + 7), orig = le32(d + 0x0B);
    return packed <= size && 2u + d[0] + packed + 1u <= size && orig >= kYm5Min && orig <= kYm5Max;
}

// VTX: тип чипа, раскладка, частоты и размер распакованного. Новый
// заголовок 16 байт ("ay", "ym"), старый 14 ("AY", "YM").
bool is_vtx(const uint8_t* d, uint32_t head, bool& fresh) {
    if (head < 16) return false;
    const uint32_t type = le16(d);
    fresh               = type == 0x7961 || type == 0x6D79;
    if (!fresh && type != 0x5941 && type != 0x4D59) return false;
    const uint32_t clock = le32(d + 5), unpacked = le32(d + (fresh ? 0x0C : 0x0A));
    return (d[2] & 7) <= 6 && d[9] >= 25 && d[9] <= 100 && clock >= 100000 && clock <= 10000000 && unpacked >= 14 * 25 && unpacked <= 14 * 100 * 1800;
}

// AYC, проверка как у ZXTune: поток R0 сразу за заголовком, 6 байт 0xFF,
// кольца 256 или 1024, начала потоков не убывают.
bool is_ayc(const uint8_t* d, uint32_t head, uint32_t size) {
    if (head < kAycHeader + 14 || size < kAycHeader + 14 || d[1] > 0x75 || le16(d + 3) != 0x2E) return false;
    for (uint32_t i = 0x2C; i < kAycHeader; ++i) {
        if (d[i] != 0xFF) return false;
    }
    uint32_t start = kAycHeader;
    for (uint32_t r = 0; r < kRegs; ++r) {
        const uint8_t* b  = d + 2 + 3 * r;
        const uint32_t at = le16(b + 1) + 3 * r + 4;
        if ((b[0] != 1 && b[0] != 4) || (r != 0 && b[2] > 0x80) || at < start || at >= size) return false;
        start = at;
    }
    return le16(d) != 0;
}

// Строка с нулём с позиции at; at за ней. nullptr - нуля нет.
const uint8_t* cstring(const uint8_t* d, uint32_t size, uint32_t& at) {
    const uint8_t* const s = d + at;
    while (at < size && d[at] != 0) {
        ++at;
    }
    if (at >= size) return nullptr;
    ++at;
    return s;
}

// Поток регистра AYC: count значений, литералы и ссылки на абсолютную
// позицию в кольце; флаги - со старшего бита. false - поток испорчен.
bool ayc_stream(const uint8_t* p, const uint8_t* end, uint32_t ring_size, uint8_t* ring, uint8_t* out, uint32_t count) {
    std::memset(ring, 0, ring_size);
    uint32_t cursor = 0, flag = 0x40;
    auto read = [&p, end](uint32_t& v) {
        if (p >= end) return false;
        v = *p++;
        return true;
    };
    while (count != 0) {
        flag <<= 1;
        if ((flag & 0xFF) == 0) {
            if (!read(flag)) return false;
            flag = flag << 1 | 1;
        }
        if ((flag & 0x100) == 0) {
            uint32_t v = 0;
            if (!read(v)) return false;
            ring[cursor] = static_cast<uint8_t>(v);
            *out++       = static_cast<uint8_t>(v);
            cursor       = (cursor + 1) & (ring_size - 1);
            --count;
            continue;
        }
        flag       &= 0xFF;
        uint32_t n = 0, src = 0, hi = 0;
        if (!read(n) || !read(src) || (ring_size == kAycRing && !read(hi))) return false;
        n    = (256 - n) & 0xFF;
        n    = n == 0 ? 256 : n;
        src |= hi << 8;
        if (count < n || src >= ring_size) return false;
        for (count -= n; n != 0; --n) {
            const uint8_t v = ring[src];
            ring[cursor]    = v;
            *out++          = v;
            cursor          = (cursor + 1) & (ring_size - 1);
            src             = (src + 1) & (ring_size - 1);
        }
    }
    return true;
}

} // namespace

bool Dump::sniff_mym(const uint8_t* d, uint32_t size) {
    return mym_unpack(d, size, nullptr);
}

bool Dump::sniff(const uint8_t* d, uint32_t head, uint32_t size) {
    bool fresh = false;
    return (head >= 4 && size > 16 && std::memcmp(d, "PSG\x1A", 4) == 0) || is_ym_raw(d, head, size) || is_ym_lha(d, head, size) || is_vtx(d, head, fresh) ||
           is_ayc(d, head, size);
}

uint32_t Dump::need(const uint8_t* d, uint32_t size) {
    bool fresh = false;
    if (is_ym_lha(d, size, size)) return le32(d + 0x0B);
    if (!is_ym_raw(d, size, size) && is_vtx(d, size, fresh)) return le32(d + (fresh ? 0x0C : 0x0A));
    if (is_ayc(d, size, size)) return le16(d) * kRegs + kAycRing;
    if (mym_unpack(d, size, nullptr)) return mym_stride(mym_frames(d, size)) * kRegs;
    return 0;
}

bool Dump::open_matrix(const uint8_t* d, uint32_t size, bool interleaved, uint32_t columns) {
    d_           = d;
    size_        = size;
    interleaved_ = interleaved;
    columns_     = columns;
    return frames_ != 0;
}

// YM без архива; d - файл или распакованное.
bool Dump::open_ym(const uint8_t* d, uint32_t size) {
    kind_ = Kind::Ym;
    if (d[2] != '5' && d[2] != '6') {
        version_ = d[2] == '2' ? 0x200u : 0x300u;
        frames_  = (size - 4) / 14;
        if (d[3] == 'b') {
            if (4 + frames_ * 14 + 4 > size) return false;
            const uint32_t loop = be32(d + 4 + frames_ * 14);
            const uint32_t swap = (loop >> 24) | (loop >> 8 & 0xFF00) | (loop << 8 & 0xFF0000) | loop << 24;
            loop_               = loop < swap ? loop : swap;
        }
        return open_matrix(d + 4, frames_ * 14, true, 14);
    }
    version_ = d[2] == '5' ? 0x500u : 0x600u;
    if (be16(d + 0x14) != 0) return false; // цифровые ударные
    frames_          = be32(d + 0x0C);
    clock_           = be32(d + 0x16);
    const uint32_t f = be16(d + 0x1A);
    rate_            = f >= 25 && f <= 100 ? f : 50u;
    loop_            = be32(d + 0x1C);
    uint32_t at      = kYm5Header; // ExtraSize не пропускается, как у ZXTune
    title_           = cstring(d, size, at);
    author_          = cstring(d, size, at);
    if (title_ == nullptr || author_ == nullptr || cstring(d, size, at) == nullptr || at + 4 > size) return false;
    return open_matrix(d + at, size - 4 - at, (be32(d + 0x10) & 1) != 0, 16);
}

bool Dump::open(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap, Lh5Work* work) {
    *this = Dump();
    if (size > 16 && std::memcmp(d, "PSG\x1A", 4) == 0) {
        kind_ = Kind::Psg;
        d_    = d;
        size_ = size;
        // Записи до первого кадра теряются, как у ZXTune.
        uint32_t p = d[4] == 0xFF ? 4u : 16u;
        while (p < size && (d[p] < 0x10 || (d[p] == 0xFE && p + 1 < size && d[p + 1] == 0))) {
            p += 2;
        }
        if (!(p < size && (d[p] == 0xFF || (d[p] == 0xFE && p + 1 < size)))) return false;
        start_ = pos_ = p;
        return true;
    }
    if (is_ym_raw(d, size, size)) return open_ym(d, size);
    if (is_ym_lha(d, size, size)) {
        const uint32_t orig = le32(d + 0x0B), from = 2u + d[0];
        if (buf == nullptr || cap < orig || work == nullptr) return false;
        const uint32_t done = lh5_unpack(d + from, le32(d + 7), buf, orig, *work);
        return done != 0 && is_ym_raw(buf, done, done) && open_ym(buf, done);
    }
    bool fresh = false;
    if (is_vtx(d, size, fresh)) {
        kind_                 = Kind::Vtx;
        ym_                   = (d[0] | 0x20) == 'y' ? 1 : 0;
        loop_                 = le16(d + 3);
        clock_                = le32(d + 5);
        rate_                 = d[9];
        const uint32_t unpack = le32(d + (fresh ? 0x0C : 0x0A));
        uint32_t at           = fresh ? 0x10u : 0x0Eu;
        title_                = cstring(d, size, at);
        author_               = cstring(d, size, at);
        for (uint32_t i = 0; fresh && i < 3; ++i) {
            if (cstring(d, size, at) == nullptr) return false;
        }
        if (title_ == nullptr || author_ == nullptr || unpack % 14 != 0 || buf == nullptr || cap < unpack || work == nullptr) return false;
        const uint32_t done = lh5_unpack(d + at, size - at, buf, unpack, *work);
        frames_             = done / 14;
        return open_matrix(buf, done, true, 14);
    }
    if (is_ayc(d, size, size)) {
        kind_                = Kind::Ayc;
        clock_               = 1000000;
        frames_              = le16(d);
        const uint32_t bytes = frames_ * kRegs;
        if (buf == nullptr || cap < bytes + kAycRing) return false;
        for (uint32_t r = 0; r < kRegs; ++r) {
            const uint8_t* b = d + 2 + 3 * r;
            if (!ayc_stream(d + le16(b + 1) + 3 * r + 4, d + size, b[0] * 256u, buf + bytes, buf + r * frames_, frames_)) return false;
        }
        return open_matrix(buf, bytes, true, 14);
    }
    if (mym_unpack(d, size, nullptr)) {
        kind_                 = Kind::Mym;
        frames_               = mym_frames(d, size);
        const uint32_t stride = mym_stride(frames_);
        if (buf == nullptr || cap < stride * kRegs || !mym_unpack(d, size, buf)) return false;
        // Регистры подряд, по кадрам трека: шаг fragments * 128 -> frames.
        for (uint32_t r = 1; r < kRegs; ++r) {
            std::memmove(buf + r * frames_, buf + r * stride, frames_);
        }
        open_matrix(buf, frames_ * kRegs, true, 14);
        clock_ = mym_clock();
        return true;
    }
    return false;
}

// Частоты в MYM нет. Периоды - под 1.7734 МГц (сверено с SNDH тех же
// мелодий: 2 МГц / 1.1278), у рипов CPC - под 3.5468 МГц (сверено с .ay CPC:
// 1 МГц * 3.546), их басы упираются в 4095: тон 4095 чаще 1 на 1000 -
// 3546800 Гц, иначе 1773400.
uint32_t Dump::mym_clock() const {
    uint32_t tones = 0, pinned = 0;
    for (uint32_t row = 0; row < frames_; ++row) {
        const uint8_t mixer = value(7, row);
        for (uint32_t c = 0; c < 3; ++c) {
            if ((value(8 + c, row) & 0x1F) == 0 || ((mixer >> c) & 1u) != 0) continue;
            const uint32_t period  = value(2 * c, row) | (value(2 * c + 1, row) & 0x0Fu) << 8;
            tones                 += period > 8 ? 1u : 0u;
            pinned                += period == 0x0FFFu ? 1u : 0u;
        }
    }
    return pinned * 1000u > tones ? 3546800u : 1773400u;
}

uint8_t Dump::value(uint32_t reg, uint32_t row) const {
    if (interleaved_) {
        const uint32_t at = reg * frames_ + row;
        return at < size_ ? d_[at] : 0;
    }
    return (row + 1) * columns_ <= size_ ? d_[row * columns_ + reg] : 0;
}

void Dump::psg_writes() {
    while (pos_ < size_) {
        const uint8_t b = d_[pos_];
        if (b == 0xFE && pos_ + 1 < size_ && d_[pos_ + 1] == 0) {
            pos_ += 2;
            continue;
        }
        if (b >= 0x10) break;
        if (pos_ + 1 >= size_) {
            pos_ = size_;
            break;
        }
        if (b < kRegs) {
            regs_[b] = d_[pos_ + 1];
            env_     = env_ || b == 13;
        }
        pos_ += 2;
    }
}

void Dump::frame(ChipRegs& out) {
    if (kind_ == Kind::Psg) {
        while (pending_ == 0) {
            if (pos_ < size_ && d_[pos_] == 0xFF) {
                ++pos_;
                pending_ = 1;
            } else if (pos_ + 1 < size_ && d_[pos_] == 0xFE) {
                pending_  = 4u * d_[pos_ + 1];
                pos_     += 2;
            } else {
                pos_ = start_;
            }
        }
        if (--pending_ == 0) {
            psg_writes();
            // Кадров дальше нет - петля с этим кадром, как у прочих форматов.
            if (!(pos_ < size_ && d_[pos_] == 0xFF) && !(pos_ + 1 < size_ && d_[pos_] == 0xFE)) {
                pos_ = start_;
                ++loops_;
            }
        }
    } else {
        for (uint32_t r = 0; r < kRegs; ++r) {
            const uint8_t v = value(r, row_);
            if (r != 13) {
                regs_[r] = v;
            } else if (v != 0xFF) {
                regs_[r] = v;
                env_     = true;
            }
        }
        if (++row_ >= frames_) {
            row_ = loop_ < frames_ ? loop_ : 0;
            ++loops_;
        }
    }
    for (uint32_t r = 0; r < kRegs; ++r) {
        out.r[r] = regs_[r] & kMask[r];
    }
    out.env = env_;
    env_    = false;
}

void Dump::text(bool author, char* out, uint32_t cap) const {
    const uint8_t* s = author ? author_ : title_;
    uint32_t n       = 0;
    for (; s != nullptr && s[n] != 0 && n + 1 < cap; ++n) {
        out[n] = static_cast<char>(s[n] < 0x20 ? ' ' : s[n]);
    }
    while (n != 0 && out[n - 1] == ' ') {
        --n;
    }
    out[n] = '\0';
}

} // namespace soundsinth::chiptune
