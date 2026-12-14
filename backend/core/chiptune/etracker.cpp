// SPDX-License-Identifier: MIT
#include "core/chiptune/etracker.h"

#include <cstring>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader = 0x1e;
// Предел байт служебных кодов подряд в потоке сэмпла или орнамента и
// записей таблицы длительностей громкости: испорченный модуль не зацикливает кадр.
constexpr uint32_t kStreamGuard = 4096;
constexpr uint32_t kDecodeGuard = 256;
constexpr uint32_t kMinSize     = 96;
// Подпись: сверяются 8 байт "ETracker", продолжение в файлах бывает разным.
constexpr uint8_t kSignature[8] = {'E', 'T', 'r', 'a', 'c', 'k', 'e', 'r'};
constexpr uint8_t kCompiled[6]  = {0x21, 0xb3, 0x84, 0xc3, 0xef, 0x83}; // ld hl,#84B3 : jp #83EF
// Огибающая половины чипа по команде 0x21-0x2D.
constexpr uint8_t kEnvelope[13] = {0x00, 0x96, 0x9e, 0x9a, 0x86, 0x8e, 0x8a, 0x97, 0x9f, 0x9b, 0x87, 0x8f, 0x8b};
// Номер тона SAA1099 по полутону в октаве.
constexpr uint8_t kTone[12] = {0x05, 0x21, 0x3c, 0x55, 0x6d, 0x84, 0x99, 0xad, 0xc0, 0xd2, 0xe3, 0xf3};
// Пустые сэмпл (строка без тона и шума, уровни 0, петля на неё же) и
// орнамент (смещение 0) исходного проигрывателя - за пределами данных.
constexpr uint32_t kStubSample   = 0x10000;
constexpr uint32_t kStubOrn      = 0x10010;
constexpr uint8_t kSampleBody[5] = {0xfe, 0x01, 0x00, 0x00, 0xfc};
constexpr uint8_t kOrnBody[3]    = {0xfe, 0x00, 0xff};

// Пять смещений заголовка меньше 0x8000.
bool offsets_ok(const uint8_t* d) {
    for (uint32_t i = 0; i < 5; ++i) {
        if (d[2 * i + 1] > 0x7f) return false;
    }
    return true;
}

// Файл данных: смещения и подпись.
bool header_ok(const uint8_t* d) {
    return std::memcmp(d + 10, kSignature, sizeof(kSignature)) == 0 && offsets_ok(d);
}

uint8_t rotr(uint8_t v, uint32_t n) {
    return static_cast<uint8_t>(v >> n | v << (8u - n));
}

uint8_t sub_clamp(uint32_t v, uint32_t att) {
    return static_cast<uint8_t>(v >= att ? v - att : 0u);
}

} // namespace

int32_t ETracker::sniff(const uint8_t* data, uint32_t avail, uint32_t size) {
    if (avail >= kHeader && size >= kMinSize && header_ok(data)) return 0;
    // Песня с проигрывателем: по первым командам; у данных за ним подписи
    // может не быть - смещения, если они в доступных байтах.
    if (avail < sizeof(kCompiled) || size < kCompiledAt + kMinSize || std::memcmp(data, kCompiled, sizeof(kCompiled)) != 0) return -1;
    if (avail >= kCompiledAt + kHeader && !offsets_ok(data + kCompiledAt)) return -1;
    return static_cast<int32_t>(kCompiledAt);
}

// Байт данных или пустых объектов; за концом данных нули - так их видит
// исходный проигрыватель в памяти за файлом.
uint8_t ETracker::byte(uint32_t at) const {
    if (at < size_) return data_[at];
    if (at >= kStubSample && at < kStubSample + sizeof(kSampleBody)) return kSampleBody[at - kStubSample];
    if (at >= kStubOrn && at < kStubOrn + sizeof(kOrnBody)) return kOrnBody[at - kStubOrn];
    return 0;
}

bool ETracker::open(const uint8_t* data, uint32_t size) {
    data_ = data;
    size_ = size < kMaxSize ? size : kMaxSize;
    if (size_ < kMinSize || !offsets_ok(data)) return false;
    // Позиции: от 1 до 255 номеров паттерна, кратных 3; конец - 0xFF в данных.
    uint32_t count = 0, at = word(0);
    for (; at < size_ && byte(at) != 0xff; ++at) {
        const uint8_t v = byte(at);
        if (v < 0x60) {
            if (v % 3u != 0) return false;
            ++count;
        }
    }
    if (count == 0 || count > 255 || at >= size_) return false;
    marker_    = byte(word(8));
    decode_at_ = word(8) + 1u;
    for (Chan& ch : ch_) {
        ch.sample = ch.sample_start = ch.sample_loop = kStubSample;
        ch.orn = ch.orn_start = ch.orn_loop = kStubOrn;
    }
    pos_      = word(0);
    pos_loop_ = pos_;
    next_position();
    loops_ = 0;
    return true;
}

// Следующая позиция: 0xFF - на петлю, 0xFE - метка петли, 0x60+ -
// транспозиция; паттерн ставит указатели всех каналов, счётчики строк
// каналов не трогает.
void ETracker::next_position() {
    for (uint32_t guard = 0; guard < 1024; ++guard) {
        const uint8_t v = byte(pos_++);
        if (v == 0xff) {
            ++loops_;
            pos_ = pos_loop_;
        } else if (v == 0xfe) {
            pos_loop_ = pos_;
        } else if (v >= 0x60) {
            transpose_ = static_cast<uint8_t>(v - 0x60);
        } else {
            const uint32_t entry = word(2) + v * 4u; // v - номер паттерна, умноженный на 3
            for (uint32_t c = 0; c < kChannels; ++c) {
                ch_[c].pattern = word(entry + 2u * c);
            }
            return;
        }
    }
}

// Строка канала: пропуск по счётчику, иначе команды по порядку
// байт до кода пропуска 0xD2+.
void ETracker::row(uint32_t c) {
    Chan& ch = ch_[c];
    if ((--ch.row_count & 0x80u) == 0) return;
    // Огибающая и шум по команде: каналы 0-3 - первой половины чипа, 4-5 -
    // второй.
    const uint32_t half = c >= 4 ? 1u : 0u;
    for (uint32_t guard = 0; guard < 4096; ++guard) {
        const uint8_t b = byte(ch.pattern++);
        if (b >= 0xd2) {
            ch.row_count = static_cast<uint8_t>(b - 0xd2);
            return;
        }
        bool restart = false;
        if (b >= 0x72) {
            ch.note   = static_cast<uint8_t>(b - 0x72);
            ch.sample = ch.sample_start;
            restart   = true;
        } else if (b >= 0x52) {
            ch.sample_start = word(word(4) + 2u * (b - 0x52u));
            ch.sample_loop  = kStubSample;
            ch.sample       = ch.sample_start;
            restart         = true;
        } else if (b == 0x51) {
            next_position();
        } else if (b == 0x50) {
            ch.sample = kStubSample;
            restart   = true;
        } else if (b >= 0x30) {
            ch.orn_start = word(word(6) + 2u * (b - 0x30u));
            ch.orn_loop  = kStubOrn;
            restart      = true;
        } else if (b >= 0x2e) {
            ch.swap = static_cast<uint8_t>(b - 0x2e);
        } else if (b >= 0x21) {
            env_[half] = kEnvelope[b - 0x21];
        } else if (b >= 0x11) {
            ch.att = static_cast<uint8_t>(b - 0x11);
        } else if (b >= 0x0f) {
            noise_[half] = b == 0x0f ? 0 : 3;
        } else {
            tempo_ = static_cast<uint8_t>(b + 1);
        }
        // Нота, сэмпл, пауза и орнамент: орнамент с начала, все счётчики
        // повтора в 1 - сэмпл и орнамент читаются с нового места в этом же кадре.
        if (restart) {
            ch.orn       = ch.orn_start;
            ch.orn_count = ch.dev_count = ch.vol_count = 1;
        }
    }
}

// Кадр канала: строка тона, орнамент, тон, уровни.
// Сдвиг тона сэмпла: новый, когда истёк счётчик; коды 0xFE/0xFC - петля,
// чётный байт - длительность следующего сдвига.
void ETracker::step_sample(Chan& ch) {
    if (--ch.dev_count == 0) {
        uint8_t count = 1;
        for (uint32_t guard = 0; guard < kStreamGuard; ++guard) {
            const uint8_t b = byte(ch.sample++);
            if ((b & 1u) != 0) {
                ch.dev_count = count;
                ch.dev_hi    = rotr(b, 1);
                ch.dev_lo    = byte(ch.sample++);
                break;
            }
            if (b == 0xfe) {
                ch.sample_loop = ch.sample;
            } else if (b == 0xfc) {
                ch.sample = ch.sample_loop;
            } else {
                count = static_cast<uint8_t>((b >> 1) + 2u);
            }
        }
    }
}

// Сдвиг ноты орнаментом: коды 0xFF/0xFE - петля, от 0x60 - длительность.
void ETracker::step_ornament(Chan& ch) {
    if (--ch.orn_count == 0) {
        uint8_t count = 1;
        for (uint32_t guard = 0; guard < kStreamGuard; ++guard) {
            const uint8_t b = byte(ch.orn++);
            if (b < 0x60) {
                ch.orn_count = count;
                ch.orn_value = b;
                break;
            }
            if (b == 0xff) {
                ch.orn = ch.orn_loop;
            } else if (b == 0xfe) {
                ch.orn_loop = ch.orn;
            } else {
                count = static_cast<uint8_t>(b + 2u - 0x60u);
            }
        }
    }
}

// Тон: нота с орнаментом и транспозицией (полутон 0x5F - без ноты) плюс
// сдвиг сэмпла.
uint32_t ETracker::tone(const Chan& ch) const {
    uint32_t tone = 0x7ff;
    uint8_t ht    = static_cast<uint8_t>(ch.orn_value + ch.note);
    if (ht != 0x5f) {
        const uint32_t sum = static_cast<uint32_t>(ht) + transpose_;
        ht                 = static_cast<uint8_t>(sum >= 0x100 ? sum - 0x60 : sum);
        tone               = (ht / 12u) << 8 | kTone[ht % 12u];
    }
    return (tone + (static_cast<uint32_t>(ch.dev_hi) << 8 | ch.dev_lo)) & 0xffffu;
}

// Громкости из потока сэмпла: длительность - за маркером или по таблице.
void ETracker::step_levels(Chan& ch) {
    if (--ch.vol_count == 0) {
        uint8_t v = byte(ch.sample++);
        if (v == marker_) {
            ch.vol_count = byte(ch.sample++);
            v            = byte(ch.sample++);
        } else {
            ch.vol_count = 1;
            for (uint32_t p = decode_at_, guard = 0; byte(p) != 0 && guard < kDecodeGuard; p += 2, ++guard) {
                if (byte(p) == v) {
                    ch.vol_count = byte(p + 1);
                    v            = byte(ch.sample++);
                    break;
                }
            }
        }
        ch.levels = v;
    }
}

uint16_t ETracker::synth(Chan& ch) {
    step_sample(ch);
    step_ornament(ch);
    const uint32_t t = tone(ch);
    step_levels(ch);
    return static_cast<uint16_t>(t);
}

void ETracker::frame(SaaRegs& out) {
    if (--line_count_ == 0) {
        for (uint32_t c = 0; c < kChannels; ++c) {
            row(c);
        }
        noise_or_   = static_cast<uint8_t>(noise_[1] << 4 | noise_[0]);
        line_count_ = tempo_;
    }
    SaaRegs f;
    uint8_t octave[kChannels], noise_reg[2] = {};
    for (uint32_t c = 0; c < kChannels; ++c) {
        Chan& ch         = ch_[c];
        const uint16_t t = synth(ch);
        octave[c]        = static_cast<uint8_t>((t >> 8) & 7u);
        f.r[0x08 + c]    = static_cast<uint8_t>(t & 0xffu);
        // Флаги строки: тон, шум, частота шума - разряды 3-6 dev_hi.
        const uint8_t flags = static_cast<uint8_t>((ch.dev_hi >> 3) & 0x0fu);
        if ((flags & 1u) != 0) f.r[0x14] |= static_cast<uint8_t>(1u << c);
        if ((flags & 2u) != 0) f.r[0x15] |= static_cast<uint8_t>(1u << c);
        // Частоту шума половины берёт её первый канал (0 или 3), каналы с
        // шумом перебивают. Байт - флаги, повёрнутые на 2: в разрядах 6-7
        // тон и шум канала, SAA1099 их не читает, но так пишет исходник.
        if (c == 0 || c == 3 || (flags & 2u) != 0) noise_reg[c >= 3 ? 1 : 0] = rotr(flags, 2);
        const uint32_t left = sub_clamp(ch.levels & 0x0fu, ch.att), right = sub_clamp(ch.levels >> 4, ch.att);
        f.r[c] = static_cast<uint8_t>(ch.swap != 0 ? left << 4 | right : right << 4 | left);
    }
    f.r[0x0e] = octave[5]; // исходник пишет и сюда старший байт тона канала 5
    f.r[0x10] = static_cast<uint8_t>(octave[1] << 4 | octave[0]);
    f.r[0x11] = static_cast<uint8_t>(octave[3] << 4 | octave[2]);
    f.r[0x12] = static_cast<uint8_t>(octave[5] << 4 | octave[4]);
    f.r[0x16] = static_cast<uint8_t>(rotr(noise_reg[1], 4) | noise_reg[0] | noise_or_);
    f.r[0x18] = env_[0];
    f.r[0x19] = env_[1];
    f.r[0x1c] = 0x01; // звук включён
    out       = f;
}

} // namespace soundsinth::chiptune
