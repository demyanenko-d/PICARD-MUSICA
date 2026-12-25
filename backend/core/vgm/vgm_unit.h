// SPDX-License-Identifier: MIT
#pragma once

// Обвязка чипов плеера VGM, общая часть: Unit, буферы батча, усреднитель
// на частоте чипа, тени регистров, память ADPCM.

#include <cstddef>
#include <cstdint>

#include "ymfm_adpcm.h"
#include "ymfm_opl.h"
#include "ymfm_opm.h"
#include "ymfm_opn.h"

#include "platform/compiler.h"

#include "util/saturate.h"
#include "util/le_bytes.h"
#include "core/chips/ay_chip.h"
#include "core/chips/saa_chip.h"
#include "core/chips/scc_chip.h"
#include "core/chips/sn_chip.h"

#include "core/chips/fm_tables.h"
#include "core/vgm/vgm.h"

namespace soundsinth::vgm {

using chips::AyChip;
using chips::SaaChip;
using chips::SccChip;
using chips::SnChip;
using chips::SnVariant;

inline constexpr uint32_t kBatch  = 64;
inline constexpr int32_t kSsgGain = 117; // SSG YM2203
// Номер YM3526 в формате VGM: OPL2 без форм волны, тот же вид Chip::Opl2.
inline constexpr uint8_t kYm3526 = 0x0a;

using util::le16;
using util::le32;

using Opl3Engine = ymfm::fm_engine_base<ymfm::opl3_registers>;
using OpnaEngine = ymfm::fm_engine_base<ymfm::opna_registers>;
using OpmEngine  = ymfm::fm_engine_base<ymfm::opm_registers>;
struct Intf : ymfm::ymfm_interface {};
template <class Engine>
struct Fm {
    Fm() {
        engine.set_tables(chips::fm_tables());
        engine.reset();
    }
    Intf intf;
    Engine engine{intf};
    // Снятие клавиши действует сразу, а не с такта чипа: журнал ставит
    // снятие и взятие ноты одного канала в один отсчёт, и до такта взятие
    // скрыло бы снятие - нота не перезапустилась бы.
    void write(uint32_t reg, uint8_t value) {
        engine.write(static_cast<uint16_t>(reg), value);
        engine.latch_keyoff();
    }
};

// Счёт на частоте чипа: ядро даёт отсчёты чипа, отсчёт выхода - их среднее
// за своё время (так же сводит частоту VGMPlay). Частоты выше половины
// частоты чипа заворачиваются как в микросхеме, а не вокруг 44100 Гц, и
// отсчётов чипа на отсчёт выхода может быть больше двух. N потоков разом.
inline constexpr uint32_t kBoxOne = 1u << 16; // целый отсчёт чипа, Q16
template <uint32_t N>
struct Box {
    int32_t cur[N] = {};      // текущий отсчёт чипа
    uint32_t used  = kBoxOne; // сколько его ушло в выход, Q16
    // Новых отсчётов чипа на m отсчётов выхода длиной span (Q16).
    uint32_t fresh(uint32_t m, uint32_t span) const { return (used + m * span - 1u) >> 16; }
    // Сумма отсчётов чипа за отсчёт выхода с весом по времени; next(cur)
    // кладёт следующий отсчёт чипа. m - сколько первых потоков суммировать
    // (прочие next кладёт, но acc их не считает), не больше N.
    template <class Next>
    void take(uint32_t span, int64_t* acc, Next&& next, uint32_t m = N) {
        for (uint32_t i = 0; i < m; i++) {
            acc[i] = 0;
        }
        for (uint32_t need = span; need != 0;) {
            if (used == kBoxOne) {
                next(cur);
                used = 0;
            }
            const uint32_t part = kBoxOne - used < need ? kBoxOne - used : need;
            for (uint32_t i = 0; i < m; i++) {
                acc[i] += static_cast<int64_t>(cur[i]) * static_cast<int32_t>(part);
            }
            used += part;
            need -= part;
        }
    }
};
// Чип медленнее выхода (PCM на 7-30 кГц): отсчёт выхода - прямая между
// соседними отсчётами чипа, с запаздыванием на один отсчёт чипа, как у
// VGMPlay. Место выхода t на шкале чипа - t * rate / 44100; к отсчёту выхода
// посчитано ceil(места) отсчётов чипа, а записи этого отсчёта выхода
// ложатся раньше новых отсчётов чипа.
// N - сторон у чипа; gen(v) кладёт в v[N] следующий отсчёт чипа.
inline constexpr int64_t kLerpOne = 2048; // вес отсчёта целиком на прямой Lerp
template <uint32_t N>
struct Lerp {
    int32_t prev[N] = {}, next[N] = {}; // два последних отсчёта чипа
    uint32_t rem  = 0;                  // дробная часть места, в 1/44100
    uint32_t need = 0;                  // отсчётов чипа к следующему отсчёту выхода
    template <class Gen>
    void take(uint32_t rate, int32_t* out, Gen&& gen) {
        for (; need != 0; need--) {
            for (uint32_t c = 0; c < N; c++) {
                prev[c] = next[c];
            }
            gen(next);
        }
        // rem < kRate: произведение в 32 разрядах, деление на константу -
        // умножением (64-битное звало __aeabi_ldivmod на каждый отсчёт).
        static_assert(static_cast<uint64_t>(kRate) * kLerpOne < (uint64_t{1} << 32), "rem * kLerpOne fits 32 bits");
        const int64_t f = rem * static_cast<uint32_t>(kLerpOne) / kRate;
        for (uint32_t c = 0; c < N; c++) {
            out[c] = rem == 0 ? next[c] : static_cast<int32_t>((prev[c] * (kLerpOne - f) + next[c] * f) / kLerpOne);
        }
        const uint32_t was  = rem != 0 ? 1u : 0u;
        rem                += rate;
        need                = rem / kRate + (rem % kRate != 0 ? 1u : 0u) - was;
        rem                %= kRate;
    }
    // Чип быстрее выхода: отсчёт выхода - среднее отсчётов чипа по площади
    // его окна (Resampler 3 VGMPlay); прямая прореживала бы без усреднения.
    // Шкала - kRate на отсчёт чипа, rate на отсчёт выхода; rem - сколько
    // осталось от next; recip - 2^32 / rate.
    template <class Gen>
    void take_mean(uint32_t rate, uint32_t recip, int32_t* out, Gen&& gen) {
        int64_t acc[N] = {};
        for (uint32_t want = rate; want != 0;) {
            if (rem == 0) {
                gen(next);
                rem = kRate;
            }
            const uint32_t part = rem < want ? rem : want;
            for (uint32_t c = 0; c < N; c++) {
                acc[c] += static_cast<int64_t>(next[c]) * part;
            }
            rem  -= part;
            want -= part;
        }
        for (uint32_t c = 0; c < N; c++) {
            out[c] = static_cast<int32_t>((acc[c] * recip) >> 32);
        }
    }
};

// Отсчётов выхода, на которые хватит kBatch - 1 новых отсчётов чипа.
inline uint32_t box_room(uint32_t span) {
    return ((kBatch - 1u) << 16) / span;
}
// Кусок счёта: left отсчётов выхода, но не больше box_room(span).
inline uint32_t box_piece(uint32_t span, uint32_t left) {
    const uint32_t room = box_room(span);
    return left < room ? left : room;
}
// Среднее из суммы Box с kMeanFracBits разрядами после запятой; recip -
// 2^(kRecipShift + kMeanFracBits) / span. Постоянный сигнал выходит точно.
inline constexpr uint32_t kMeanFracBits = 3;
inline constexpr uint32_t kRecipShift   = 40;
inline int32_t box_mean8(int64_t acc, uint64_t recip) {
    return static_cast<int32_t>((acc * static_cast<int64_t>(recip) + (int64_t{1} << (kRecipShift - 1))) >> kRecipShift);
}
// Отсчёт выхода из суммы Box с усилением gain: разряды после запятой
// уходят после умножения. box_out_wide - произведение в 64 разрядах.
inline int32_t box_out(int64_t acc, uint64_t recip, int32_t gain) {
    return box_mean8(acc, recip) * gain / (1 << kMeanFracBits);
}
inline int32_t box_out_wide(int64_t acc, uint64_t recip, int32_t gain) {
    return static_cast<int32_t>(static_cast<int64_t>(box_mean8(acc, recip)) * gain / (1 << kMeanFracBits));
}

// Тень регистров FM семейства OPN (YM2203, YM2612). Драйверы приставок
// переписывают тембры и частоты целиком на каждом такте, а таймер - на
// каждом отсчёте ЦАП: до 98% записей повторяют прежнее значение. Такая
// запись звука не меняет: ни дробить ею батч, ни отдавать её ядру незачем.
template <uint32_t N>
struct OpnShadow {
    uint8_t value[N];
    uint8_t known[N / 8] = {};
    uint8_t latch[2]     = {0xff, 0xff}; // старший байт частоты, ждёт записи младшего; 0xff - не писался
    bool has(uint32_t reg) const { return ((known[reg >> 3] >> (reg & 7u)) & 1u) != 0; }
    bool same(uint32_t reg, uint8_t v) const { return has(reg) && value[reg] == v; }
    void set(uint32_t reg, uint8_t v) {
        value[reg]       = v;
        known[reg >> 3] |= static_cast<uint8_t>(1u << (reg & 7u));
    }
};
// Знаковое 9-разрядное значение из младших разрядов v.
inline int16_t sign_extend9(uint16_t v) {
    return static_cast<int16_t>(static_cast<int16_t>(v << 7) >> 7);
}
// Номер регистра с банком: второй банк (порт 1, вторая команда VGM) - с
// 0x100.
inline uint32_t bank_reg(bool hi, uint8_t a) {
    return (hi ? 0x100u : 0u) | a;
}
// Таймеры и адреса, где регистров FM нет (младший байт номера).
inline bool opn_timer_or_unused(uint32_t r) {
    return r < 0x22 || (r >= 0x23 && r <= 0x26) || r == 0x29 || (r >= 0x2d && r <= 0x2f);
}
// Запись в регистр: Skip - ядру не нужна; Latch - нужна, но звука не меняет;
// Sound - меняет звук с этого отсчёта.
enum class OpnWrite { Skip, Latch, Sound };
template <uint32_t N>
OpnWrite opn_write(OpnShadow<N>& s, uint32_t reg, uint8_t v) {
    const uint32_t r = reg & 0xffu;
    if (opn_timer_or_unused(r)) return OpnWrite::Skip;
    if (r == 0x27) {
        // Старшие два разряда - режим канала 3, остальные - таймеры.
        const bool same = s.has(reg) && ((s.value[reg] ^ v) & 0xc0u) == 0;
        s.set(reg, v);
        return same ? OpnWrite::Skip : OpnWrite::Sound;
    }
    if ((r & 0xf0u) == 0xa0) {
        if ((r & 3u) == 3) return OpnWrite::Skip;
        // Старший байт частоты ложится в общую защёлку (своя у 0xA4-0xA6 и
        // у 0xAC-0xAE) и действует с записью младшего байта канала.
        uint8_t& latch = s.latch[(r >> 3) & 1u];
        if ((r & 4u) != 0) {
            if (latch == (v & 0x3fu)) return OpnWrite::Skip;
            latch = v & 0x3fu;
            return OpnWrite::Latch;
        }
        if (s.same(reg, v) && s.same(reg | 4u, latch)) return OpnWrite::Skip;
        s.set(reg, v);
        s.set(reg | 4u, latch);
        return OpnWrite::Sound;
    }
    if (s.same(reg, v)) return OpnWrite::Skip;
    s.set(reg, v);
    return OpnWrite::Sound;
}

// ОЗУ сэмплов Y8950 (MSX-AUDIO): 18 разрядов адреса.
inline constexpr uint32_t kY8950RamBytes = 0x40000;

// Образ ПЗУ ритм-сэмплов YM2608 (set_rhythm_rom).
extern const uint8_t* g_rhythm_rom;

// Память сэмплов ADPCM чипа: куски образа из блоков данных журнала, читаются
// на месте по байту на запрос движка; поздний кусок перекрывает ранний, вне
// образа - ноль. У чтения ADPCM-A и ADPCM-B - свой вид блока (0 - образа нет)
// и свой последний найденный кусок: чтение идёт подряд.
struct Rom : ymfm::ymfm_interface {
    // second - образ второго чипа пары; pcm_a и pcm_b - виды блоков.
    Rom(const Blocks& b, bool second_chip, uint8_t pcm_a, uint8_t pcm_b) : blocks(b), second(second_chip), type{pcm_a, pcm_b} {}
    const Blocks& blocks;
    const uint8_t* rhythm = nullptr; // ADPCM-A читает ПЗУ внутри чипа, а не блоки
    const bool second;
    const uint8_t type[2];
    Blocks::RomCursor last[2]{};
    // ОЗУ ADPCM-B, которое пишут регистрами (Y8950): указатель на Unit::ram;
    // после первой записи ADPCM-B читает его, а не блоки.
    uint8_t* const* ram = nullptr;
    bool ram_written    = false;
    uint8_t ymfm_external_read(ymfm::access_class access, uint32_t address) override {
        if (access != ymfm::ACCESS_ADPCM_A && access != ymfm::ACCESS_ADPCM_B) return 0;
        const uint32_t k = access == ymfm::ACCESS_ADPCM_B ? 1u : 0u;
        if (k == 0 && rhythm != nullptr) return address < kRhythmRomBytes ? rhythm[address] : uint8_t{0};
        if (k == 1 && ram_written) return (*ram)[address & (kY8950RamBytes - 1u)];
        return blocks.rom_byte(type[k], second, address, last[k]);
    }
    void ymfm_external_write(ymfm::access_class access, uint32_t address, uint8_t data) override {
        if (access != ymfm::ACCESS_ADPCM_B || ram == nullptr || *ram == nullptr) return;
        (*ram)[address & (kY8950RamBytes - 1u)] = data;
        ram_written                             = true;
    }
};

// Запись, которая звука не меняет и ядру не нужна: повтор прежнего значения
// и таймеры (0x10-0x14, плеер их не ведёт). Регистр 0x01 (сброс LFO)
// действует каждой записью. Клавиши (0x08) помнятся по каналу; 0x19 - два
// регистра, AMD и PMD, по разряду 7.
// Тень OPM: 256 регистров, за ними клавиши по каналу и AMD/PMD.
inline constexpr uint32_t kOpmKeySlot    = 0x100; // 8 каналов
inline constexpr uint32_t kOpmDepthSlot  = 0x108; // AMD, PMD
inline constexpr uint32_t kOpmShadowSize = 272;
static_assert(kOpmDepthSlot + 2u <= kOpmShadowSize, "the OPM shadow holds the keys and both depths");

inline bool opm_skip(OpnShadow<kOpmShadowSize>& s, uint8_t reg, uint8_t v) {
    if (reg >= 0x10 && reg <= 0x14) return true;
    if (reg == 0x01) return false;
    const uint32_t slot = reg == 0x08 ? kOpmKeySlot + (v & 7u) : reg == 0x19 ? kOpmDepthSlot + (v >> 7) : reg;
    if (s.same(slot, v)) return true;
    s.set(slot, v);
    return false;
}

// Номер потока: потока нет; в команде стопа - все потоки.
inline constexpr uint8_t kNoStream   = 0xff;
inline constexpr uint8_t kAllStreams = 0xff;
inline constexpr int16_t kNoDac      = INT16_MIN; // в строке ЦАП батча: канал 6 играет FM
// Поток ЦАП: отсчёты банка идут в регистр 0x2A с частотой freq. Счёт - как у
// VGMPlay: место в данных к отсчёту выхода t - round(t * step * freq / 44100),
// отсчёт данных пишется в чип, когда место до него дошло.
struct DacStream {
    uint8_t id      = kNoStream; // номер потока журнала
    bool running    = false;
    bool loop       = false;
    bool reverse    = false;
    bool sent       = false; // отсчёт текущего места уже записан в чип
    uint8_t step    = 1;     // шаг по данным
    uint8_t base    = 0;     // сдвиг начала
    uint32_t freq   = 0;     // отсчётов данных в секунду
    uint32_t start  = 0;     // начало в банке
    uint32_t count  = 0;     // отсчётов на проход
    uint32_t remain = 0;
    uint32_t pos    = 0; // пройдено по данным
    uint32_t target = 0; // место, до которого дошло время
    uint32_t acc    = 0; // дробная часть места, в 1/44100
};
inline constexpr uint32_t kStreamMaxHz = 1000000; // частота потока из журнала - не выше
// Режим запуска потока: вид длины в младших разрядах, задом наперёд, по кругу.
inline constexpr uint8_t kStreamLenMode = 0x0f;
inline constexpr uint8_t kStreamReverse = 0x10;
inline constexpr uint8_t kStreamLoop    = 0x80;

// Поток журнала (команды 0x90-0x95) к чипу вида type: отсчёты банка вида
// bank идут командой reg (порт port) с частотой потока.
struct Stream {
    DacStream s;
    uint8_t type        = 0;
    uint8_t port        = 0;
    uint8_t reg         = 0;
    uint8_t bank        = 0;
    uint32_t bank_bytes = 0;
    Blocks::PcmCursor cur;
};
// Команда потока p. Поток берёт чип вида type (второй - second) по 0x90,
// остальные команды - по номеру потока. sync() зовётся перед тем, как
// команда меняет поток: чип досчитывается до своего отсчёта.
// Проход потока с начала: счёт отсчётов, позиция и накопитель шага.
inline void restart_pass(DacStream& s) {
    s.remain = s.count;
    s.pos    = 0;
    s.target = 0;
    s.acc    = kRate / 2u;
}

template <class Sync>
void stream_command(Stream& st, const Blocks& blocks, const uint8_t* p, uint8_t type, bool second, Sync&& sync);
// Один отсчёт выхода потока: send(байт) - отсчёт данных текущего места, затем
// места, до которых дошло время. Проход кончился - заново или стоп.
template <class Send>
void stream_tick(Stream& st, const Blocks& blocks, Send&& send);

// Аргументы generate_channels движков ymfm: шаг kRatioOne - отсчёт FM на
// отсчёт чипа (Q24); предел 16-разрядного отсчёта; 9-разрядный выход -
// сдвиг kNineBitShift и предел kNineBitClip.
inline constexpr uint32_t kRatioOne     = 1u << 24;
inline constexpr int32_t kClip16        = 32767;
inline constexpr uint32_t kNineBitShift = 5;
inline constexpr int32_t kNineBitClip   = 256;
// YM2612: сумматор канала 9-разрядный, [-256, 255] (Nuked OPN2_ChGenerate).
inline constexpr int32_t kOpn2Clip = 255;

// Отсчётов FM на отсчёт выхода, Q24; движок OPL берёт не больше двух.
inline uint32_t fm_ratio(uint32_t clock, uint32_t divider) {
    const uint64_t r = (static_cast<uint64_t>(clock) << 24) / (static_cast<uint64_t>(divider) * kRate);
    return r > 2u * kRatioOne ? 2u * kRatioOne : static_cast<uint32_t>(r);
}

// Чип с одним выходом на частоте чипа: make(k) кладёт k отсчётов чипа в
// строки rows, по каналу на строку, и возвращает каналы, где есть звук; их
// сумма - через усреднитель в обе стороны выхода. kClamp - сумма цифровая и
// ограничена шкалой ЦАП чипа, как в микросхеме (и в ymfm); без него -
// сложение аналоговое (YM2413). Список строк со звуком - на N строк массива
// rows (не больше 9 у YM2413), а не с запасом: он в кадре стека рендера.
template <bool kClamp = true, class Make, class Row, size_t N>
void mono_run(Make&& make, Box<1>& box, Row (&rows)[N], uint32_t channels, uint32_t span, uint64_t recip, int32_t gain, int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n;) {
        const uint32_t m     = box_piece(span, n - i);
        const uint32_t fresh = box.fresh(m, span);
        const uint32_t live  = fresh != 0 ? make(fresh) : 0u;
        // Сводятся только каналы со звуком.
        const int16_t* on[N];
        uint32_t count = 0;
        for (uint32_t c = 0; c < channels; c++) {
            if (((live >> c) & 1u) != 0) on[count++] = rows[c];
        }
        uint32_t k = 0;
        for (uint32_t j = 0; j < m; j++, i++) {
            int64_t acc[1];
            box.take(span, acc, [&](int32_t* cur) {
                int32_t sum = 0;
                for (uint32_t c = 0; c < count; c++) {
                    sum += on[c][k];
                }
                cur[0] = kClamp ? util::sat_s16(sum) : sum;
                k++;
            });
            const int32_t v  = box_out(acc[0], recip, gain);
            l[i]            += v;
            r[i]            += v;
        }
    }
}

// Стороны выхода канала: маска kSideLeft | kSideRight.
inline constexpr uint32_t kSideLeft  = 1u;
inline constexpr uint32_t kSideRight = 2u;

// Чип с двумя сторонами на частоте чипа: как mono_run, а side(c) - стороны
// канала c (разряд 0 - левая, разряд 1 - правая). Сумма стороны - в шкале
// ЦАП чипа. Списки сторон - на N строк массива rows, как у mono_run.
template <class Make, class Side, class Row, size_t N>
void stereo_run(Make&& make, Side&& side, Box<2>& box, Row (&rows)[N], uint32_t channels, uint32_t span, uint64_t recip, int32_t gain, int32_t* l, int32_t* r,
                uint32_t n) {
    for (uint32_t i = 0; i < n;) {
        const uint32_t m     = box_piece(span, n - i);
        const uint32_t fresh = box.fresh(m, span);
        const uint32_t live  = fresh != 0 ? make(fresh) : 0u;
        const int16_t* left[N];
        const int16_t* right[N];
        uint32_t nl = 0, nr = 0;
        for (uint32_t c = 0; c < channels; c++) {
            if (((live >> c) & 1u) == 0) continue;
            const uint32_t s = side(c);
            if ((s & kSideLeft) != 0) left[nl++] = rows[c];
            if ((s & kSideRight) != 0) right[nr++] = rows[c];
        }
        uint32_t k = 0;
        for (uint32_t j = 0; j < m; j++, i++) {
            int64_t acc[2];
            box.take(span, acc, [&](int32_t* cur) {
                int32_t sl = 0, sr = 0;
                for (uint32_t q = 0; q < nl; q++) {
                    sl += left[q][k];
                }
                for (uint32_t q = 0; q < nr; q++) {
                    sr += right[q][k];
                }
                cur[0] = util::sat_s16(sl);
                cur[1] = util::sat_s16(sr);
                k++;
            });
            l[i] += box_out(acc[0], recip, gain);
            r[i] += box_out(acc[1], recip, gain);
        }
    }
}

// Чип с одним выходом (box1_run), с двумя сторонами (box2_run) или со
// стерео в 32 разрядах (wide2_run) на частоте выше выхода: gen кладёт k
// отсчётов чипа chip в строки Scratch. Одна копия цикла на все чипы; gen
// зовётся раз на кусок, не на отсчёт.
using Gen1 = void (*)(void* chip, int16_t* out, uint32_t k);
using Gen2 = void (*)(void* chip, int16_t* l, int16_t* r, uint32_t k);
using GenW = void (*)(void* chip, int32_t* l, int32_t* r, uint32_t k);
void box1_run(Unit& u, Box<1>& box, Gen1 gen, void* chip, int32_t* l, int32_t* r, uint32_t n);
void box2_run(Unit& u, Box<2>& box, Gen2 gen, void* chip, int32_t* l, int32_t* r, uint32_t n);
void wide2_run(Unit& u, Box<2>& box, GenW gen, void* chip, int32_t* l, int32_t* r, uint32_t n);

// Буферы батча, одни на все чипы: у ядер с перепадами - строки разностей и
// отсчёты выходов (SAA1099 - 12 выходов), у OPL3 - отсчёты 18 каналов. FM
// YM2203 пишет в выходы 3-5, рядом со своим SSG. У YM2612 строки 0-5 -
// каналы FM куска, строка 6 - ЦАП на весь батч.
struct Scratch {
    union {
        struct {
            SaaChip::Row rows[SaaChip::kOutputs];
            int16_t out[SaaChip::kOutputs][kBatch];
        } psg;
        int16_t fm[Opl3Engine::CHANNELS][kBatch];
        int32_t wide[2][kBatch]; // стерео чипа, считающего на частоте выхода
    };
    // Таблицы poly17 POKEY (MAME и PokeyHw): одна на вид, второй чип пары
    // SAP её не повторяет.
    const uint8_t* pokey_p17    = nullptr;
    const uint8_t* pokey_hw_p17 = nullptr;
};

// Чип плеера, общая часть. Ядро и код вида - в наследнике (Sn76489Unit,
// Ym2203Unit, ...):
// конструктор, begin, write, end, heard; у вида, который считается кусками, -
// run. По виду их зовёт visit(). Без своих end и heard вид считается до
// конца батча (run_to) и отвечает chip.heard() (unit_end, unit_heard).
struct Unit {
    ChipSpec spec;
    int32_t gain;       // вес чипа в сумме шины
    Scratch* sc;        // буферы батча
    uint32_t* pieces;   // счётчик кусков плеера
    uint32_t span  = 0; // счёт на частоте чипа: отсчётов чипа на отсчёт выхода, Q16
    uint64_t recip = 0; // 2^43 / span
    // Выход куска (bind_piece): begin, write, end и run_to сводят в mix_l/mix_r
    // с отсчёта done.
    uint32_t done  = 0;       // отсчётов батча посчитано кусками и сведено
    int32_t* mix_l = nullptr; // сумма шины на время батча
    int32_t* mix_r = nullptr;
    // Начало батча на n отсчётов и команда потока ЦАП: виду без своих - пусто.
    void begin(uint32_t) {}
    void stream_cmd(uint32_t, const uint8_t*) {}
    // Запись в память чипа блоком данных (0x67, виды 0xC0-0xDF) или копией
    // из банка (0x68): p - команда, len - её длина.
    void data_cmd(uint32_t, const uint8_t*, uint32_t) {}
    // Команда из пяти байтов (0xE1-0xFF), уже по адресу чипа: p - команда.
    void long_cmd(uint32_t, const uint8_t*) {}
    uint8_t* ram = nullptr; // память чипа в PSRAM (Player::ram_need), nullptr - нет
    bool live    = false;   // чип, заведённый заранее, зазвучал (ChipSpec::standby)
};

// Кусок батча чипу u: выход с l и r, счёт с нуля.
inline void bind_piece(Unit& u, int32_t* l, int32_t* r) {
    u.mix_l = l;
    u.mix_r = r;
    u.done  = 0;
}

// Канал FM тише этого не слышен: ослабление огибающей плюс общий уровень
// ymfm, 0x200 - 48 дБ.
inline constexpr uint32_t kHeard = 0x200;
inline uint32_t playing(const ymfm::adpcm_b_engine& pcm) {
    return (pcm.status() & ymfm::adpcm_b_channel::STATUS_PLAYING) != 0 ? 1u : 0u;
}

// Строки батча from[0..n) - в out.
inline void rows(int16_t** out, int16_t (*from)[kBatch], uint32_t n) {
    for (uint32_t c = 0; c < n; c++) {
        out[c] = from[c];
    }
}

// Стороны канала c по регистрам OPN и OPM.
template <class Regs>
uint32_t sides(const Regs& regs, uint32_t c) {
    const uint32_t co = Regs::channel_offset(c);
    return (regs.ch_output_0(co) != 0 ? kSideLeft : 0u) | (regs.ch_output_1(co) != 0 ? kSideRight : 0u);
}

// Отсчётов чипа на отсчёт выхода для Box: Q16 и обратная величина. Больше
// kBatch - 2 отсчётов чипа на отсчёт выхода усреднитель за раз не берёт.
// Не встраивается: зовут конструкторы всех видов с Box.
SOUNDSINTH_NOINLINE void set_span(Unit& u, uint32_t divider);

// Чип со своим run - до отсчёта to батча, сразу в сумму шины: запись, которая
// меняет выходы канала, действует со своего отсчёта.
template <class C>
void run_to(C& c, uint32_t to) {
    if (to <= c.done) return;
    ++*c.pieces;
    c.run(c.mix_l + c.done, c.mix_r + c.done, to - c.done);
    c.done = to;
}

// Стерео-чип медленнее выхода: chip.next(l, r) - его отсчёт, rate - его
// частота (запись в чип идёт между run, внутри run она постоянна); выход -
// линейная интерполяция.
template <class C>
SOUNDSINTH_ALWAYS_INLINE void lerp_run(Unit& u, Lerp<2>& lerp, uint32_t rate, C& chip, int32_t* l, int32_t* r, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        int32_t v[2];
        lerp.take(rate, v, [&](int32_t* s) { chip.next(s[0], s[1]); });
        l[i] += v[0] * u.gain;
        r[i] += v[1] * u.gain;
    }
}

// То же для чипа быстрее выхода: среднее по площади (Lerp::take_mean).
template <class C>
void mean_run(Unit& u, Lerp<2>& lerp, uint32_t rate, C& chip, int32_t* l, int32_t* r, uint32_t n) {
    // Деление - раз на кусок, не на отсчёт.
    const auto recip = static_cast<uint32_t>((uint64_t{1} << 32) / rate);
    for (uint32_t i = 0; i < n; i++) {
        int32_t v[2];
        lerp.take_mean(rate, recip, v, [&](int32_t* s) { chip.next(s[0], s[1]); });
        l[i] += v[0] * u.gain;
        r[i] += v[1] * u.gain;
    }
}

// Запись журнала в чип после счёта до неё: регистр a (разряд 7 - чип пары)
// данными b, или регистр (a << 8) | b данными d.
template <class C>
void reg8_write(C& c, uint32_t at, uint8_t a, uint8_t b) {
    run_to(c, at);
    c.chip.write(a & 0x7fu, b);
}
template <class C>
void reg16_write(C& c, uint32_t at, uint8_t a, uint8_t b, uint8_t d) {
    run_to(c, at);
    c.chip.write((static_cast<uint32_t>(a & 0x7fu) << 8) | b, d);
}

// Запись в FM семейства OPN через тень: повтор не доходит до ядра, запись
// без звука не дробит батч.
template <class C>
void shadow_write(C& c, uint32_t at, uint32_t reg, uint8_t v) {
    const OpnWrite kind = opn_write(c.shadow, reg, v);
    if (kind == OpnWrite::Sound) run_to(c, at);
    if (kind != OpnWrite::Skip) c.fm.write(reg, v);
}

// Запись в регистр AY и SSG со своего отсчёта; phase - фаза внутри него в
// 1/32 отсчёта (команда kCmdAyPhase).
inline void ay_write(AyChip& chip, uint32_t at, uint8_t reg, uint8_t v, uint32_t phase = 0) {
    chip.run_to(phase != 0 ? chip.units_at(at, phase) : chip.units_at(at));
    chip.write(reg, v);
}

// Конец батча AY и SSG: каналы по раскладке ChipSpec::layout.
void ay_end(AyChip& chip, Unit& u, int32_t gain, uint32_t n);

template <class Sync>
void stream_command(Stream& st, const Blocks& blocks, const uint8_t* p, uint8_t type, bool second, Sync&& sync) {
    DacStream& s = st.s;
    if (p[0] == 0x90) {
        if (p[1] != kNoStream && (p[2] & 0x7fu) == type && ((p[2] & 0x80u) != 0) == second) {
            sync();
            s       = DacStream{};
            s.id    = p[1];
            st.port = p[3];
            st.reg  = p[4];
        }
        return;
    }
    // Стоп с номером kAllStreams - всем потокам.
    if (s.id == kNoStream || (p[1] != s.id && !(p[0] == 0x94 && p[1] == kAllStreams))) return;
    sync();
    // Запуск: место начала (0xffffffff - прежнее), вид длины в младших
    // разрядах mode, разряд 4 - задом наперёд, разряд 7 - по кругу.
    auto start = [&](uint32_t from, uint8_t mode, uint32_t length) {
        st.bank_bytes = blocks.pcm_bytes(st.bank);
        if (from != 0xffffffffu) s.start = from + s.base < st.bank_bytes ? from + s.base : st.bank_bytes;
        switch (mode & kStreamLenMode) {
            case 0x00: // длина прежняя
                break;
            case 0x01: // число отсчётов данных
                s.count = length;
                break;
            case 0x02: // миллисекунды - формула VGMPlay
                s.count = s.freq != 0 ? 1000u * length / s.freq : 0;
                break;
            case 0x03: // до конца банка
                s.count = (st.bank_bytes - (s.start - s.base)) / s.step;
                break;
            case 0x0f: // байты
                s.count = length / s.step;
                break;
            default:
                s.count = 0;
                break;
        }
        s.reverse = (mode & kStreamReverse) != 0;
        s.loop    = (mode & kStreamLoop) != 0;
        restart_pass(s);
        s.sent    = false;
        s.running = true;
    };
    switch (p[0]) {
        case 0x91:
            st.bank = p[2];
            s.step  = p[3] != 0 ? p[3] : uint8_t{1};
            s.base  = p[4];
            break;
        case 0x92:
            s.freq = le32(p + 2) < kStreamMaxHz ? le32(p + 2) : kStreamMaxHz;
            break;
        case 0x93:
            if (blocks.pcm_bytes(st.bank) != 0) start(le32(p + 2), p[6], le32(p + 7));
            break;
        case 0x94:
            s.running = false;
            break;
        case 0x95: {
            // Блок банка по номеру; номер за концом - блок 0.
            uint32_t from = 0, size = 0;
            if (!blocks.pcm_block(st.bank, le16(p + 2), from, size) && !blocks.pcm_block(st.bank, 0, from, size)) break;
            start(from, static_cast<uint8_t>(0x0fu | (p[4] & 0x10u) | ((p[4] & 0x01u) << 7)), size);
            break;
        }
        default:
            break;
    }
}

template <class Send>
void stream_tick(Stream& st, const Blocks& blocks, Send&& send) {
    DacStream& s = st.s;
    auto put     = [&] {
        if (s.sent) return;
        s.sent                = true;
        const uint32_t passed = s.count - s.remain;
        const uint32_t at     = s.start + (s.reverse ? s.count - 1u - passed : passed) * s.step;
        if (s.remain != 0 && at < st.bank_bytes) send(blocks.pcm_byte(st.bank, at, st.cur));
    };
    s.acc    += static_cast<uint32_t>(s.step) * s.freq;
    s.target += s.acc / kRate;
    s.acc    %= kRate;
    put();
    while (s.remain != 0 && s.pos < s.target) {
        put();
        s.pos  += s.step;
        s.sent  = false;
        s.remain--;
    }
    if (s.remain == 0 && s.loop && s.count != 0) restart_pass(s);
    if (s.remain == 0) s.running = false;
}

} // namespace soundsinth::vgm
