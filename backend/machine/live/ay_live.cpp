// SPDX-License-Identifier: MIT
#include "machine/live/ay_live.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <new>

#include "ymfm_opn.h"

#include "platform/hot_path.h"
#include "platform/log.h"
#include "util/saturate.h"

#include "core/chips/ay_chip.h"
#include "core/chips/fm_tables.h"
#include "core/memory/arena.h"
#include "core/sample_rate.h"

#include "devices/hal/z80_ports.h"

#include "machine/live/ay_port.h"
#include "machine/live/live_clock.h"
#include "machine/live/live_keep.h"
#include "machine/live/live_tap.h"

namespace machine::live {

namespace {

using soundsinth::kSampleRateHz;
using soundsinth::chips::AyChip;

TapReader s_tap;               // свой хвост в кольце отвода, пишет рендер
uint32_t s_writes     = 0;     // записей AY принято, пишет рендер
uint32_t s_late       = 0;     // пишет рендер
uint32_t s_ts_selects = 0;     // выборов чипа TurboSound (#FE/#FF), пишет рендер
bool s_pair           = false; // второй чип выбирали после сброса или настройки
TapReset s_reset;              // сброс машины

// TurboSound: два чипа на одних портах, запись 1111xxxx в #FFFD выбирает
// чип младшим разрядом: единица (#FF) - первый, ноль (#FE) - второй;
// разряды 1-3 - управление MultiSound, выбору не мешают. Без TurboSound это
// выбор несуществующего регистра, как у одиночного чипа.
constexpr uint32_t kChips = kAyChips;
static_assert(kAyRegs == AyChip::kRegs, "the bus shadow holds every SSG register");
// Чип и строки разностей его выходов; оба чипа считаются разом, строки свои.
// Память - в начале арены, которое смена трека не освобождает; берётся при
// включении: TurboSound - два чипа, иначе один.
struct Unit {
    AyChip ay;
    AyChip::Row rows[AyChip::kChannels];
};
Unit* s_unit           = nullptr;
uint32_t s_units       = 0; // сколько взято в арене
uint32_t s_count       = 0; // сколько в работе
uint32_t s_chip        = 0; // куда идут записи
bool s_ts              = false;
TickRatio s_tick_ratio = tick_ratio(soundsinth::chips::kAyClockHz, 8u * kLiveBusHz); // такт AY к полумикросекундам
LiveClock s_time;
uint8_t s_reg[kChips] = {};
bool s_reg_ok[kChips] = {};

// TurboSound FM: у каждого чипа, кроме SSG (он же ядро AY), FM-часть YM2203 -
// три канала на движке OPNA. Номер регистра у YM2203 - байт целиком: до #10
// - SSG, дальше - FM. FM звучит, пока разряд 2 управления 1111xxxx в нуле;
// после сброса машины - молчит. Вход чипа - удвоенный такт SSG, отсчёт FM -
// вход / 72.
using FmEngine                 = ymfm::fm_engine_base<ymfm::opna_registers>;
constexpr uint32_t kFmChannels = 3;
constexpr uint32_t kFmMask     = (1u << kFmChannels) - 1u;
// Доли каналов в Q8: 256 - целиком, 170 - две трети.
constexpr int32_t kGainUnityQ8     = 256;
constexpr int32_t kGainTwoThirdsQ8 = 170;
// Доля канала FM в обе стороны: уровень FM против SSG у железа не замерен;
// несущая на полном уровне - половина полного канала SSG.
constexpr int32_t kFmGain = kGainUnityQ8;
// Канал FM слышен, если несущая громче -48 дБ полного уровня.
constexpr uint32_t kFmHeardLevel = 0x200;
// FM - на частоте чипа (такт * kFmInputMul / kFmPrescale), отсчёт вывода -
// среднее отсчётов чипа по площади своего окна, как у YM2203 плеера VGM.
// Отсчётов чипа на отсчёт вывода, Q16 - s_fm_span.
constexpr uint64_t kFmInputMul  = 2u;
constexpr uint64_t kFmPrescale  = 72u;
constexpr uint32_t kFmOne       = 1u << 16; // целый отсчёт чипа, Q16
constexpr uint32_t kFmChipChunk = 32;       // отсчётов чипа за одну генерацию
constexpr uint32_t kFmRatioOne  = 1u << 24; // шаг движка - отсчёт чипа
struct FmIntf : ymfm::ymfm_interface {};
struct FmUnit {
    FmIntf intf;
    FmEngine engine{intf};
    int16_t out[kFmChannels][AyChip::kMaxBatch];
    int16_t chip[kFmChannels][kFmChipChunk]; // отсчёты чипа порции
    int32_t cur[kFmChannels] = {};           // текущий отсчёт чипа
    uint32_t used            = kFmOne;       // сколько его ушло в вывод, Q16
    uint32_t done            = 0;            // отсчётов текущего батча посчитано
    bool sound               = false;        // в текущем батче движок считался
};
FmUnit* s_fm_store  = nullptr; // пара, в той же памяти арены
FmUnit* s_fm        = nullptr; // она же, пока режим - TurboSound FM
uint32_t s_fm_span  = 0;       // отсчётов чипа на отсчёт вывода, Q16
uint32_t s_fm_recip = 0;       // 2^32 / s_fm_span
bool s_fm_sound     = false;   // FM включён управлением
// Раскладка: доля канала слева и справа, 256 - целиком.
int32_t s_gain_l[AyChip::kChannels] = {};
int32_t s_gain_r[AyChip::kChannels] = {};
const char* s_layout_name           = "";
uint32_t s_heard                    = 0; // голосов слышно, пишет рендер

soundsinth::audio::SoundSource s_source;

// FM чипа - до отсчёта to текущего батча. Чип, у которого все операторы
// затухли и клавиши отпущены, не считается: до записи его выход - ноль.
// Нули пишутся только в батче, где движок считался: иначе строки не читают.
void fm_run(FmUnit& fm, uint32_t to) {
    if (to <= fm.done) return;
    const auto zero = [&fm](uint32_t from, uint32_t till) {
        for (uint32_t c = 0; c < kFmChannels; ++c) {
            std::fill(fm.out[c] + from, fm.out[c] + till, int16_t{0});
        }
    };
    if (fm.engine.idle()) {
        if (fm.sound) zero(fm.done, to);
        std::fill(std::begin(fm.cur), std::end(fm.cur), 0);
    } else {
        if (!fm.sound) zero(0, fm.done);
        int16_t* rows[FmEngine::CHANNELS] = {};
        for (uint32_t c = 0; c < kFmChannels; ++c) {
            rows[c] = fm.chip[c];
        }
        const uint32_t span = s_fm_span;
        for (uint32_t i = fm.done; i < to;) {
            // Отсчётов вывода в порции: их отсчёты чипа влезают в fm.chip.
            uint32_t m           = ((kFmChipChunk - 1u) << 16) / span;
            m                    = m == 0 ? 1u : (m < to - i ? m : to - i);
            const uint32_t fresh = (fm.used + m * span - 1u) >> 16;
            if (fresh != 0) fm.engine.generate_channels(kFmMask, rows, fresh, kFmRatioOne, 0, 32767);
            uint32_t k = 0;
            for (const uint32_t end = i + m; i < end; ++i) {
                int64_t acc[kFmChannels] = {};
                for (uint32_t need = span; need != 0;) {
                    if (fm.used == kFmOne) {
                        for (uint32_t c = 0; c < kFmChannels; ++c) {
                            fm.cur[c] = fm.chip[c][k];
                        }
                        ++k;
                        fm.used = 0;
                    }
                    const uint32_t part = kFmOne - fm.used < need ? kFmOne - fm.used : need;
                    for (uint32_t c = 0; c < kFmChannels; ++c) {
                        acc[c] += static_cast<int64_t>(fm.cur[c]) * part;
                    }
                    fm.used += part;
                    need    -= part;
                }
                for (uint32_t c = 0; c < kFmChannels; ++c) {
                    fm.out[c][i] = static_cast<int16_t>((acc[c] * s_fm_recip) >> 32);
                }
            }
        }
        fm.sound = true;
    }
    fm.done = to;
}

void apply(TapPort port, uint8_t data, uint64_t tick) {
    ++s_writes;
    if (port == TapPort::AySelect) {
        if (s_ts && ms_is_control(data)) {
            s_chip = ms_chip_of(data);
            ++s_ts_selects;
            s_pair     = s_pair || s_chip != 0;
            s_fm_sound = (data & kMsFmOffBit) == 0;
        }
        if (s_fm != nullptr) {
            s_reg_ok[s_chip] = true;
            s_reg[s_chip]    = data;
            return;
        }
        // Выбор с ненулевой старшей тетрадой снимает выбор регистра: данные
        // после него чип не принимает.
        s_reg_ok[s_chip] = (data & 0xf0u) == 0;
        s_reg[s_chip]    = data & 0x0fu;
        return;
    }
    if (!s_reg_ok[s_chip]) return;
    AyChip& ay = s_unit[s_chip].ay;
    if (tick < ay.now()) {
        tick = ay.now();
        ++s_late;
    }
    const uint8_t reg = s_reg[s_chip];
    if (reg >= AyChip::kRegs) {
        // Регистр FM: запись ложится в свой отсчёт батча.
        FmUnit& fm = s_fm[s_chip];
        fm_run(fm, ay.sample_at(tick));
        uint8_t value = data;
        if (ymfm::ym2203_on_opna(reg, value)) fm.engine.write(reg, value);
        return;
    }
    ay.run_to(tick);
    ay.write(reg, data);
}

// Записи с тактом внутри батча, по порядку. Батч у чипов общий.
// stale - записи до простоя рендера: все на такт привязки.
void drain(uint64_t now, bool stale) {
    uint32_t e = 0;
    while (tap_peek(s_tap, e)) {
        const auto port = static_cast<TapPort>(tap_port(e));
        if (port == TapPort::AySelect || port == TapPort::AyData) {
            // Такт ядра - вход чипа / 8.
            const uint64_t tick = stale ? s_time.origin_tick : s_time.tick_of(tap_stamp(e), now, s_tick_ratio);
            if (tick > s_unit[0].ay.last_units()) return;
            apply(port, tap_data(e), tick);
        }
        tap_next(s_tap);
    }
}

// Сброс в начале батча: записи до него выброшены, регистры в ноль записями,
// чтобы перепад уровня лёг ступенькой.
void machine_reset() {
    if (!s_reset.take(s_tap)) return;
    for (uint32_t c = 0; c < s_count; ++c) {
        for (uint8_t r = 0; r < AyChip::kRegs; ++r) {
            s_unit[c].ay.write(r, 0);
        }
        s_reg_ok[c] = false;
        if (s_fm != nullptr) s_fm[c].engine.reset();
    }
    s_chip     = 0;
    s_pair     = false;
    s_fm_sound = false;
}

// Батч k отсчётов: чипы начинают его с чистого.
SOUNDSINTH_ALWAYS_INLINE void begin_batch(uint32_t k) {
    for (uint32_t c = 0; c < s_count; ++c) {
        s_unit[c].ay.begin(k, s_unit[c].rows);
        if (s_fm != nullptr) {
            s_fm[c].done  = 0;
            s_fm[c].sound = false;
        }
    }
}

// FM чипа c - на шину, доля both. Считается и при звуке, выключенном
// управлением: состояние чипа идёт дальше.
SOUNDSINTH_ALWAYS_INLINE void mix_fm(uint32_t c, uint32_t k, int32_t both, int32_t* mix_l, int32_t* mix_r) {
    FmUnit& fm = s_fm[c];
    fm_run(fm, k);
    if (!s_fm_sound || !fm.sound) return;
    for (uint32_t i = 0; i < k; ++i) {
        // Сумма трёх каналов - в шкалу ЦАП чипа, как у ymfm и плеера VGM
        // (mono_run, kClamp): громкий аккорд не выходит за неё втрое.
        const int32_t v  = (util::sat_s16(fm.out[0][i] + fm.out[1][i] + fm.out[2][i]) * kFmGain >> 8) * both;
        mix_l[i]        += v;
        mix_r[i]        += v;
    }
}

// Каналы AY чипа c - на шину по раскладке, доля both. Буфер один на чип по
// очереди - кадр стека рендера невелик. Масштаб шины Q24.8: отсчёт канала
// * 256 при доле 256.
SOUNDSINTH_ALWAYS_INLINE void mix_ssg(uint32_t c, uint32_t k, int32_t both, int32_t* mix_l, int32_t* mix_r) {
    int16_t buf[AyChip::kChannels][AyChip::kMaxBatch];
    int16_t* const out[AyChip::kChannels] = {buf[0], buf[1], buf[2]};
    if (!s_unit[c].ay.end(out)) return; // весь батч тишина
    for (uint32_t i = 0; i < k; ++i) {
        mix_l[i] += ((buf[0][i] * s_gain_l[0] + buf[1][i] * s_gain_l[1] + buf[2][i] * s_gain_l[2]) >> 8) * both;
        mix_r[i] += ((buf[0][i] * s_gain_r[0] + buf[1][i] * s_gain_r[1] + buf[2][i] * s_gain_r[2]) >> 8) * both;
    }
}

// Во флеше: зовётся раз на буфер; в SRAM - только приём из обработчика шины.
void render_add(void*, int32_t* mix_l, int32_t* mix_r, uint32_t n) {
    if (!g_ay_live_on) return;
    const uint64_t now = live_clock_now();
    bool stale         = s_time.sync(now, s_unit[0].ay.now());
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = n - at < AyChip::kMaxBatch ? n - at : AyChip::kMaxBatch;
        begin_batch(k);
        machine_reset();
        drain(now, stale);
        stale = false;
        // С первого выбора второго чипа TurboSound оба чипа - на две трети, и доля не
        // меняется от батча к батчу: смена была бы ступенькой громкости.
        const int32_t both = s_pair ? kGainTwoThirdsQ8 : kGainUnityQ8;
        for (uint32_t c = 0; c < s_count; ++c) {
            if (s_fm != nullptr) mix_fm(c, k, both, mix_l + at, mix_r + at);
            mix_ssg(c, k, both, mix_l + at, mix_r + at);
        }
        at += k;
    }
    uint32_t heard = 0;
    for (uint32_t c = 0; c < s_count; ++c) {
        heard += s_unit[c].ay.heard();
        if (s_fm != nullptr && s_fm_sound) heard += s_fm[c].engine.heard_channels(kFmMask, kFmHeardLevel);
    }
    s_heard = heard;
}

// Ответ на чтение #FFFD - с чистого листа. AY-3-8910 недоступные разряды
// регистров читает нулями, YM2149 и YM2203 - как записаны.
// Раскладка каналов: ACB - A слева, B справа, C пополам; ABC - B пополам;
// моно - каждый на две трети.
void set_stereo(uint8_t stereo) {
    static constexpr int32_t kLayout[3][2][3] = {
        {{kGainUnityQ8, 0, kGainUnityQ8 / 2}, {0, kGainUnityQ8, kGainUnityQ8 / 2}},
        {{kGainUnityQ8, kGainUnityQ8 / 2, 0}, {0, kGainUnityQ8 / 2, kGainUnityQ8}},
        {{kGainTwoThirdsQ8, kGainTwoThirdsQ8, kGainTwoThirdsQ8}, {kGainTwoThirdsQ8, kGainTwoThirdsQ8, kGainTwoThirdsQ8}},
    };
    static constexpr const char* kLayoutName[3] = {"ACB", "ABC", "mono"};
    const uint32_t lay                          = stereo < 3u ? stereo : 0u;
    for (uint32_t c = 0; c < AyChip::kChannels; ++c) {
        s_gain_l[c] = kLayout[lay][0][c];
        s_gain_r[c] = kLayout[lay][1][c];
    }
    s_layout_name = kLayoutName[lay];
}

// count чипов в начале арены (прежних хватает - они) и с чистого листа:
// и регистры, и уровни выходов. false - памяти нет.
bool take_units(uint32_t count, soundsinth::memory::Arena& arena) {
    if (s_units < count) {
        Unit* const u = keep_units<Unit>(arena, count, "ay");
        if (u == nullptr) return false;
        s_unit  = u;
        s_units = count;
    }
    for (uint32_t c = 0; c < count; ++c) {
        new (&s_unit[c]) Unit();
    }
    return true;
}

static_assert(kChips * (sizeof(Unit) + sizeof(FmUnit)) <= kKeepAyBytes, "AY and FM units fit their share of the track arena");

// FM-части обоих чипов в начале арены, один раз. false - памяти нет.
bool take_fm(soundsinth::memory::Arena& arena) {
    if (s_fm_store != nullptr) return true;
    FmUnit* const u = keep_units<FmUnit>(arena, kChips, "ay fm");
    if (u == nullptr) return false;
    s_fm_store = u;
    for (uint32_t c = 0; c < kChips; ++c) {
        new (&s_fm_store[c]) FmUnit();
        s_fm_store[c].engine.set_tables(soundsinth::chips::fm_tables());
    }
    return true;
}

// FM с чистого листа, шаг отсчётов чипа к частоте шины.
void start_fm(uint32_t clock_hz) {
    for (uint32_t c = 0; c < kChips; ++c) {
        s_fm[c].engine.reset();
        s_fm[c].used = kFmOne;
        std::fill(std::begin(s_fm[c].cur), std::end(s_fm[c].cur), 0);
    }
    s_fm_span  = static_cast<uint32_t>(((clock_hz * kFmInputMul) << 16) / (kFmPrescale * kSampleRateHz));
    s_fm_recip = static_cast<uint32_t>((uint64_t{1} << 32) / s_fm_span);
}

void port_start(uint8_t mode) {
    for (uint32_t r = 0; r < kAyRegs; ++r) {
        g_ay_port.mask[r] = mode == 1 ? AyChip::reg_mask(r) : 0xff;
    }
    g_ay_port.reset();
    std::fill(std::begin(g_ay_port_page), std::end(g_ay_port_page), 0xffffffffu);
    g_ay_port.mode = mode;
    ay_port_publish();
    devices::hal::z80_port_set_read_page(kAyPort, reinterpret_cast<const uint8_t*>(g_ay_port_page));
}

} // namespace

volatile bool g_ay_live_on = false;
AyPort g_ay_port;
alignas(256) SOUNDSINTH_BSS_SECTION("ay_port_page") uint32_t g_ay_port_page[kAyPortPageWords];

SOUNDSINTH_NOINLINE void SOUNDSINTH_HOT_PATH(ay_port_write)(bool select, uint8_t data) {
    AyPort& p = g_ay_port;
    if (p.mode == 0) return;
    if (select) {
        p.select(data);
    } else {
        p.write(data);
    }
    ay_port_publish();
}

void ay_live_configure(uint8_t mode, uint32_t clock_hz, uint8_t stereo, soundsinth::memory::Arena& arena) {
    g_ay_live_on = false;
    // Чтение #FFFD - машине, пока чипы не заведены.
    devices::hal::z80_port_clear_read(kAyPort);
    g_ay_port.mode = 0;
    s_tick_ratio   = tick_ratio(clock_hz, 8u * kLiveBusHz);
    if (mode == 0) return;
    set_stereo(stereo);
    const bool fm        = mode == 4;
    const uint32_t count = mode >= 3 ? kChips : 1u;
    if (!take_units(count, arena) || (fm && !take_fm(arena))) return;
    s_fm       = fm ? s_fm_store : nullptr;
    s_fm_sound = false;
    if (fm) start_fm(clock_hz);
    s_count = count;
    for (uint32_t c = 0; c < count; ++c) {
        s_unit[c].ay.init(clock_hz, mode >= 2, kSampleRateHz);
    }
    s_ts            = mode >= 3;
    s_chip          = 0;
    s_pair          = false;
    s_time.anchored = false;
    s_reg_ok[0]     = false;
    s_reg_ok[1]     = false;
    s_tap.tail      = tap_head();
    port_start(mode);
    // Флаг - последним и после барьера: рендер видит его только с готовым
    // состоянием (configure зовётся и под работающим рендером, по концу
    // VGM).
    std::atomic_thread_fence(std::memory_order_release);
    g_ay_live_on                              = true;
    static constexpr const char* kChipName[5] = {"", "AY-3-8910", "YM2149", "TurboSound 2x YM2149", "TurboSound FM 2x YM2203"};
    debug_logf("ay: live %s at %" PRIu32 " Hz, %s, delay %u ms\n", kChipName[mode < 5u ? mode : 0u], clock_hz, s_layout_name,
               static_cast<unsigned>(kLiveDelayMs));
}

void ay_live_machine_reset() {
    g_ay_port.reset();
    ay_port_publish();
    s_reset.request();
}

soundsinth::audio::SoundSource* ay_live_source() {
    s_source.self       = nullptr;
    s_source.render_add = &render_add;
    return &s_source;
}

uint32_t ay_live_heard() {
    return g_ay_live_on ? s_heard : 0u;
}

void ay_live_log_stats() {
    if (!g_ay_live_on) return;
    debug_logf("ay: live writes %" PRIu32 ", lost %" PRIu32 ", late %" PRIu32 ", turbosound selects %" PRIu32 ", resets %" PRIu32 "\n", s_writes, s_tap.lost,
               s_late, s_ts_selects, s_reset.count);
}

} // namespace machine::live
