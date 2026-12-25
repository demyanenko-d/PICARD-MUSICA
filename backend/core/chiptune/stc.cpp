// SPDX-License-Identifier: MIT
#include "core/chiptune/stc.h"

#include <cstring>
#include <new>

#include "util/le_bytes.h"

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader   = 27; // сэмплы - сразу за заголовком
constexpr uint32_t kSample   = 99;
constexpr uint32_t kOrnament = 33;
constexpr uint32_t kPattern  = 7;
constexpr uint32_t kLines    = 32; // строк сэмпла и орнамента
constexpr uint32_t kMinSize  = 128;
constexpr uint32_t kMinRows  = 5;
constexpr uint8_t kLowNote   = 0x8f; // образ ST1: нота -1; у STC это период 0xEE

using util::le16;

// Запись сэмпла STC: номер, 32 строки по 3 байта, начало и длина петли.
constexpr uint32_t kSampleLoop    = 97;
constexpr uint32_t kSampleLoopLen = 98;

// Файл ST1: 15 сэмплов по 130 байт, позиции парами байт, длина, орнаменты по
// 32 байта, темп, строк в паттерне, паттерны по 576.
constexpr uint32_t kSt1Sample    = 130;
constexpr uint32_t kSt1Positions = 1950;
constexpr uint32_t kSt1Length    = 2462;
constexpr uint32_t kSt1Orns      = 2463;
constexpr uint32_t kSt1Tempo     = 3007;
constexpr uint32_t kSt1Rows      = 3008;
constexpr uint32_t kSt1Patterns  = 3009;
constexpr uint32_t kSt1Pattern   = 576;
constexpr uint32_t kSt1MinSize   = kSt1Patterns + kSt1Pattern;

// Образ: заголовок STC, 16 сэмплов по 99 байт с номерами 0..15, 16 орнаментов
// по 33 байта, позиции, таблица паттернов до 32 записей и байт 0 за ней,
// дальше потоки каналов. Сэмпл или орнамент, которого в модуле нет, получает
// номер 0xFE и в таблице не находится (у образа, strict() - отказ открыть модуль).
constexpr uint32_t kImgOrns    = kHeader + 16 * kSample;    // 1611
constexpr uint32_t kImgPos     = kImgOrns + 16 * kOrnament; // 2139
constexpr uint32_t kImgPats    = kImgPos + 1 + 2 * 256;     // 2652
constexpr uint32_t kImgStreams = kImgPats + 32 * kPattern + 1;
constexpr uint8_t kMissing     = 0xfe;
static_assert(kImgStreams == 2877, "image layout");

void img_header(uint8_t* b, uint8_t tempo) {
    std::memset(b, 0, kImgStreams);
    b[0] = tempo;
    util::put_le16(b + 1, kImgPos);
    util::put_le16(b + 3, kImgOrns);
    util::put_le16(b + 5, kImgPats);
    for (uint32_t k = 0; k < 16; ++k) {
        b[kHeader + k * kSample]    = kMissing;
        b[kImgOrns + k * kOrnament] = kMissing;
    }
}

// Строка сэмпла STC: громкость, шум, маски шума и тона, добавка к периоду
// модулем mag и знаком (plus - прибавить).
void img_line(uint8_t* p, uint32_t level, uint32_t noise, bool noise_off, bool tone_off, uint32_t mag, bool plus) {
    p[0] = static_cast<uint8_t>(((mag >> 8) & 0x0fu) << 4 | (level & 0x0fu));
    p[1] = static_cast<uint8_t>((noise_off ? 0x80u : 0u) | (tone_off ? 0x40u : 0u) | (plus ? 0x20u : 0u) | (noise & 0x1fu));
    p[2] = static_cast<uint8_t>(mag);
}

// Текст компилятора перед паттернами: 28 байт подписи, 27 названия и автора.
// Плеер Z80 ищет записи по номеру и его не замечает; 0 - текста нет.
constexpr uint32_t kCompiled = 55;
uint32_t compiled_text(const uint8_t* d, uint32_t pat) {
    static constexpr char kSt[] = "SOUND TRACKER COMPILATION OF ";
    if (pat < kHeader + kCompiled) return 0;
    const uint8_t* t = d + pat - kCompiled;
    return std::memcmp(t, kSt, sizeof(kSt) - 2) == 0 || std::memcmp(t, kKsaId, sizeof(kKsaId) - 2) == 0 ? kCompiled : 0;
}

bool st3_id(const uint8_t* d, uint32_t size) {
    return 9u + 55u <= size && std::memcmp(d + 9, kKsaId, sizeof(kKsaId) - 1) == 0;
}

// Ячейка ST1 (3 байта): байт 0 - пауза (бит 7), полутон (биты 3-6, 0 - ноты
// нет) и октава; байт 1 - сэмпл и эффект; байт 2 - параметр эффекта.
bool st1_pause(const uint8_t* ch) {
    return (ch[0] & 0x80u) != 0;
}
bool st1_has_note(const uint8_t* ch) {
    return (ch[0] & 0x78u) != 0;
}

// Поток канала c паттерна ST1 (nullptr - пустой) в коды STC с out; возвращает
// число записанных байт. Сэмпл и огибающая пишутся только при смене.
uint32_t st1_stream(const uint8_t* pat, uint32_t c, uint32_t rows, uint8_t* out) {
    static constexpr uint8_t kHalftones[16] = {0xff, 0xff, 9, 10, 11, 0xff, 0, 1, 2, 3, 4, 0xff, 5, 6, 7, 8};
    uint32_t n = 0, smp = 0, env_type = 0, env_tone = 0;
    for (uint32_t r = 0; r < rows; ++r) {
        const uint8_t* ch = pat != nullptr ? pat + r * 9 + 3 * c : nullptr;
        if (ch == nullptr || (!st1_pause(ch) && !st1_has_note(ch))) {
            out[n++] = 0x81;
            continue;
        }
        if (st1_pause(ch)) {
            out[n++] = 0x80;
            continue;
        }
        const uint32_t sample = ch[1] >> 4u, effect = ch[1] & 0x0fu;
        if (sample != 0 && sample != smp) out[n++] = static_cast<uint8_t>(0x60u + sample);
        smp = sample;
        if (effect == 15) {
            out[n++] = static_cast<uint8_t>(0x70u + (ch[2] & 0x0fu));
            env_type = 0;
        } else if (effect == 8 || effect == 10 || effect == 12 || effect == 13 || effect == 14) {
            if (effect != env_type || ch[2] != env_tone) {
                env_type = effect;
                env_tone = ch[2];
                out[n++] = static_cast<uint8_t>(0x80u + effect);
                out[n++] = ch[2];
            }
        } else if (effect == 1) {
            out[n++] = 0x82;
            env_type = 0;
        }
        const uint32_t note = (kHalftones[(ch[0] & 0x78u) >> 3] + 12u * (ch[0] & 7u)) & 0xffu; // 0xFF - нота -1
        out[n++]            = note == 0xff ? kLowNote : static_cast<uint8_t>(note);
    }
    out[n++] = 0xff;
    return n;
}

} // namespace

bool Stc::sniff(const uint8_t* data, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || data[0] == 0 || data[0] > 0x20 || data[2] > 7 || data[4] > 7 || data[6] > 8 || data[27] > 15) return false;
    // Области: заголовок, сэмплы, позиции, орнаменты, паттерны, конец.
    const uint32_t pos = le16(data + 1), orn = le16(data + 3), pat = le16(data + 5);
    enum { Header, Samples, Positions, Orns, Patterns, End, Count };
    const uint32_t addr[Count] = {0, kHeader, pos, orn, pat, size};
    // Первый орнамент бывает перекрыт сэмплами или позициями.
    auto overlap = [orn](uint32_t start, uint32_t need) { return start < orn && start + need > orn && start + need < orn + kOrnament; };
    if (area_size(addr, Header) != kHeader || area_size(addr, End) != kUndefined) return false;
    const uint32_t samples = area_size(addr, Samples), poss = area_size(addr, Positions);
    uint32_t orns = area_size(addr, Orns);
    if (orns != kUndefined && orns >= kCompiled && orns % kOrnament == kCompiled % kOrnament) orns -= compiled_text(data, pat);
    if (!((samples != 0 && samples % kSample == 0) || overlap(kHeader, kSample))) return false;
    if (orns == 0 || orns == kUndefined || orns % kOrnament != 0 || pos + 3u > size) return false;
    const uint32_t need = 3u + 2u * data[pos];
    if (!((poss != 0 && poss == need) || overlap(pos, need))) return false;
    return size >= orn + kOrnament && size >= pat + kPattern;
}

// Записи таблицы с номером в первом байте: первая с каждым нужным номером
// (used - маска). У паттернов номер 0..32, иной - конец таблицы. false -
// таблица вышла за конец данных раньше, чем нашлось всё нужное.
bool Stc::table(uint32_t base, uint32_t bytes, uint32_t count, uint64_t used, bool patterns, const uint8_t** out) {
    uint64_t done = 0;
    for (uint32_t i = 0; i < count && done != used; ++i) {
        const uint32_t at = base + i * bytes;
        if (at + bytes > size_) return false;
        extend_end(end_, at + bytes);
        const uint32_t n = data_[at];
        if (patterns && n >= kPatterns) break;
        if (n >= kPatterns || (used & ~done & (1ull << n)) == 0) continue;
        done   |= 1ull << n;
        out[n]  = data_ + at;
    }
    return !strict() || done == used;
}

// Ячейка с байта at; возвращает начало следующей. broken - аргумент огибающей
// за концом данных.
uint32_t Stc::decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x5f) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd);
            break;
        }
        if (cmd <= 0x6f) {
            cell.sample = static_cast<int8_t>(cmd - 0x60);
        } else if (cmd <= 0x7f || cmd == 0x82) {
            cell.orn      = static_cast<int8_t>(cmd <= 0x7f ? cmd - 0x70 : 0u);
            cell.env_off  = true;
            cell.env_last = false;
        } else if (cmd == 0x80) {
            cell.enabled = 0;
            break;
        } else if (cmd == 0x81) {
            break;
        } else if (cmd <= 0x8e) {
            if (at >= size_) {
                broken = true;
                break;
            }
            cell.orn      = 0;
            cell.env      = static_cast<int8_t>(cmd - 0x80);
            cell.period   = data_[at++];
            cell.env_last = true;
        } else if (cmd == kLowNote && low_note()) {
            cell.enabled = 1;
            cell.note    = -1;
            break;
        } else {
            period = (cmd - 0xa1u) & 0xffu;
        }
    }
    return at;
}

// Проход по паттерну при открытии: сэмплы, орнаменты и конец данных.
// Конец паттерна - канал A ждёт ячейку и видит 0xFF. sounds - в паттерне
// есть нота, сэмпл не 0 или команда огибающей. false - аргумент за концом
// данных.
bool Stc::scan(const uint8_t* entry, ScanUse& use) {
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = start[c] = le16(entry + 1 + 2 * c);
    }
    uint32_t line = 0;
    bool broken   = false;
    for (; line < kScanLines && !broken; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        for (uint32_t c = 0; c < 3; ++c) {
            counter[c] -= skip;
        }
        line     += skip;
        bool has  = true;
        for (uint32_t c = 0; c < 3 && has; ++c) {
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0xff))) has = false;
        }
        if (!has) break;
        for (uint32_t c = 0; c < 3; ++c) {
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            Cell cell;
            at[c]      = decode(at[c], cell, period[c], broken);
            counter[c] = period[c];
            if (cell.sample >= 0) use.samples |= 1u << cell.sample;
            if (cell.orn >= 0) use.orns |= 1u << cell.orn;
            if (cell.note != kNoNote || cell.sample > 0 || cell.env >= 0 || cell.env_off) use.sounds = true;
        }
    }
    // Конец задействованных данных: до байта, где остановился канал.
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        if (start[c] < size_ && stop > end_) end_ = stop;
    }
    return !broken;
}

bool Stc::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    variant_           = Variant::Stc;
    const uint32_t pat = le16(data + 5);
    const bool text    = compiled_text(data, pat) != 0;
    title_             = text ? data + pat - 27 : data + 7;
    title_len_         = text ? 27 : 18;
    return load(data, size < kMaxSize ? size : kMaxSize);
}

bool Stc::load(const uint8_t* data, uint32_t size) {
    data_    = data;
    size_    = size;
    end_     = kHeader;
    pos_off_ = le16(data + 1);
    // Позиции: паттерн 0..32 (0 - у части компиляций) и транспозиция.
    positions_       = data[pos_off_] + 1u;
    const uint32_t n = pos_off_ + 1u + 2u * positions_;
    if (n > size_) return false;
    extend_end(end_, n);
    uint64_t used = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        const uint32_t p = data[pos_off_ + 1 + 2 * i];
        if (p >= kPatterns) return false;
        used |= 1ull << p;
    }
    if (!table(le16(data + 5), kPattern, kPatterns, used, true, pattern_)) return false;
    ScanUse use{0, 1u << 0};
    bool any = false;
    for (const uint8_t* p : pattern_) {
        if (p == nullptr) continue;
        any = true;
        if (!scan(p, use)) return false;
    }
    if (!any || !use.sounds || use.samples == 0) return false;
    // Сэмплы: хоть один найденный обязан звучать (громкость или выключенный тон).
    if (!table(kHeader, kSample, 16, use.samples, false, samples_)) return false;
    bool loud = false;
    for (const uint8_t* s : samples_) {
        for (uint32_t i = 0; s != nullptr && i < kLines && !loud; ++i) {
            loud = (s[1 + 3 * i] & 0x0fu) != 0 || (s[2 + 3 * i] & 0x40u) != 0;
        }
    }
    if (!loud || !table(le16(data + 3), kOrnament, 16, use.orns, false, orns_) || end_ < kMinSize) return false;
    enter(0);
    return true;
}

void Stc::enter(uint32_t pos) {
    pos_  = pos;
    line_ = tick_        = 0;
    const uint8_t* entry = pattern_[data_[pos_off_ + 1 + 2 * pos]];
    for (uint32_t c = 0; c < 3; ++c) {
        at_[c]      = entry != nullptr ? le16(entry + 1 + 2 * c) : size_;
        counter_[c] = period_[c] = 0;
    }
    // Паттерна нет в таблице - одна пустая строка; короткий - не меньше 5.
    min_lines_ = entry != nullptr ? kMinRows : 1u;
    ended_     = entry == nullptr;
}

// Строка начинается, а канал A ждёт ячейку и видит 0xFF (или ячейка за
// концом данных): паттерн кончился.
bool Stc::pattern_end() const {
    for (uint32_t c = 0; c < 3; ++c) {
        if (counter_[c] == 0 && (at_[c] >= size_ || (c == 0 && data_[at_[c]] == 0xff))) return true;
    }
    return false;
}

// Первый кадр строки: ячейки каналов, чей пропуск кончился.
void Stc::row() {
    if (ended_ || (ended_ = pattern_end())) return;
    for (uint32_t i = 0; i < 3; ++i) {
        if (counter_[i] != 0) {
            --counter_[i];
            continue;
        }
        Cell cell;
        bool broken = false;
        at_[i]      = decode(at_[i], cell, period_[i], broken);
        counter_[i] = period_[i];
        new_cell(ch_[i], cell);
    }
}

void Stc::advance() {
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(0);
}

// Ячейка на первом кадре строки. Огибающая и её выключение - разные команды:
// действует та, что в ячейке позже.
void Stc::new_cell(Chan& c, const Cell& cell) {
    if (cell.sample >= 0) c.smp = samples_[cell.sample];
    if (cell.enabled >= 0) c.countdown = cell.enabled != 0 ? first_pass(c) : -1;
    if (cell.note != kNoNote) {
        c.note     = cell.note;
        c.position = 0;
    }
    if (cell.orn >= 0) c.orn = orns_[cell.orn];
    if (cell.env >= 0) {
        env_type_ = static_cast<uint32_t>(cell.env);
        env_tone_ = cell.period;
    }
    if (cell.env >= 0 && cell.env_last) {
        c.env = ThisLine;
    } else if (cell.env_off) {
        c.env = Off;
    }
}

// Кадров от ноты до петли, плюс один. Плеер ST3 (C171, C48F) доходит до конца
// петли, без петли - до строки 31; плеер STC - всегда до строки 30.
int32_t Stc::first_pass(const Chan& c) const {
    if (variant_ != Variant::St3 || c.smp == nullptr) return 32;
    const uint32_t loop = c.smp[kSampleLoop];
    return static_cast<int32_t>(loop == 0 ? 33u : loop + c.smp[kSampleLoopLen] + 1u);
}

// Курсор сэмпла на кадр вперёд.
void Stc::next(Chan& c) const {
    if (c.countdown < 0) return;
    --c.countdown;
    c.position = (c.position + 1u) & 0x1fu;
    if (c.countdown != 0) return;
    // Как плеер Z80 (C24C-C268): петли нет при Loop = 0 и Loop >= 0x81 (DEC A /
    // JP M), позиция идёт по кругу, счётчик - LoopSize + 1 без прижима к 32.
    const uint32_t loop = c.smp != nullptr ? c.smp[kSampleLoop] : 0u;
    if (static_cast<uint8_t>(loop - 1u) >= 0x80u) {
        c.countdown = -1;
        return;
    }
    c.position  = loop & 0x1fu;
    c.countdown = static_cast<int32_t>(c.smp[kSampleLoopLen] + 1u);
}

void Stc::frame(ChipRegs& out) {
    uint8_t* regs     = regs_.r;
    regs_.env         = false;
    regs[kAyRegMixer] = 0;
    if (tick_ == 0) row();
    // Плеер ST3 складывает шум каналов по ИЛИ, плеер STC берёт последний.
    const bool or_noise = variant_ == Variant::St3;
    if (or_noise) regs[kAyRegNoise] = 0;
    // Курсор сэмпла шагает на кадр вперёд; строка - предыдущая позиция.
    const int32_t transposition = static_cast<int8_t>(data_[pos_off_ + 2 + 2 * pos_]);
    for (uint32_t i = 0; i < 3; ++i) {
        Chan& c = ch_[i];
        next(c);
        if (c.countdown < 0) {
            regs[kAyRegVolumeA + i] = 0;
            continue;
        }
        const uint32_t l = (c.position - 1u) & 0x1fu;
        // Строка пустого сэмпла: тишина, тон и шум выключены.
        const uint8_t empty[3]    = {0, 0xc0, 0};
        const uint8_t* line       = c.smp != nullptr ? c.smp + 1 + 3 * l : empty;
        const int32_t orn         = c.orn != nullptr ? static_cast<int8_t>(c.orn[1 + l]) : 0;
        const int32_t tone_offset = ((line[0] & 0xf0) * 16 + line[2]) * ((line[1] & 0x20u) != 0 ? 1 : -1);
        const uint32_t tone       = static_cast<uint32_t>(note_period(kSoundTracker, c.note + orn + transposition) + tone_offset) & 0xfffu;
        regs[kAyRegVolumeA + i]   = static_cast<uint8_t>(line[0] & 0x0fu);
        regs[2 * i]               = static_cast<uint8_t>(tone & 0xffu);
        regs[2 * i + 1]           = static_cast<uint8_t>(tone >> 8);
        if ((line[1] & 0x40u) != 0) regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerToneOffA << i);
        const auto noise = static_cast<uint8_t>(line[1] & 0x1fu);
        if ((line[1] & 0x80u) != 0) {
            regs[kAyRegMixer] |= static_cast<uint8_t>(kAyMixerNoiseOffA << i);
        } else if (!or_noise) {
            regs[kAyRegNoise] = noise;
        }
        if (or_noise) regs[kAyRegNoise] |= noise;
        if (c.env != Off) regs[kAyRegVolumeA + i] |= kAyVolumeEnvelope;
    }
    // Плеер Z80 (C271) обнуляет R13 в буфере, пока звучащий канал держит
    // огибающую, а вывод (C41F) пишет R11-R13 только при ненулевом R13:
    // новая команда огибающей при этом теряется целиком.
    for (const Chan& c : ch_) {
        if (c.countdown >= 0 && c.env == Held) env_type_ = 0;
    }
    if (env_type_ != 0) {
        regs[kAyRegEnvShape] = static_cast<uint8_t>(env_type_);
        regs_.set_env_period(env_tone_);
        regs_.env = true;
    }
    // Огибающая пишется один кадр.
    for (Chan& c : ch_) {
        if (c.countdown >= 0 && c.env != Off) {
            c.env     = Held;
            env_type_ = 0;
        }
    }
    out = regs_;
    if (++tick_ < data_[0]) return;
    tick_ = 0;
    ++line_;
    // Конец паттерна - к строке, на которой канал A увидит 0xFF, но не
    // раньше min_lines_ строк.
    if (!ended_ && pattern_end()) ended_ = true;
    if (ended_ && line_ >= min_lines_) advance();
}

// Название; автора формат не хранит - author даёт пустую строку.
void Stc::text(bool author, char* out, uint32_t cap) const {
    static constexpr const char* kPrograms[] = {"SONG BY ST COMPIL", "SONG BY MB COMPIL", "SONG BY ST-COMPIL", "SONG BY S.T.COMP", "SONG ST BY COMPILE",
                                                "SOUND TRACKER",     "S.T.FULL EDITION",  "S.W.COMPILE V2.0",  "STU SONG COMPILER"};
    if (cap == 0) return;
    out[0] = '\0';
    if (author || title_ == nullptr) return;
    for (const char* p : kPrograms) {
        if (variant_ == Variant::Stc && std::strncmp(reinterpret_cast<const char*>(title_), p, std::strlen(p)) == 0) return;
    }
    ascii_field(title_, title_len_, out, cap);
}

// --- ST1 и ST3 через образ STC ---

// ST1: поля сэмплов, позиций, темпа и строк - в своих пределах.
bool Stc::sniff_st1(const uint8_t* data, uint32_t size) {
    if (size < kSt1MinSize) return false;
    // Поля заголовка - до проходов по сэмплам и позициям: дёшево и отсеивают
    // почти все смещения поиска.
    if (data[kSt1Length] > 0x7f || data[kSt1Tempo] < 2 || data[kSt1Tempo] > 15 || data[kSt1Rows] < 0x20 || data[kSt1Rows] > 0x40) return false;
    for (uint32_t s = 0; s < 15; ++s) {
        const uint8_t* p = data + s * kSt1Sample;
        for (uint32_t i = 0; i < 32; ++i) {
            if (p[i] > 15 || (p[32 + i] & 0x20u) != 0 || p[65 + 2 * i] > 0x1f) return false;
        }
        if (p[128] > 0x1f || p[129] > 0x1f) return false;
    }
    for (uint32_t i = 0; i < 256; ++i) {
        if (data[kSt1Positions + 2 * i] < 1 || data[kSt1Positions + 2 * i] > 32) return false;
    }
    return true;
}

// ST1: паттерн - 64 строки по 9 байт; ячейка переводится в поток STC, как у
// ZXTune: эффект и сэмпл без ноты не значат ничего, тот же сэмпл и та же
// огибающая подряд в канале не повторяются. Нота -1 (полутон без ноты при
// октаве 0) - код kLowNote.
bool Stc::open_st1(const uint8_t* data, uint32_t size, uint8_t* buf) {
    if (!sniff_st1(data, size)) return false;
    reset(); // прежняя попытка открыть оставляет таблицы
    const uint32_t files = 1u + (size - kSt1MinSize) / kSt1Pattern, rows = data[kSt1Rows], len = data[kSt1Length] + 1u;
    img_header(buf, data[kSt1Tempo]);
    for (uint32_t k = 1; k < 16; ++k) {
        const uint8_t* src = data + (k - 1) * kSt1Sample;
        uint8_t* rec       = buf + kHeader + k * kSample;
        rec[0]             = static_cast<uint8_t>(k);
        for (uint32_t i = 0; i < 32; ++i) {
            const uint32_t e = src[64 + 2 * i] | src[65 + 2 * i] << 8;
            img_line(rec + 1 + 3 * i, src[i], src[32 + i], (src[32 + i] & 0x80u) != 0, (src[32 + i] & 0x40u) != 0, e & 0xfffu, (e & 0x1000u) != 0);
        }
        rec[kSampleLoop]    = src[128];
        rec[kSampleLoopLen] = src[129];
    }
    for (uint32_t k = 0; k < 16; ++k) {
        buf[kImgOrns + k * kOrnament] = static_cast<uint8_t>(k);
        std::memcpy(buf + kImgOrns + k * kOrnament + 1, data + kSt1Orns + k * 32, 32);
    }
    buf[kImgPos]  = static_cast<uint8_t>(len - 1u);
    uint32_t used = 0;
    for (uint32_t i = 0; i < len; ++i) {
        buf[kImgPos + 1 + 2 * i]  = data[kSt1Positions + 2 * i];
        buf[kImgPos + 2 + 2 * i]  = data[kSt1Positions + 1 + 2 * i];
        used                     |= 1u << (data[kSt1Positions + 2 * i] - 1u);
    }
    // В файле - только существующие паттерны подряд: пропущенный номер места
    // не занимает (Ay_Emul ST12STC). Существует тот, что есть в таблице из 256
    // позиций, и за длиной песни. Число не сошлось - слот по номеру.
    uint32_t exist = 0, count = 0;
    for (uint32_t i = 0; i < 256; ++i) {
        const uint32_t p = data[kSt1Positions + 2 * i];
        if (p < 1 || p > 32 || (exist & (1u << (p - 1u))) != 0) continue;
        exist |= 1u << (p - 1u);
        ++count;
    }
    if (count != files) exist = ~0u;
    // Пустая ячейка: не пауза, нет ноты, нет сэмпла и эффекта.
    auto empty     = [](const uint8_t* ch) { return !st1_pause(ch) && !st1_has_note(ch) && ch[1] == 0; };
    uint32_t n     = kImgStreams;
    uint32_t entry = kImgPats;
    for (uint32_t p = 0, slot = 0; p < 32; slot += exist >> p & 1u, ++p) {
        if ((used & (1u << p)) == 0) continue;
        const uint8_t* pat = slot < files ? data + kSt1Patterns + slot * kSt1Pattern : nullptr; // за концом файла - пустой
        for (uint32_t r = rows; pat != nullptr && r < 64; ++r) {
            const uint8_t* line = pat + r * 9;
            if (!empty(line) || !empty(line + 3) || !empty(line + 6)) return false;
        }
        buf[entry] = static_cast<uint8_t>(p + 1u);
        for (uint32_t c = 0; c < 3; ++c) {
            util::put_le16(buf + entry + 1 + 2 * c, n);
            n += st1_stream(pat, c, rows, buf + n);
        }
        entry += kPattern;
    }
    variant_ = Variant::St1;
    title_   = nullptr;
    return load(buf, n);
}

bool Stc::sniff_st3(const uint8_t* data, uint32_t size) {
    if (size > 0x1800) size = 0x1800;
    // Начало файла: темп и старшие байты смещений таблиц.
    auto in = [data](uint32_t at, uint32_t lo, uint32_t hi) { return data[at] >= lo && data[at] <= hi; };
    if (size < 0x180 || !in(0, 3, 15) || !in(2, 1, 8) || !in(4, 1, 8) || !in(6, 1, 0x0a) || !in(8, 2, 0x16)) return false;
    const uint32_t po = le16(data + 1), so = le16(data + 3), oo = le16(data + 5), pa = le16(data + 7);
    if (so + 3u > size || oo + 3u > size || po + 3u > size) return false;
    // Области: заголовок, идентификатор, таблицы, первые сэмпл и орнамент, конец.
    enum { Header, Id, Positions, SamplesInfo, OrnsInfo, PatternsInfo, Samples, Orns, End, Count };
    const uint32_t a[Count] = {0, st3_id(data, size) ? 9u : kUndefined, po, so, oo, pa, le16(data + so + 1), le16(data + oo + 1), size};
    if (area_size(a, Header) < 9 || area_size(a, End) != kUndefined) return false;
    const uint32_t samples = data[so], orns = data[oo], len = data[po];
    if (samples < 1 || samples > 16 || !area_fits(a, SamplesInfo, 1 + 2 * samples) || !area_fits(a, Samples, samples * kSt1Sample)) return false;
    if (orns < 1 || orns > 16 || !area_fits(a, OrnsInfo, 1 + 2 * orns) || !area_fits(a, Orns, orns * 32)) return false;
    // Смещения по порядку не убывают, разности кратны записи.
    auto sequenced = [data](uint32_t table, uint32_t count, uint32_t step) {
        for (uint32_t i = 1; i < count; ++i) {
            const uint32_t l = le16(data + table + 2 * i - 1), r = le16(data + table + 2 * i + 1);
            if (l > r || (r - l) % step != 0) return false;
        }
        return true;
    };
    if (!sequenced(so, samples, 130) || !sequenced(oo, orns, 32)) return false;
    if (len < 1 || !area_fits(a, Positions, 1 + 2 * len)) return false;
    for (uint32_t i = 0; i < len; ++i) {
        if (data[po + 2 + 2 * i] % 6 != 0) return false;
    }
    return true;
}

// ST3: потоки каналов те же, что у STC, - файл копируется в конец образа,
// смещения потоков сдвигаются на его начало. Сэмпл - 130 байт: петля, строка
// за её концом, 32 строки - добавка (по маске 0xFFF, как период в регистре),
// громкость (бит 7 - без шума, бит 4 - без тона), шум.
bool Stc::open_st3(const uint8_t* data, uint32_t size, uint8_t* buf) {
    if (!sniff_st3(data, size)) return false;
    reset(); // прежняя попытка открыть оставляет таблицы
    if (size > 0x1800) size = 0x1800;
    const uint32_t po = le16(data + 1), so = le16(data + 3), oo = le16(data + 5), pa = le16(data + 7), len = data[po];
    img_header(buf, data[0]);
    for (uint32_t k = 0; k < data[so]; ++k) {
        const uint32_t at = le16(data + so + 1 + 2 * k);
        if (at + 130u > size) continue;
        uint8_t* rec = buf + kHeader + k * kSample;
        rec[0]       = static_cast<uint8_t>(k);
        for (uint32_t i = 0; i < 32; ++i) {
            const uint8_t* l = data + at + 2 + 4 * i;
            img_line(rec + 1 + 3 * i, l[2], l[3], (l[2] & 0x80u) != 0, (l[2] & 0x10u) != 0, (l[0] | l[1] << 8) & 0xfffu, true);
        }
        rec[kSampleLoop]    = data[at];
        rec[kSampleLoopLen] = data[at + 1] > data[at] ? static_cast<uint8_t>(data[at + 1] - data[at]) : uint8_t{0};
    }
    for (uint32_t k = 0; k < data[oo]; ++k) {
        const uint32_t at = le16(data + oo + 1 + 2 * k);
        if (at + 32u > size) continue;
        buf[kImgOrns + k * kOrnament] = static_cast<uint8_t>(k);
        std::memcpy(buf + kImgOrns + k * kOrnament + 1, data + at, 32);
    }
    // Паттерны - номерами 1..32 в порядке появления в позициях.
    constexpr uint32_t kBase = kImgStreams;
    uint8_t number[43]       = {};
    uint32_t count = 0, entry = kImgPats;
    buf[kImgPos] = static_cast<uint8_t>(len - 1u);
    for (uint32_t i = 0; i < len; ++i) {
        const uint32_t p = data[po + 2 + 2 * i] / 6u;
        if (number[p] == 0) {
            if (count == 32 || pa + 6u * p + 6u > size) return false;
            number[p]  = static_cast<uint8_t>(++count);
            buf[entry] = number[p];
            for (uint32_t c = 0; c < 3; ++c) {
                const uint32_t at = le16(data + pa + 6 * p + 2 * c);
                util::put_le16(buf + entry + 1 + 2 * c, kBase + (at < size ? at : size));
            }
            entry += kPattern;
        }
        buf[kImgPos + 1 + 2 * i] = number[p];
        buf[kImgPos + 2 + 2 * i] = data[po + 1 + 2 * i];
    }
    std::memcpy(buf + kBase, data, size);
    const bool id = st3_id(data, size);
    variant_      = Variant::St3;
    title_        = id ? data + 9 + 28 : nullptr;
    title_len_    = 27;
    if (!load(buf, kBase + size)) return false;
    // Размер модуля по учёту ZXTune не меньше 0x180: служебные области,
    // нужные сэмплы и орнаменты, записи паттернов, потоки.
    uint32_t end  = id ? 9u + 55u : 9u;
    auto at_least = [&end](uint32_t v) { extend_end(end, v); };
    at_least(po + 1u + 2u * len);
    at_least(so + 3u);
    at_least(oo + 3u);
    for (uint32_t k = 0; k < 16; ++k) {
        if (samples_[k] != nullptr) at_least(le16(data + so + 1 + 2 * k) + 130u);
        if (orns_[k] != nullptr) at_least(le16(data + oo + 1 + 2 * k) + 32u);
    }
    for (uint32_t p = 0; p < 43; ++p) {
        if (number[p] != 0) at_least(pa + 6u * p + 6u);
    }
    if (end_ > kBase) at_least(end_ - kBase);
    return end >= 0x180;
}

} // namespace soundsinth::chiptune
