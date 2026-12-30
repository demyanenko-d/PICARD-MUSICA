// SPDX-License-Identifier: MIT
#include "core/chiptune/dump.h"

#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "util/le_bytes.h"
#include "core/chiptune/ay_tables.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kAtariStClockHz = 2000000; // такт YM2149 Atari ST
constexpr uint32_t kMinClockHz = 100000, kMaxClockHz = 10000000;

constexpr uint32_t kYm5Row  = 16; // кадр YM5/6: 14 регистров и 2 байта эффектов
constexpr uint32_t kMaxRate = 1000;
constexpr uint32_t kYm2Min = 4 + kAySoundRegs * 50, kYm5Min = 34 + kYm5Row * 25, kYm5Max = 34 + kYm5Row * 100 * 1800;
constexpr uint32_t kYm5Header = 0x22, kAycHeader = 50, kAycRing = 1024;

using util::be16;
using util::be32;
using util::le16;
using util::le32;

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
constexpr uint32_t kMymHeaderBits = 16; // число кадров и 2 байта до потока
// Код значения в фрагменте MYM: 0 - повтор, 11 - новое значение, 10 - ссылка назад.
enum class MymCode : uint8_t { Repeat, Value, Back };
constexpr uint8_t kMymBits[kAySoundRegs] = {8, 4, 8, 4, 8, 4, 5, 8, 5, 5, 5, 8, 8, 8};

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
    uint32_t pos          = kMymHeaderBits;
    auto bits             = [&](uint32_t n) {
        uint32_t v = 0;
        for (; n != 0; --n, ++pos) {
            const uint32_t byte = pos >> 3;
            v                   = v << 1 | (byte < size ? (d[byte] >> (7u - (pos & 7u))) & 1u : 0u);
        }
        return v;
    };
    uint8_t cur[kAySoundRegs] = {};
    for (uint32_t n = 0; n < frames; n += kMymFrag) {
        for (uint32_t r = 0; r < kAySoundRegs; ++r) {
            uint8_t* row = out != nullptr ? out + r * stride + n : nullptr;
            if (bits(1) == 0) {
                if (row != nullptr) std::memset(row, cur[r], kMymFrag);
                continue;
            }
            for (uint32_t i = 0; i < kMymFrag;) {
                if (pos > limit) return false;
                const MymCode code = bits(1) == 0 ? MymCode::Repeat : bits(1) != 0 ? MymCode::Value : MymCode::Back;
                switch (code) {
                    case MymCode::Repeat:
                        if (row != nullptr) row[i] = cur[r];
                        ++i;
                        break;
                    case MymCode::Value:
                        cur[r] = static_cast<uint8_t>(bits(kMymBits[r]));
                        if (row != nullptr) row[i] = cur[r];
                        ++i;
                        break;
                    case MymCode::Back: {
                        // Копия num значений с позиции back + i фрагмента назад.
                        const uint32_t back = bits(7), num = bits(7) + 1u;
                        if (n == 0 || back + num > kMymFrag || i + num > kMymFrag) return false; // кодировщик MYM таких ссылок не даёт: поток не MYM
                        for (const uint32_t stop = i + num; i < stop; ++i) {
                            if (row != nullptr) cur[r] = row[i] = row[static_cast<int32_t>(i + back) - static_cast<int32_t>(kMymFrag)];
                        }
                        break;
                    }
                }
            }
        }
    }
    const uint32_t end = (pos + 7u) >> 3;
    return end + 2u >= size && end <= size + kMymOver;
}

// Сжатые данные архива LHA level 0: место и длина. У 16 файлов YM Archive v5
// (Whittacker) размеры затёрты буквами "xx": место - за именем, длина - до
// конца файла без нуля в конце, как чинит Ay_Emul.
struct LhaData {
    uint32_t from, bytes;
};
LhaData lha_data(const uint8_t* d, uint32_t size) {
    if (d[0] != 'x' || d[1] != 'x' || d[7] != 'x' || d[8] != 'x') return {2u + d[0], le32(d + 7)};
    const uint32_t from = 24u + d[0x15];
    return {from, size > from + 1u ? size - from - 1u : 0u};
}

// Архив LHA level 0 с одним файлом -lh5-, по размеру - распакованный YM.
bool is_ym_lha(const uint8_t* d, uint32_t head, uint32_t size) {
    if (head < 0x16 || d[0] < 0x16 || std::memcmp(d + 2, "-lh5-", 5) != 0 || (d[0x13] & 0xd8) != 0 || d[0x14] != 0) return false;
    const LhaData packed = lha_data(d, size);
    const uint32_t orig  = le32(d + 0x0b);
    return packed.bytes <= size && packed.from + packed.bytes + 1u <= size && orig >= kYm5Min && orig <= kYm5Max;
}

// Длина распакованного VTX: у нового заголовка - с 0x0C, у старого - с 0x0A.
uint32_t vtx_unpacked(const uint8_t* d, bool fresh) {
    return le32(d + (fresh ? 0x0c : 0x0a));
}

// Начало потока регистра r в AYC: смещение в записи r - от неё самой.
uint32_t ayc_stream_at(const uint8_t* d, uint32_t r) {
    return le16(d + 3 + 3 * r) + 3 * r + 4;
}

// VTX: тип чипа, раскладка, частоты и размер распакованного. Новый
// заголовок 16 байт ("ay", "ym"), старый 14 ("AY", "YM").
bool is_vtx(const uint8_t* d, uint32_t head, bool& fresh) {
    if (head < 16) return false;
    const uint32_t type = le16(d);
    fresh               = type == 0x7961 || type == 0x6d79;
    if (!fresh && type != 0x5941 && type != 0x4d59) return false;
    const uint32_t clock = le32(d + 5), unpacked = vtx_unpacked(d, fresh);
    return (d[2] & 7) <= 6 && d[9] >= 25 && clock >= kMinClockHz && clock <= kMaxClockHz && unpacked >= kAySoundRegs * 25 &&
           unpacked <= kAySoundRegs * 100 * 1800;
}

// AYC, проверка как у ZXTune: поток R0 сразу за заголовком, 6 байт 0xFF,
// кольца 256 или 1024, начала потоков не убывают.
bool is_ayc(const uint8_t* d, uint32_t head, uint32_t size) {
    if (head < kAycHeader + 14 || size < kAycHeader + 14 || d[1] > 0x75 || le16(d + 3) != 0x2e) return false;
    for (uint32_t i = 0x2c; i < kAycHeader; ++i) {
        if (d[i] != 0xff) return false;
    }
    uint32_t start = kAycHeader;
    for (uint32_t r = 0; r < kAySoundRegs; ++r) {
        const uint8_t* b  = d + 2 + 3 * r;
        const uint32_t at = ayc_stream_at(d, r);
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

// Длина ссылки AYC: байт хранит 256 - n, 0 - 256.
uint32_t ayc_count(uint32_t raw) {
    const uint32_t n = (256 - raw) & 0xff;
    return n == 0 ? 256 : n;
}

// Поток регистра AYC: count значений, литералы и ссылки на абсолютную
// позицию в кольце; флаги - байтом на 8 значений, со старшего бита; первое
// значение - литерал без флага. false - поток испорчен.
bool ayc_stream(const uint8_t* p, const uint8_t* end, uint32_t ring_size, uint8_t* ring, uint8_t* out, uint32_t count) {
    std::memset(ring, 0, ring_size);
    uint32_t cursor = 0, flags = 0, left = 1;
    auto read = [&p, end](uint32_t& v) {
        if (p >= end) return false;
        v = *p++;
        return true;
    };
    while (count != 0) {
        if (left == 0) {
            if (!read(flags)) return false;
            left = 8;
        }
        const bool literal   = (flags & 0x80u) == 0;
        flags              <<= 1;
        --left;
        if (literal) {
            uint32_t v = 0;
            if (!read(v)) return false;
            ring[cursor] = static_cast<uint8_t>(v);
            *out++       = static_cast<uint8_t>(v);
            cursor       = (cursor + 1) & (ring_size - 1);
            --count;
            continue;
        }
        uint32_t n = 0, src = 0, hi = 0;
        if (!read(n) || !read(src) || (ring_size == kAycRing && !read(hi))) return false;
        n    = ayc_count(n);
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
    if (is_ym_lha(d, size, size)) return le32(d + 0x0b);
    if (!is_ym_raw(d, size, size) && is_vtx(d, size, fresh)) return vtx_unpacked(d, fresh);
    if (is_ayc(d, size, size)) return le16(d) * kAySoundRegs + kAycRing;
    if (mym_unpack(d, size, nullptr)) return mym_need(d, size);
    return 0;
}

uint32_t Dump::mym_need(const uint8_t* d, uint32_t size) {
    return mym_stride(mym_frames(d, size)) * kAySoundRegs;
}

bool Dump::open_mym_known(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap) {
    new (this) Dump();
    return open_mym(d, size, buf, cap);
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
        frames_  = (size - 4) / kAySoundRegs;
        // Дампы Atari ST: YM2149 на 2 МГц, как у ST-Sound (ATARI_CLOCK). Замер по
        // строю: на 2 МГц в сетку A=440 ложатся 138 из 149 файлов, на 1.75 - ни один.
        clock_     = kAtariStClockHz;
        chip_type_ = ChipType::Ym;
        if (d[3] == 'b') {
            if (4 + frames_ * kAySoundRegs + 4 > size) return false;
            // Петля YM3b в файлах встречается в обоих порядках байтов: берётся
            // меньшее из двух прочтений.
            const uint32_t loop_be = be32(d + 4 + frames_ * kAySoundRegs);
            const uint32_t loop_le = util::bswap32(loop_be);
            loop_                  = loop_be < loop_le ? loop_be : loop_le;
        }
        return open_matrix(d + 4, frames_ * kAySoundRegs, true, kAySoundRegs);
    }
    version_ = d[2] == '5' ? 0x500u : 0x600u;
    frames_  = be32(d + 0x0c);
    clock_   = be32(d + 0x16);
    // Испорченный заголовок: разряд 30 - второй чип, гигагерцы - срыв звука.
    if (clock_ < kMinClockHz || clock_ > kMaxClockHz) clock_ = kAtariStClockHz;
    if (clock_ == kAtariStClockHz) chip_type_ = ChipType::Ym; // 1770 из 2072 - Atari ST
    const uint32_t f = be16(d + 0x1a);
    rate_            = f != 0 && f <= kMaxRate ? f : 50u; // таймер Atari: до 300 Гц
    loop_            = be32(d + 0x1c);
    // Дополнительный заголовок (ExtraSize), затем ударные.
    uint32_t at         = kYm5Header + be16(d + 0x20);
    const uint32_t attr = be32(d + 0x10);
    if (at > size) return false;
    drums_ = {d + at, be16(d + 0x14), (attr & 2u) != 0, (attr & 4u) != 0};
    for (uint32_t i = 0; i < drums_.count; ++i) {
        if (size - at < 4 || be32(d + at) > size - at - 4) return false;
        at += 4u + be32(d + at);
    }
    title_  = cstring(d, size, at);
    author_ = cstring(d, size, at);
    if (title_ == nullptr || author_ == nullptr || cstring(d, size, at) == nullptr || at + 4 > size) return false;
    // Кадров - не больше, чем есть в файле.
    const uint32_t have = (size - 4 - at) / kYm5Row;
    if (frames_ > have) frames_ = have;
    if (!open_matrix(d + at, size - 4 - at, (attr & 1u) != 0, kYm5Row)) return false;
    fx_ = scan_fx();
    return true;
}

// Есть ли в записи кадр с заведённым таймером: канал эффекта в R1 или R3,
// делитель в R6 или R8, счётчик в R14 или R15.
SOUNDSINTH_COLD bool Dump::scan_fx() const {
    for (uint32_t row = 0; row < frames_; ++row) {
        for (uint32_t s = 0; s < 2; ++s) {
            if ((value(1 + 2 * s, row) & 0x30) != 0 && (value(6 + 2 * s, row) & 0xe0) != 0 && value(14 + s, row) != 0) return true;
        }
    }
    return false;
}

const uint8_t* Dump::drum(uint32_t i, uint32_t& size) const {
    const uint8_t* p = drums_.data;
    for (; i != 0; --i) {
        p += 4u + be32(p);
    }
    size = be32(p);
    return p + 4;
}

// PSG: поток записей регистров с маркерами кадров.
bool Dump::open_psg(const uint8_t* d, uint32_t size) {
    kind_ = Kind::Psg;
    d_    = d;
    size_ = size;
    // Записи до первого кадра теряются, как у ZXTune.
    uint32_t p = d[4] == kPsgFrame ? 4u : 16u;
    while (p < size && (d[p] < 0x10 || (at_skip_marker(p) && d[p + 1] == 0))) {
        p += 2;
    }
    if (!at_frame_marker(p) && !at_skip_marker(p)) return false;
    start_ = pos_ = p;
    return true;
}

// YM в архиве LHA -lh5-: распаковка в buf.
bool Dump::open_lha(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap, Lh5Work* work) {
    const uint32_t orig  = le32(d + 0x0b);
    const LhaData packed = lha_data(d, size);
    if (buf == nullptr || cap < orig || work == nullptr) return false;
    const uint32_t done = lh5_unpack(d + packed.from, packed.bytes, buf, orig, *work);
    return done != 0 && is_ym_raw(buf, done, done) && open_ym(buf, done);
}

// VTX: заголовок, строки текста, матрица регистров в -lh5-.
bool Dump::open_vtx(const uint8_t* d, uint32_t size, bool fresh, uint8_t* buf, uint32_t cap, Lh5Work* work) {
    kind_                 = Kind::Vtx;
    chip_type_            = (d[0] | 0x20) == 'y' ? ChipType::Ym : ChipType::Ay;
    layout_mode_          = d[2];
    loop_                 = le16(d + 3);
    clock_                = le32(d + 5);
    rate_                 = d[9];
    const uint32_t unpack = vtx_unpacked(d, fresh);
    uint32_t at           = fresh ? 0x10u : 0x0eu;
    title_                = cstring(d, size, at);
    author_               = cstring(d, size, at);
    for (uint32_t i = 0; fresh && i < 3; ++i) {
        if (cstring(d, size, at) == nullptr) return false;
    }
    if (title_ == nullptr || author_ == nullptr || unpack % kAySoundRegs != 0 || buf == nullptr || cap < unpack || work == nullptr) return false;
    const uint32_t done = lh5_unpack(d + at, size - at, buf, unpack, *work);
    frames_             = done / kAySoundRegs;
    return open_matrix(buf, done, true, kAySoundRegs);
}

// AYC: 14 потоков регистров со своими кольцами.
bool Dump::open_ayc(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap) {
    kind_                = Kind::Ayc;
    clock_               = 1000000;
    frames_              = le16(d);
    const uint32_t bytes = frames_ * kAySoundRegs;
    if (buf == nullptr || cap < bytes + kAycRing) return false;
    for (uint32_t r = 0; r < kAySoundRegs; ++r) {
        const uint8_t* b = d + 2 + 3 * r;
        if (!ayc_stream(d + ayc_stream_at(d, r), d + size, b[0] * 256u, buf + bytes, buf + r * frames_, frames_)) return false;
    }
    return open_matrix(buf, bytes, true, kAySoundRegs);
}

// MYM: упакованные фрагменты по 128 кадров.
bool Dump::open_mym(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap) {
    kind_                 = Kind::Mym;
    frames_               = mym_frames(d, size);
    const uint32_t stride = mym_stride(frames_);
    if (buf == nullptr || cap < stride * kAySoundRegs || !mym_unpack(d, size, buf)) return false;
    // Регистры подряд, по кадрам трека: шаг fragments * 128 -> frames.
    for (uint32_t r = 1; r < kAySoundRegs; ++r) {
        std::memmove(buf + r * frames_, buf + r * stride, frames_);
    }
    open_matrix(buf, frames_ * kAySoundRegs, true, kAySoundRegs);
    clock_ = mym_clock();
    return true;
}

bool Dump::open(const uint8_t* d, uint32_t size, uint8_t* buf, uint32_t cap, Lh5Work* work) {
    new (this) Dump();
    if (size > 16 && std::memcmp(d, "PSG\x1A", 4) == 0) return open_psg(d, size);
    if (is_ym_raw(d, size, size)) return open_ym(d, size);
    if (is_ym_lha(d, size, size)) return open_lha(d, size, buf, cap, work);
    bool fresh = false;
    if (is_vtx(d, size, fresh)) return open_vtx(d, size, fresh, buf, cap, work);
    if (is_ayc(d, size, size)) return open_ayc(d, size, buf, cap);
    if (mym_unpack(d, size, nullptr)) return open_mym(d, size, buf, cap);
    return false;
}

// Частоты в MYM нет. Периоды - под 1.7734 МГц (сверено с SNDH тех же
// мелодий: 2 МГц / 1.1278), у рипов CPC - под 3.5468 МГц (сверено с .ay CPC:
// 1 МГц * 3.546), их басы упираются в 4095: тон 4095 чаще 1 на 1000 -
// kMymCpcRipHz, иначе kMymPlayHz.
uint32_t Dump::mym_clock() const {
    uint32_t tones = 0, pinned = 0;
    for (uint32_t row = 0; row < frames_; ++row) {
        const uint8_t mixer = value(7, row);
        for (uint32_t c = 0; c < 3; ++c) {
            if ((value(8 + c, row) & 0x1f) == 0 || ((mixer >> c) & 1u) != 0) continue;
            const uint32_t period  = value(2 * c, row) | (value(2 * c + 1, row) & 0x0fu) << 8;
            tones                 += period > 8 ? 1u : 0u;
            pinned                += period == 0x0fffu ? 1u : 0u;
        }
    }
    return pinned * 1000u > tones ? kMymCpcRipHz : kMymPlayHz;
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
        if (at_skip_marker(pos_) && d_[pos_ + 1] == 0) {
            pos_ += 2;
            continue;
        }
        if (b >= 0x10) break;
        if (pos_ + 1 >= size_) {
            pos_ = size_;
            break;
        }
        if (b < kAySoundRegs) {
            regs_[b] = d_[pos_ + 1];
            env_     = env_ || b == 13;
        }
        pos_ += 2;
    }
}

// Кадр PSG: маркер кадра или пропуска, на последнем кадре пропуска -
// записи регистров до следующего маркера.
void Dump::frame_psg() {
    while (pending_ == 0) {
        if (at_frame_marker(pos_)) {
            ++pos_;
            pending_ = 1;
        } else if (at_skip_marker(pos_)) {
            pending_  = 4u * d_[pos_ + 1];
            pos_     += 2;
        } else {
            pos_ = start_;
        }
    }
    if (--pending_ == 0) {
        psg_writes();
        // Кадров дальше нет - петля с этим кадром, как у прочих форматов.
        if (!at_frame_marker(pos_) && !at_skip_marker(pos_)) {
            pos_ = start_;
            ++loops_;
        }
    }
}

// Кадр матрицы регистров; R13 = 0xFF - форма огибающей не пишется.
// YM2! (драйвер Mad Max), как ST-Sound: R0-R10 каждый кадр; огибающая только
// при записанном R13 - R11 из файла, R12 = 0, форма 10 (в R12 у драйвера
// делитель ударной). Бит 7 R10 - ударная на канале C: её отсчётов нет, канал
// молчит, а не играет тоном или шумом с громкостью "номер ударной".
void Dump::frame_ym2() {
    for (uint32_t r = 0; r <= 10; ++r) {
        regs_[r] = value(r, row_);
    }
    if (value(13, row_) != 0xff) {
        regs_[11] = value(11, row_);
        regs_[12] = 0;
        regs_[13] = 10;
        env_      = true;
    }
    if ((regs_[10] & 0x80) != 0) {
        regs_[7]  |= 0x24;
        regs_[10]  = 0;
    }
}

void Dump::frame_matrix() {
    if (version_ == 0x200u) {
        frame_ym2();
    } else {
        for (uint32_t r = 0; r < kAySoundRegs; ++r) {
            const uint8_t v = value(r, row_);
            if (r != 13) {
                regs_[r] = v;
            } else if (v != 0xff) {
                regs_[r] = v;
                env_     = true;
            }
        }
    }
    if (++row_ >= frames_) {
        row_ = loop_ < frames_ ? loop_ : 0;
        ++loops_;
    }
}

void Dump::frame(ChipRegs& out) {
    if (kind_ == Kind::Psg) {
        frame_psg();
    } else {
        frame_matrix();
    }
    for (uint32_t r = 0; r < kAySoundRegs; ++r) {
        out.r[r] = regs_[r] & chips::AyChip::reg_mask(r);
    }
    out.env = env_;
    env_    = false;
}

// Строки заголовка проверены при открытии (cstring): ноль в них есть; у
// VTX они в файле, а d_ - в распакованном, поэтому без границы.
void Dump::text(bool author, char* out, uint32_t cap) const {
    clean_text(author ? author_ : title_, nullptr, out, cap);
}

} // namespace soundsinth::chiptune
