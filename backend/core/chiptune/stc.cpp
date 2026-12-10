// SPDX-License-Identifier: MIT
#include "core/chiptune/stc.h"

#include <cstring>
#include <new>

namespace soundsinth::chiptune {

namespace {

constexpr uint32_t kHeader    = 27; // сэмплы - сразу за заголовком
constexpr uint32_t kSample    = 99;
constexpr uint32_t kOrnament  = 33;
constexpr uint32_t kPattern   = 7;
constexpr uint32_t kLines     = 32; // строк сэмпла и орнамента
constexpr uint32_t kMinSize   = 128;
constexpr uint32_t kMinRows   = 5;
constexpr uint32_t kUndefined = ~0u;
constexpr uint8_t kLowNote    = 0x8F; // образ ST1: нота -1; у STC это период 0xEE

uint16_t le16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}

} // namespace

bool Stc::sniff(const uint8_t* d, uint32_t size) {
    if (size > kMaxSize) size = kMaxSize;
    if (size < kMinSize || d[0] == 0 || d[0] > 0x20 || d[2] > 7 || d[4] > 7 || d[6] > 8 || d[27] > 15) return false;
    // Области: заголовок, сэмплы, позиции, орнаменты, паттерны, конец. Размер
    // области - до ближайшего начала другой не раньше её.
    const uint32_t pos = le16(d + 1), orn = le16(d + 3), pat = le16(d + 5);
    const uint32_t addr[6] = {0, kHeader, pos, orn, pat, size};
    auto area              = [&addr](uint32_t id) {
        uint32_t best = kUndefined;
        for (uint32_t j = 0; j < 6; ++j) {
            if (j != id && addr[j] >= addr[id] && addr[j] - addr[id] < best) best = addr[j] - addr[id];
        }
        return best;
    };
    // Первый орнамент бывает перекрыт сэмплами или позициями.
    auto overlap = [orn](uint32_t start, uint32_t need) { return start < orn && start + need > orn && start + need < orn + kOrnament; };
    if (area(0) != kHeader || area(5) != kUndefined) return false;
    const uint32_t samples = area(1), orns = area(3), poss = area(2);
    if (!((samples != 0 && samples % kSample == 0) || overlap(kHeader, kSample))) return false;
    if (orns == 0 || orns == kUndefined || orns % kOrnament != 0 || pos + 3u > size) return false;
    const uint32_t need = 3u + 2u * d[pos];
    if (!((poss != 0 && poss == need) || overlap(pos, need))) return false;
    return size >= orn + kOrnament && size >= pat + kPattern;
}

// Записи таблицы с номером в первом байте: первая с каждым нужным номером
// (used - маска). У паттернов номер 1..32, иной - конец таблицы. false -
// таблица вышла за конец данных раньше, чем нашлось всё нужное.
bool Stc::table(uint32_t base, uint32_t bytes, uint32_t count, uint32_t used, bool patterns, const uint8_t** out) {
    uint32_t done = 0;
    for (uint32_t i = 0; i < count && done != used; ++i) {
        const uint32_t at = base + i * bytes;
        if (at + bytes > size_) return false;
        end_       = at + bytes > end_ ? at + bytes : end_;
        uint32_t n = data_[at];
        if (patterns) {
            if (n < 1 || n > 32) break;
            --n;
        }
        if (n >= 32 || (used & ~done & (1u << n)) == 0) continue;
        done   |= 1u << n;
        out[n]  = data_ + at;
    }
    return !strict_ || done == used;
}

// Ячейка с байта at; возвращает начало следующей. broken - аргумент огибающей
// за концом данных.
uint32_t Stc::decode(uint32_t at, Cell& cell, uint32_t& period, bool& broken) const {
    while (at < size_) {
        const uint32_t cmd = data_[at++];
        if (cmd <= 0x5F) {
            cell.enabled = 1;
            cell.note    = static_cast<int32_t>(cmd);
            break;
        }
        if (cmd <= 0x6F) {
            cell.sample = static_cast<int8_t>(cmd - 0x60);
        } else if (cmd <= 0x7F || cmd == 0x82) {
            cell.orn      = static_cast<int8_t>(cmd <= 0x7F ? cmd - 0x70 : 0u);
            cell.env_off  = true;
            cell.env_last = false;
        } else if (cmd == 0x80) {
            cell.enabled = 0;
            break;
        } else if (cmd == 0x81) {
            break;
        } else if (cmd <= 0x8E) {
            if (at >= size_) {
                broken = true;
                break;
            }
            cell.orn      = 0;
            cell.env      = static_cast<int8_t>(cmd - 0x80);
            cell.period   = data_[at++];
            cell.env_last = true;
        } else if (cmd == kLowNote && low_note_) {
            cell.enabled = 1;
            cell.note    = -1;
            break;
        } else {
            period = (cmd - 0xA1u) & 0xFFu;
        }
    }
    return at;
}

// Проход по паттерну: где начинается ячейка каждой строки. Конец - канал A
// ждёт ячейку и видит 0xFF, длина не меньше 5. sounds - в паттерне есть
// нота, сэмпл не 0 или команда огибающей. false - аргумент за концом данных.
bool Stc::scan(const uint8_t* entry, Rows& rows, uint32_t* used_samples, uint32_t* used_orns, bool* sounds) {
    uint32_t at[3], start[3], period[3] = {}, counter[3] = {};
    for (uint32_t c = 0; c < 3; ++c) {
        at[c] = start[c] = le16(entry + 1 + 2 * c);
    }
    rows.count    = 0;
    uint32_t line = 0, last = 0;
    bool ended = false, broken = false;
    for (; line < kMaxRows && !broken; ++line) {
        uint32_t skip = counter[0] < counter[1] ? counter[0] : counter[1];
        skip          = counter[2] < skip ? counter[2] : skip;
        for (uint32_t c = 0; c < 3; ++c) {
            counter[c] -= skip;
        }
        line     += skip;
        bool has  = true;
        for (uint32_t c = 0; c < 3 && has; ++c) {
            if (counter[c] == 0 && (at[c] >= size_ || (c == 0 && data_[at[c]] == 0xFF))) has = false;
        }
        if (!has) {
            ended = true;
            break;
        }
        last             = line;
        const uint32_t r = rows.count++;
        rows.line[r]     = static_cast<uint16_t>(line);
        for (uint32_t c = 0; c < 3; ++c) {
            rows.cell[r][c] = 0;
            if (counter[c] != 0) {
                --counter[c];
                continue;
            }
            rows.cell[r][c] = static_cast<uint16_t>(at[c]);
            Cell cell;
            at[c]      = decode(at[c], cell, period[c], broken);
            counter[c] = period[c];
            if (used_samples == nullptr) continue;
            if (cell.sample >= 0) *used_samples |= 1u << cell.sample;
            if (cell.orn >= 0) *used_orns |= 1u << cell.orn;
            if (cell.note != kNoNote || cell.sample > 0 || cell.env >= 0 || cell.env_off) *sounds = true;
        }
    }
    rows.size = ended ? (line > kMinRows ? line : kMinRows) : last + 1u;
    // Конец задействованных данных: до байта, где остановился канал.
    for (uint32_t c = 0; c < 3; ++c) {
        const uint32_t stop = at[c] + 1u < size_ ? at[c] + 1u : size_;
        if (start[c] < size_ && stop > end_) end_ = stop;
    }
    return !broken;
}

bool Stc::open(const uint8_t* data, uint32_t size) {
    if (!sniff(data, size)) return false;
    variant_   = Variant::Stc;
    title_     = data + 7;
    title_len_ = 18;
    return load(data, size < kMaxSize ? size : kMaxSize);
}

bool Stc::load(const uint8_t* data, uint32_t size) {
    data_    = data;
    size_    = size;
    end_     = kHeader;
    pos_off_ = le16(data + 1);
    // Позиции: паттерн 1..32 и транспозиция.
    positions_       = data[pos_off_] + 1u;
    const uint32_t n = pos_off_ + 1u + 2u * positions_;
    if (n > size_) return false;
    end_          = n > end_ ? n : end_;
    uint32_t used = 0;
    for (uint32_t i = 0; i < positions_; ++i) {
        const uint32_t p = data[pos_off_ + 1 + 2 * i];
        if (p < 1 || p > 32) return false;
        used |= 1u << (p - 1);
    }
    if (!table(le16(data + 5), kPattern, 32, used, true, pattern_)) return false;
    uint32_t used_samples = 0, used_orns = 1u << 0;
    bool any = false, sounds = false;
    for (uint32_t p = 0; p < 32; ++p) {
        if (pattern_[p] == nullptr) continue;
        any = true;
        if (!scan(pattern_[p], rows_, &used_samples, &used_orns, &sounds)) return false;
    }
    if (!any || !sounds || used_samples == 0) return false;
    // Сэмплы: хоть один найденный обязан звучать (громкость или выключенный тон).
    if (!table(kHeader, kSample, 16, used_samples, false, samples_)) return false;
    bool loud = false;
    for (const uint8_t* s : samples_) {
        for (uint32_t i = 0; s != nullptr && i < kLines && !loud; ++i) {
            loud = (s[1 + 3 * i] & 15u) != 0 || (s[2 + 3 * i] & 64u) != 0;
        }
    }
    if (!loud || !table(le16(data + 3), kOrnament, 16, used_orns, false, orns_) || end_ < kMinSize) return false;
    enter(0);
    return true;
}

void Stc::enter(uint32_t pos) {
    pos_  = pos;
    line_ = row_ = quirk_ = 0;
    const uint8_t* entry  = pattern_[data_[pos_off_ + 1 + 2 * pos] - 1u];
    if (entry != nullptr) {
        scan(entry, rows_, nullptr, nullptr, nullptr);
    } else {
        rows_.size = rows_.count = 0; // паттерна нет в таблице - одна пустая строка
    }
}

// Ячейка на первом кадре строки. Огибающая и её выключение - разные команды:
// действует та, что в ячейке позже.
void Stc::new_cell(Chan& c, const Cell& cell) {
    if (cell.enabled >= 0) c.countdown = cell.enabled != 0 ? 32 : -1;
    if (cell.note != kNoNote) {
        c.note     = cell.note;
        c.position = 0;
    }
    if (cell.sample >= 0) c.smp = samples_[cell.sample];
    if (cell.orn >= 0) c.orn = orns_[cell.orn];
    if (cell.env >= 0) {
        env_type_ = static_cast<uint32_t>(cell.env);
        env_tone_ = cell.period;
    }
    if (cell.env >= 0 && cell.env_last) {
        c.env = 1;
    } else if (cell.env_off) {
        c.env = 0;
    }
}

// Курсор сэмпла на кадр вперёд.
void Stc::next(const Chan& c, int32_t& countdown, uint32_t& position) const {
    if (countdown < 0) return;
    --countdown;
    position = (position + 1u) & 31u;
    if (countdown != 0) return;
    const uint32_t loop = c.smp != nullptr ? (c.smp[97] < kLines ? c.smp[97] : kLines) : 0u;
    if (loop == 0) {
        countdown = -1;
        return;
    }
    const uint32_t sum   = c.smp[97] + c.smp[98];
    const uint32_t limit = sum < kLines ? sum : kLines;
    position             = loop & 31u;
    countdown            = static_cast<int32_t>(limit - loop + 1u);
}

void Stc::frame(ChipRegs& out) {
    uint8_t* regs = regs_.r;
    regs_.env     = false;
    regs[7]       = 0;
    if (quirk_ == 0 && row_ < rows_.count && rows_.line[row_] == line_) {
        for (uint32_t i = 0; i < 3; ++i) {
            const uint32_t at = rows_.cell[row_][i];
            if (at == 0) continue;
            Cell cell;
            uint32_t period = 0;
            bool broken     = false;
            decode(at, cell, period, broken);
            new_cell(ch_[i], cell);
        }
        ++row_;
    }
    // Кадр канала - по курсору на кадр вперёд.
    const int32_t transposition = static_cast<int8_t>(data_[pos_off_ + 2 + 2 * pos_]);
    for (uint32_t i = 0; i < 3; ++i) {
        const Chan& c     = ch_[i];
        int32_t countdown = c.countdown;
        uint32_t position = c.position;
        next(c, countdown, position);
        if (countdown < 0) {
            regs[8 + i] = 0;
            continue;
        }
        const uint32_t l = (position - 1u) & 31u;
        // Строка пустого сэмпла: тишина, тон и шум выключены.
        const uint8_t empty[3] = {0, 0xC0, 0};
        const uint8_t* line    = c.smp != nullptr ? c.smp + 1 + 3 * l : empty;
        const int32_t orn      = c.orn != nullptr ? static_cast<int8_t>(c.orn[1 + l]) : 0;
        const int32_t effect   = ((line[0] & 0xF0) * 16 + line[2]) * ((line[1] & 32u) != 0 ? 1 : -1);
        const uint32_t tone    = static_cast<uint32_t>(note_period(kSoundTracker, c.note + orn + transposition) + effect) & 0xFFFu;
        regs[8 + i]            = static_cast<uint8_t>(line[0] & 15u);
        regs[2 * i]            = static_cast<uint8_t>(tone & 0xFFu);
        regs[2 * i + 1]        = static_cast<uint8_t>(tone >> 8);
        if ((line[1] & 64u) != 0) regs[7] |= static_cast<uint8_t>(1u << i);
        if ((line[1] & 128u) == 0) {
            regs[6] = static_cast<uint8_t>(line[1] & 31u);
        } else {
            regs[7] |= static_cast<uint8_t>(8u << i);
        }
        if (c.env != 0) regs[8 + i] |= 0x10u;
    }
    if (env_type_ != 0) {
        regs[13]  = static_cast<uint8_t>(env_type_);
        regs[11]  = static_cast<uint8_t>(env_tone_ & 0xFFu);
        regs[12]  = static_cast<uint8_t>(env_tone_ >> 8);
        regs_.env = true;
    }
    // Шаг каналов: огибающая пишется один кадр.
    for (Chan& c : ch_) {
        next(c, c.countdown, c.position);
        if (c.countdown >= 0 && c.env != 0) {
            c.env     = 2;
            env_type_ = 0;
        }
    }
    out = regs_;
    if (++quirk_ < data_[0]) return;
    quirk_ = 0;
    if (++line_ < (rows_.size != 0 ? rows_.size : 1u)) return;
    if (pos_ + 1u < positions_) {
        enter(pos_ + 1u);
        return;
    }
    ++loops_;
    enter(0);
}

void Stc::title(char* out, uint32_t cap) const {
    static constexpr const char* kPrograms[] = {"SONG BY ST COMPIL", "SONG BY MB COMPIL", "SONG BY ST-COMPIL", "SONG BY S.T.COMP", "SONG ST BY COMPILE",
                                                "SOUND TRACKER",     "S.T.FULL EDITION",  "S.W.COMPILE V2.0",  "STU SONG COMPILER"};
    out[0]                                   = '\0';
    if (title_ == nullptr || cap == 0) return;
    for (const char* p : kPrograms) {
        if (variant_ == Variant::Stc && std::strncmp(reinterpret_cast<const char*>(title_), p, std::strlen(p)) == 0) return;
    }
    ascii_field(title_, title_len_, out, cap);
}

// -- ST1 и ST3 через образ STC --
//
// Образ: заголовок STC, 16 сэмплов по 99 байт с номерами 0..15, 16 орнаментов
// по 33 байта, позиции, таблица паттернов до 32 записей и байт 0 за ней,
// дальше потоки каналов. Сэмпл или орнамент, которого в модуле нет, получает
// номер 0xFE и в таблице не находится (при strict_ - отказ открыть модуль).

namespace {

constexpr uint32_t kImgOrns    = kHeader + 16 * kSample;    // 1611
constexpr uint32_t kImgPos     = kImgOrns + 16 * kOrnament; // 2139
constexpr uint32_t kImgPats    = kImgPos + 1 + 2 * 256;     // 2652
constexpr uint32_t kImgStreams = kImgPats + 32 * kPattern + 1;
constexpr uint8_t kMissing     = 0xFE;
constexpr char kKsa[]          = "KSA SOFTWARE COMPILATION OF ";
static_assert(kImgStreams == 2877, "image layout");

void put16(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

void img_header(uint8_t* b, uint8_t tempo) {
    std::memset(b, 0, kImgStreams);
    b[0] = tempo;
    put16(b + 1, kImgPos);
    put16(b + 3, kImgOrns);
    put16(b + 5, kImgPats);
    for (uint32_t k = 0; k < 16; ++k) {
        b[kHeader + k * kSample]    = kMissing;
        b[kImgOrns + k * kOrnament] = kMissing;
    }
}

// Строка сэмпла STC: громкость, шум, маски шума и тона, добавка к периоду
// модулем mag и знаком (plus - прибавить).
void img_line(uint8_t* p, uint32_t level, uint32_t noise, bool noise_off, bool tone_off, uint32_t mag, bool plus) {
    p[0] = static_cast<uint8_t>(((mag >> 8) & 15u) << 4 | (level & 15u));
    p[1] = static_cast<uint8_t>((noise_off ? 0x80u : 0u) | (tone_off ? 0x40u : 0u) | (plus ? 0x20u : 0u) | (noise & 31u));
    p[2] = static_cast<uint8_t>(mag);
}

bool st3_id(const uint8_t* d, uint32_t size) {
    return 9u + 55u <= size && std::memcmp(d + 9, kKsa, sizeof(kKsa) - 1) == 0;
}

} // namespace

// Файл ST1: 15 сэмплов по 130 байт, с 1950 позиции (пары байт), 2462 -
// длина, с 2463 16 орнаментов по 32, 3007 - темп, 3008 - строк, с 3009
// паттерны по 576.
bool Stc::sniff_st1(const uint8_t* d, uint32_t size) {
    if (size < 3585) return false;
    for (uint32_t s = 0; s < 15; ++s) {
        const uint8_t* p = d + s * 130;
        for (uint32_t i = 0; i < 32; ++i) {
            if (p[i] > 15 || (p[32 + i] & 0x20) != 0 || p[65 + 2 * i] > 0x1F) return false;
        }
        if (p[128] > 0x1F || p[129] > 0x1F) return false;
    }
    for (uint32_t i = 0; i < 256; ++i) {
        if (d[1950 + 2 * i] < 1 || d[1950 + 2 * i] > 32) return false;
    }
    return d[2462] <= 0x7F && d[3007] >= 2 && d[3007] <= 15 && d[3008] >= 0x20 && d[3008] <= 0x40;
}

// ST1: паттерн - 64 строки по 9 байт; ячейка переводится в поток STC, как у
// ZXTune: эффект и сэмпл без ноты не значат ничего, тот же сэмпл и та же
// огибающая подряд в канале не повторяются. Нота -1 (полутон без ноты при
// октаве 0) - код kLowNote.
bool Stc::open_st1(const uint8_t* d, uint32_t size, uint8_t* b) {
    if (!sniff_st1(d, size)) return false;
    new (this) Stc(); // прежняя попытка открыть оставляет таблицы
    static constexpr uint8_t kHalftones[16] = {0xFF, 0xFF, 9, 10, 11, 0xFF, 0, 1, 2, 3, 4, 0xFF, 5, 6, 7, 8};
    const uint32_t files = 1u + (size - 3585u) / 576u, rows = d[3008], len = d[2462] + 1u;
    img_header(b, d[3007]);
    for (uint32_t k = 1; k < 16; ++k) {
        const uint8_t* src = d + (k - 1) * 130;
        uint8_t* rec       = b + kHeader + k * kSample;
        rec[0]             = static_cast<uint8_t>(k);
        for (uint32_t i = 0; i < 32; ++i) {
            const uint32_t e = src[64 + 2 * i] | src[65 + 2 * i] << 8;
            img_line(rec + 1 + 3 * i, src[i], src[32 + i], (src[32 + i] & 0x80) != 0, (src[32 + i] & 0x40) != 0, e & 0xFFFu, (e & 0x1000u) != 0);
        }
        rec[97] = src[128];
        rec[98] = src[129];
    }
    for (uint32_t k = 0; k < 16; ++k) {
        b[kImgOrns + k * kOrnament] = static_cast<uint8_t>(k);
        std::memcpy(b + kImgOrns + k * kOrnament + 1, d + 2463 + k * 32, 32);
    }
    b[kImgPos]    = static_cast<uint8_t>(len - 1u);
    uint32_t used = 0;
    for (uint32_t i = 0; i < len; ++i) {
        b[kImgPos + 1 + 2 * i]  = d[1950 + 2 * i];
        b[kImgPos + 2 + 2 * i]  = d[1951 + 2 * i];
        used                   |= 1u << (d[1950 + 2 * i] - 1u);
    }
    // Пустая ячейка: не пауза, нет ноты, нет сэмпла и эффекта.
    auto empty     = [](const uint8_t* ch) { return (ch[0] & 0x80) == 0 && (ch[0] & 0x78) == 0 && ch[1] == 0; };
    uint32_t n     = kImgStreams;
    uint32_t entry = kImgPats;
    for (uint32_t p = 0; p < 32; ++p) {
        if ((used & (1u << p)) == 0) continue;
        const uint8_t* pat = p < files ? d + 3009 + p * 576 : nullptr; // за концом файла - пустой
        for (uint32_t r = rows; pat != nullptr && r < 64; ++r) {
            const uint8_t* line = pat + r * 9;
            if (!empty(line) || !empty(line + 3) || !empty(line + 6)) return false;
        }
        b[entry] = static_cast<uint8_t>(p + 1u);
        for (uint32_t c = 0; c < 3; ++c) {
            put16(b + entry + 1 + 2 * c, n);
            uint32_t smp = 0, env_type = 0, env_tone = 0;
            for (uint32_t r = 0; r < rows; ++r) {
                const uint8_t* ch = pat != nullptr ? pat + r * 9 + 3 * c : nullptr;
                if (ch == nullptr || ((ch[0] & 0x80) == 0 && (ch[0] & 0x78) == 0)) {
                    b[n++] = 0x81;
                    continue;
                }
                if ((ch[0] & 0x80) != 0) {
                    b[n++] = 0x80;
                    continue;
                }
                const uint32_t sample = ch[1] >> 4u, effect = ch[1] & 15u;
                if (sample != 0 && sample != smp) b[n++] = static_cast<uint8_t>(0x60u + sample);
                smp = sample;
                if (effect == 15) {
                    b[n++]   = static_cast<uint8_t>(0x70u + (ch[2] & 15u));
                    env_type = 0;
                } else if (effect == 8 || effect == 10 || effect == 12 || effect == 13 || effect == 14) {
                    if (effect != env_type || ch[2] != env_tone) {
                        env_type = effect;
                        env_tone = ch[2];
                        b[n++]   = static_cast<uint8_t>(0x80u + effect);
                        b[n++]   = ch[2];
                    }
                } else if (effect == 1) {
                    b[n++]   = 0x82;
                    env_type = 0;
                }
                const uint32_t note = (kHalftones[(ch[0] & 0x78) >> 3] + 12u * (ch[0] & 7u)) & 0xFFu; // 0xFF - нота -1
                b[n++]              = note == 0xFF ? kLowNote : static_cast<uint8_t>(note);
            }
            b[n++] = 0xFF;
        }
        entry += kPattern;
    }
    variant_  = Variant::St1;
    low_note_ = true;
    strict_   = true;
    title_    = nullptr;
    return load(b, n);
}

bool Stc::sniff_st3(const uint8_t* d, uint32_t size) {
    if (size > 0x1800) size = 0x1800;
    // Начало файла: темп и старшие байты смещений таблиц.
    auto in = [d](uint32_t at, uint32_t lo, uint32_t hi) { return d[at] >= lo && d[at] <= hi; };
    if (size < 0x180 || !in(0, 3, 15) || !in(2, 1, 8) || !in(4, 1, 8) || !in(6, 1, 0x0A) || !in(8, 2, 0x16)) return false;
    const uint32_t po = le16(d + 1), so = le16(d + 3), oo = le16(d + 5), pa = le16(d + 7);
    if (so + 3u > size || oo + 3u > size || po + 3u > size) return false;
    // Области: заголовок, идентификатор, таблицы, первые
    // сэмпл и орнамент, конец. Размер - до ближайшего адреса другой области
    // не раньше её; у последней размера нет.
    enum { Header, Id, Positions, SamplesInfo, OrnsInfo, PatternsInfo, Samples, Orns, End, Count };
    const uint32_t a[Count] = {0, st3_id(d, size) ? 9u : kUndefined, po, so, oo, pa, le16(d + so + 1), le16(d + oo + 1), size};
    auto area               = [&a](uint32_t k) {
        uint32_t best = kUndefined;
        for (uint32_t j = 0; j < Count; ++j) {
            if (j != k && a[j] != kUndefined && a[j] >= a[k] && a[j] - a[k] < best) best = a[j] - a[k];
        }
        return best;
    };
    // Размер области не меньше need; kUndefined (последняя) - отказ.
    auto fits = [&area](uint32_t k, uint32_t need) { return area(k) != kUndefined && area(k) >= need; };
    if (area(Header) < 9 || area(End) != kUndefined) return false;
    const uint32_t samples = d[so], orns = d[oo], len = d[po];
    if (samples < 1 || samples > 16 || !fits(SamplesInfo, 1 + 2 * samples) || !fits(Samples, samples * 130)) return false;
    if (orns < 1 || orns > 16 || !fits(OrnsInfo, 1 + 2 * orns) || !fits(Orns, orns * 32)) return false;
    // Смещения по порядку не убывают, разности кратны записи.
    auto sequenced = [d](uint32_t table, uint32_t count, uint32_t step) {
        for (uint32_t i = 1; i < count; ++i) {
            const uint32_t l = le16(d + table + 2 * i - 1), r = le16(d + table + 2 * i + 1);
            if (l > r || (r - l) % step != 0) return false;
        }
        return true;
    };
    if (!sequenced(so, samples, 130) || !sequenced(oo, orns, 32)) return false;
    if (len < 1 || !fits(Positions, 1 + 2 * len)) return false;
    for (uint32_t i = 0; i < len; ++i) {
        if (d[po + 2 + 2 * i] % 6 != 0) return false;
    }
    return true;
}

// ST3: потоки каналов те же, что у STC, - файл копируется в конец образа,
// смещения потоков сдвигаются на его начало. Сэмпл - 130 байт: петля, её
// длина, 32 строки - добавка (по маске 0xFFF, как период в регистре),
// громкость (бит 7 - без шума, бит 4 - без тона), шум.
bool Stc::open_st3(const uint8_t* d, uint32_t size, uint8_t* b) {
    if (!sniff_st3(d, size)) return false;
    new (this) Stc(); // прежняя попытка открыть оставляет таблицы
    if (size > 0x1800) size = 0x1800;
    const uint32_t po = le16(d + 1), so = le16(d + 3), oo = le16(d + 5), pa = le16(d + 7), len = d[po];
    img_header(b, d[0]);
    for (uint32_t k = 0; k < d[so]; ++k) {
        const uint32_t at = le16(d + so + 1 + 2 * k);
        if (at + 130u > size) continue;
        uint8_t* rec = b + kHeader + k * kSample;
        rec[0]       = static_cast<uint8_t>(k);
        for (uint32_t i = 0; i < 32; ++i) {
            const uint8_t* l = d + at + 2 + 4 * i;
            img_line(rec + 1 + 3 * i, l[2], l[3], (l[2] & 0x80) != 0, (l[2] & 0x10) != 0, (l[0] | l[1] << 8) & 0xFFFu, true);
        }
        rec[97] = d[at];
        rec[98] = d[at + 1];
    }
    for (uint32_t k = 0; k < d[oo]; ++k) {
        const uint32_t at = le16(d + oo + 1 + 2 * k);
        if (at + 32u > size) continue;
        b[kImgOrns + k * kOrnament] = static_cast<uint8_t>(k);
        std::memcpy(b + kImgOrns + k * kOrnament + 1, d + at, 32);
    }
    // Паттерны - номерами 1..32 в порядке появления в позициях.
    constexpr uint32_t kBase = kImgStreams;
    uint8_t number[43]       = {};
    uint32_t count = 0, entry = kImgPats;
    b[kImgPos] = static_cast<uint8_t>(len - 1u);
    for (uint32_t i = 0; i < len; ++i) {
        const uint32_t p = d[po + 2 + 2 * i] / 6u;
        if (number[p] == 0) {
            if (count == 32 || pa + 6u * p + 6u > size) return false;
            number[p] = static_cast<uint8_t>(++count);
            b[entry]  = number[p];
            for (uint32_t c = 0; c < 3; ++c) {
                const uint32_t at = le16(d + pa + 6 * p + 2 * c);
                put16(b + entry + 1 + 2 * c, kBase + (at < size ? at : size));
            }
            entry += kPattern;
        }
        b[kImgPos + 1 + 2 * i] = number[p];
        b[kImgPos + 2 + 2 * i] = d[po + 1 + 2 * i];
    }
    std::memcpy(b + kBase, d, size);
    const bool id = st3_id(d, size);
    variant_      = Variant::St3;
    low_note_     = false;
    strict_       = true;
    title_        = id ? d + 9 + 28 : nullptr;
    title_len_    = 27;
    if (!load(b, kBase + size)) return false;
    // Размер модуля по учёту ZXTune не меньше 0x180: служебные области,
    // нужные сэмплы и орнаменты, записи паттернов, потоки.
    uint32_t end  = id ? 9u + 55u : 9u;
    auto at_least = [&end](uint32_t v) { end = v > end ? v : end; };
    at_least(po + 1u + 2u * len);
    at_least(so + 3u);
    at_least(oo + 3u);
    for (uint32_t k = 0; k < 16; ++k) {
        if (samples_[k] != nullptr) at_least(le16(d + so + 1 + 2 * k) + 130u);
        if (orns_[k] != nullptr) at_least(le16(d + oo + 1 + 2 * k) + 32u);
    }
    for (uint32_t p = 0; p < 43; ++p) {
        if (number[p] != 0) at_least(pa + 6u * p + 6u);
    }
    if (end_ > kBase) at_least(end_ - kBase);
    return end >= 0x180;
}

} // namespace soundsinth::chiptune
