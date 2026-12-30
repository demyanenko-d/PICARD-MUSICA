// SPDX-License-Identifier: MIT
#include "core/chiptune/chiptune_emu.h"

#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstring>
#include <new>

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "core/memory/arena.h"
#include "core/memory/psram_store.h"
#include "core/chiptune/ay_tables.h"
#include "core/chiptune/ayemul.h"
#include "core/chiptune/etracker.h"
#include "core/chiptune/kss.h"
#include "core/chiptune/nsf.h"
#include "core/chiptune/sap.h"
#include "core/chiptune/sid.h"
#include "core/chiptune/sndh.h"
#include "core/chiptune/ym_fx.h"

namespace soundsinth::chiptune::detail {

static_assert(Sap::kTextBytes == kTextBytes && Sndh::kTextBytes == kTextBytes && Nsf::kTextBytes == kTextBytes && Sid::kTextBytes == kTextBytes,
              "one text length for every format");

namespace {

using namespace vgm::fmt;

// Приёмы на AY/YM по смене регистров за секунду. Громкость канала чаще
// kFast раз в секунду - таймер помимо PLAY (тот пишет 50-200 раз): значение
// чередуется через одно (v[n] == v[n-2]) - SID, прямоугольник громкостью;
// иначе - цифра. R13 чаще kFast - sync-buzzer, микшер R7 - SID. У POKEY (SAP):
// громкость в режиме "только громкость" чаще kFast - цифра, перепады
// динамика GTIA чаще kSpeakerMin - динамик.
struct Tricks {
    static constexpr uint32_t kFast       = 400;
    static constexpr uint32_t kSpeakerMin = 100;
    // Счётчики записей: громкость A, B, C, R13, R7; POKEY: AUDC "только
    // громкость", динамик.
    enum : uint32_t { kVolA = 0, kEnvShape = 3, kMixer = 4, kPokeyVol = 5, kSpeaker = 6, kCounters };
    uint32_t count[kCounters] = {};
    uint32_t swing[3]         = {}; // смен громкости, вернувших значение через одно
    uint8_t last2[3]          = {}; // громкость канала две записи назад
    uint8_t last1[3]          = {}; // и одну
    uint32_t window           = 0;  // отсчётов в секунде
    std::atomic<uint32_t> found{0};

    // Без встраивания: одна копия в горячей секции на оба приёмника записей
    // (.ay и KSS/SAP/SNDH).
    SOUNDSINTH_NOINLINE SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    void write(uint8_t reg, uint8_t val) {
        reg &= 0x0fu;
        if (reg >= kAyRegVolumeA && reg < kAyRegVolumeA + 3u) {
            const uint32_t c  = reg - kAyRegVolumeA;
            swing[c]         += val == last2[c] ? 1u : 0u;
            last2[c]          = last1[c];
            last1[c]          = val;
            ++count[kVolA + c];
        } else if (reg == kAyRegEnvShape || reg == kAyRegMixer) {
            ++count[reg == kAyRegEnvShape ? kEnvShape : kMixer];
        }
    }
    // Запись POKEY журнала SAP: AUDC 1-4 (нечётные 1-7), динамик - регистр 10.
    void pokey(uint8_t reg, uint8_t val) {
        reg &= 0x0fu;
        if (reg == 10) {
            ++count[kSpeaker];
        } else if (reg < 8 && (reg & 1u) != 0 && (val & 0x10u) != 0) {
            ++count[kPokeyVol];
        }
    }
    // Раз в кадр - во флеше.
    SOUNDSINTH_NOINLINE void advance(uint32_t samples) {
        window += samples;
        if (window < vgm::kRate) return;
        window       -= vgm::kRate;
        uint32_t got  = 0;
        for (uint32_t c = 0; c < 3; ++c) {
            if (count[kVolA + c] >= kFast) got |= swing[c] * 2u > count[kVolA + c] ? kTrickSid : kTrickDigi;
        }
        if (count[kEnvShape] >= kFast) got |= kTrickBuzzer;
        if (count[kMixer] >= kFast) got |= kTrickSid;
        if (count[kPokeyVol] >= kFast) got |= kTrickDigi;
        if (count[kSpeaker] >= kSpeakerMin) got |= kTrickSpeaker;
        if (got != 0) found.fetch_or(got, std::memory_order_relaxed);
        for (uint32_t& n : count) {
            n = 0;
        }
        for (uint32_t& n : swing) {
            n = 0;
        }
    }
};

// Вторая машина .ay Dual Core. Обе исполняют кадр по очереди: записи первой
// копятся в events, записи второй ложатся в журнал вперемежку с ними по
// времени.
struct AyDual {
    // Куда идут записи AY и бипера машины: номер чипа приёмника ay_write.
    static constexpr uint8_t kNone    = 0xff;
    static constexpr uint32_t kEvents = 5000; // записей первой за кадр: у цифры по замеру до 700
    struct Event {
        uint16_t sample;
        uint16_t chip_phase;
        uint8_t reg;
        uint8_t val;
    };
    AyEmul ay;
    Event* events      = nullptr;
    uint32_t count     = 0;
    uint32_t next      = 0;
    uint8_t ay_to[2]   = {0, kNone};
    uint8_t beep_to[2] = {2, kNone};

    // Номер чипа и фаза записи машины part; kNone - запись не звучит.
    uint32_t route(uint32_t part, uint32_t chip_phase) const {
        const uint32_t chip = chip_phase & 0xffu;
        const uint8_t to    = chip == 2 ? beep_to[part] : chip == 0 ? ay_to[part] : kNone;
        return (chip_phase & ~0xffu) | to;
    }
};

// Поток .ay, KSS, SAP и SNDH: процессор исполняется по ходу игры, кадр
// машины - кусок журнала в буфере подачи плеера VGM. Живёт в арене трека.
struct EmuStream {
    static constexpr uint32_t kFeedBytes   = 32u * 1024u;
    static constexpr uint32_t kReportEvery = 500; // кадров между строками замера

    Machine machine = Machine::Ay;
    // Эмулятор машины machine - живёт только он; строит его open_emulator.
    // Арена не разрушает объекты, деструктор не нужен.
    union {
        AyEmul ay;
        Kss ks;
        Sap sp;
        Sndh sn;
        YmFx ym;
        Nsf ns;
        Sid sd;
    };
    EmuStream() {}
    uint8_t prev[3][kSaaRegs] = {}; // AY, SAA и второй AY: записанное, для записи изменений
    uint32_t frame            = 0;
    uint32_t frames           = 0;
    uint32_t fade             = 0;       // кадров затухания внутри frames; 0 - плеер считает сам
    uint8_t* mem              = nullptr; // NSF: память машины
    AyDual* dual              = nullptr; // .ay Dual Core: вторая машина
    // Кусок кадра: куда, сколько занято, предел, отсчёт последней записи.
    uint8_t* out = nullptr;
    uint32_t at  = 0;
    uint32_t cap = 0;
    uint32_t now = 0;
    // Замер: время процессора и приёмника за кадр; записей, не влезших в кусок.
    uint32_t busy_us  = 0;
    uint32_t worst_us = 0;
    uint32_t dropped  = 0;
    Tricks tricks;

    // Место под запись n байт с худшей паузой перед ней и резервом
    // закрывающей паузы кадра: иначе запись отбрасывается целиком, и время
    // кадра не теряется.
    bool room(uint32_t n) {
        if (at + 3u + n + 3u <= cap) return true;
        ++dropped;
        return false;
    }

    // Команда целиком или ничего: обрывок сломал бы журнал.
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    void put(const uint8_t* b, uint32_t n) {
        if (at + n > cap) return;
        // Команда - до 5 байт: побайтно дешевле вызова memcpy.
        for (uint32_t k = 0; k < n; ++k) {
            out[at + k] = b[k];
        }
        at += n;
    }
    // Пауза до отсчёта s кадра.
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    void wait_to(uint32_t s) {
        if (s <= now) return;
        const uint32_t n = s - now;
        now              = s;
        // Место есть (room обещает его до вызова) - прямо в журнал.
        if (at + kWaitMaxBytes <= cap) {
            at += encode_wait(out + at, n);
            return;
        }
        uint8_t b[kWaitMaxBytes];
        put(b, encode_wait(b, n));
    }
    // .ay: повтор значения не пишется, кроме R13 AY и огибающих и сброса SAA;
    // бипер - переключение: фаза (reg) и уровень (val). Чип 3 - второй AY, 4 -
    // второй бипер.
    // Окно Z80: приёмник AySink есть только у трека .ay.
    SOUNDSINTH_HOT_SWAP("z80.ay")
    static void ay_write(void* self, uint32_t sample, uint32_t chip_phase, uint8_t reg, uint8_t val) {
        auto& e              = *static_cast<EmuStream*>(self);
        const uint32_t chip  = chip_phase & 0xffu;
        const uint32_t phase = chip_phase >> 8;
        if (chip == 2 || chip == 4) {
            if (!e.room(2)) return;
            e.wait_to(sample);
            const uint8_t b[2] = {kCmdBeeper, static_cast<uint8_t>((chip == 4 ? kSecondChip : 0u) | (val != 0 ? kBeeperHigh : 0u) | reg)};
            e.put(b, sizeof(b));
            return;
        }
        const bool ay     = chip != 1;
        const uint32_t at = chip == 3 ? 2u : chip;
        if (ay) val &= chips::AyChip::reg_mask(reg);
        const uint8_t slot = reg & (kSaaRegs - 1u); // у SAA разряды 5-6 - вид команды
        const bool always  = ay ? reg == 13 : slot >= 0x18;
        if ((!always && val == e.prev[at][slot]) || !e.room(4)) return;
        e.prev[at][slot] = val;
        if (ay) e.tricks.write(reg, val);
        e.wait_to(sample);
        const auto r = static_cast<uint8_t>(chip == 3 ? reg | kSecondChip : reg);
        if (ay && phase != 0 && vgm::fmt::ay_level_reg(reg)) {
            const uint8_t b[4] = {vgm::fmt::kCmdAyPhase, r, val, static_cast<uint8_t>(phase)};
            e.put(b, 4);
            return;
        }
        const uint8_t b[3] = {ay ? kCmdAy : kCmdSaa, r, val};
        e.put(b, 3);
    }
    // Записи первой машины до отсчёта sample включительно - в журнал.
    void dual_flush(uint32_t sample) {
        AyDual& d = *dual;
        for (; d.next < d.count && d.events[d.next].sample <= sample; ++d.next) {
            const AyDual::Event& v = d.events[d.next];
            ay_write(this, v.sample, v.chip_phase, v.reg, v.val);
        }
    }
    SOUNDSINTH_NOINLINE void dual_frame() {
        AyDual& d = *dual;
        d.count = d.next = 0;
        ay.frame(AySink{this, [](void* self, uint32_t sample, uint32_t chip_phase, uint8_t reg, uint8_t val) {
                            auto& e           = *static_cast<EmuStream*>(self);
                            AyDual& q         = *e.dual;
                            const uint32_t to = q.route(0, chip_phase);
                            if ((to & 0xffu) == AyDual::kNone) return;
                            if (q.count >= AyDual::kEvents) {
                                ++e.dropped;
                                return;
                            }
                            q.events[q.count++] = {static_cast<uint16_t>(sample), static_cast<uint16_t>(to), reg, val};
                        }});
        d.ay.frame(AySink{this, [](void* self, uint32_t sample, uint32_t chip_phase, uint8_t reg, uint8_t val) {
                              auto& e           = *static_cast<EmuStream*>(self);
                              const uint32_t to = e.dual->route(1, chip_phase);
                              if ((to & 0xffu) == AyDual::kNone) return;
                              e.dual_flush(sample);
                              ay_write(self, sample, to, reg, val);
                          }});
        dual_flush(UINT32_MAX);
    }
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    static void log_write(void* self, uint32_t sample, const uint8_t* bytes, uint32_t n) {
        auto& e = *static_cast<EmuStream*>(self);
        if (!e.room(n)) return;
        if (bytes[0] == kCmdAy || bytes[0] == vgm::fmt::kCmdAyPhase) {
            e.tricks.write(bytes[1], bytes[2]);
        } else if (bytes[0] == kCmdPokey) {
            e.tricks.pokey(bytes[1], bytes[2]);
        }
        e.wait_to(sample);
        e.put(bytes, n);
    }
    // Подача: кадр машины в buf; после последнего кадра - 0.
    SOUNDSINTH_HOT_PATH_ATTR("z80_feed")
    static uint32_t fill_frame(void* self, uint8_t* buf, uint32_t room, uint32_t* samples) {
        auto& e = *static_cast<EmuStream*>(self);
        if (e.frame >= e.frames) {
            *samples = 0;
            return 0;
        }
        e.out = buf;
        e.at  = 0;
        e.cap = room;
        e.now = 0;
#if PICO_ON_DEVICE
        const uint32_t t0 = platform::mono_us();
#endif
        // Период кадра SAP, SNDH и .ay Пентагона - не целое число отсчётов:
        // дробь копит эмулятор.
        // Сравнения, не switch: таблица переходов длиннее в SRAM; приёмник
        // записей KSS, SAP и SNDH один.
        uint32_t period = 0;
        bool whole      = true; // SID отдаёт кадр частями
        if (e.machine == Machine::Ay) {
            period = e.ay.period_samples();
            if (e.dual != nullptr) {
                e.dual_frame();
            } else {
                e.ay.frame(AySink{&e, &EmuStream::ay_write});
            }
        } else {
            const CmdSink sink{&e, &EmuStream::log_write};
            if (e.machine == Machine::Kss) {
                period = e.ks.period_samples();
                e.ks.frame(sink);
            } else if (e.machine == Machine::Sap) {
                period = e.sp.period_samples();
                e.sp.frame(sink);
            } else if (e.machine == Machine::Nsf) {
                period = e.ns.period_samples();
                e.ns.frame(sink);
            } else if (e.machine == Machine::Sid) {
                period = e.sd.part(sink);
                whole  = e.sd.whole();
                if (e.sd.over()) e.frame = e.frames;
            } else if (e.machine == Machine::Ym) {
                e.ym.frame(sink);
                period = e.ym.period_samples();
            } else {
                period = e.sn.period_samples();
                e.sn.frame(sink);
            }
        }
        e.wait_to(period);
        e.tricks.advance(period);
        if (whole) ++e.frame;
#if PICO_ON_DEVICE
        // Замер на плате: время кадра процессора со всеми записями.
        const uint32_t dt  = platform::mono_us() - t0;
        e.busy_us         += dt;
        e.worst_us         = dt > e.worst_us ? dt : e.worst_us;
        if (whole && e.frame % kReportEvery == 0) {
            debug_logf("emu: cpu %" PRIu32 " us per frame, longest run %" PRIu32 " us, frame %" PRIu32 ", dropped %" PRIu32 ", tricks %" PRIx32 "\n",
                       e.busy_us / kReportEvery, e.worst_us, e.frame, e.dropped, e.tricks.found.load(std::memory_order_relaxed));
            e.busy_us = e.worst_us = 0;
        }
#endif
        *samples = period;
        return e.at;
    }
};

// Строй нот .ay - машина: отклонение тонов от равномерного строя A = 440 при
// AY 1.75 МГц, среднее по кругу (оборот - 100 центов). Таблицы нот под
// Пентагон (1.75 МГц) дают около 0, под Spectrum 128 (1.7734 МГц) - около
// -23 центов (1200 * log2(1.75 / 1.7734)) и ниже.
// Без libm (errno тянет _impure_data и __sf): log2 фиксированной точкой,
// ноты по 100 корзинам центов, среднее - сдвиг с наибольшей проекцией.
constexpr int16_t kCos100[100] = {
    32767,  32702,  32509,  32187,  31738,  31163,  30466,  29648,  28714,  27666,  26509,  25247,  23886,  22431,  20886,  19260,  17557,
    15786,  13952,  12062,  10126,  8149,   6140,   4107,   2057,   0,      -2057,  -4107,  -6140,  -8149,  -10126, -12062, -13952, -15786,
    -17557, -19260, -20886, -22431, -23886, -25247, -26509, -27666, -28714, -29648, -30466, -31163, -31738, -32187, -32509, -32702, -32767,
    -32702, -32509, -32187, -31738, -31163, -30466, -29648, -28714, -27666, -26509, -25247, -23886, -22431, -20886, -19260, -17557, -15786,
    -13952, -12062, -10126, -8149,  -6140,  -4107,  -2057,  0,      2057,   4107,   6140,   8149,   10126,  12062,  13952,  15786,  17557,
    19260,  20886,  22431,  23886,  25247,  26509,  27666,  28714,  29648,  30466,  31163,  31738,  32187,  32509,  32702,
};
constexpr int64_t kLog2A440 = 521507; // log2(1750000 / 16 / 440), Q16

// log2(v), Q16; v от 1 до 4095.
int64_t log2_q16(uint32_t v) {
    uint32_t msb = 0;
    while ((v >> (msb + 1u)) != 0) {
        ++msb;
    }
    uint64_t m  = static_cast<uint64_t>(v) << (30u - msb); // [1, 2) в Q30
    int64_t out = static_cast<int64_t>(msb) << 16;
    for (int32_t bit = 15; bit >= 0; --bit) {
        m = (m * m) >> 30;
        if (m >= (uint64_t{1} << 31)) {
            m   >>= 1;
            out  |= int64_t{1} << bit;
        }
    }
    return out;
}

struct Tuning {
    uint16_t bins[100] = {};
    uint32_t n         = 0;

    void frame(const uint8_t* r) {
        for (uint32_t c = 0; c < 3; ++c) {
            const uint32_t per = r[2 * c] | (r[2 * c + 1] & 15u) << 8;
            if (((r[7] >> c) & 1u) != 0 || (r[8 + c] & 0x1fu) == 0 || per < 16 || n >= 0xffffu) continue;
            const int64_t cents = (1200 * (kLog2A440 - log2_q16(per)) + 32768) >> 16;
            ++bins[static_cast<uint32_t>((cents % 100 + 100) % 100)];
            ++n;
        }
    }
    // Среднее отклонение в центах (-50..49) и сосредоточенность в тысячных.
    void mean(int32_t& offset, uint32_t& focus) const {
        int64_t best = INT64_MIN;
        uint32_t at  = 0;
        for (uint32_t o = 0; o < 100; ++o) {
            int64_t s = 0;
            for (uint32_t b = 0; b < 100; ++b) {
                s += static_cast<int64_t>(bins[b]) * kCos100[(b + 100u - o) % 100u];
            }
            if (s > best) {
                best = s;
                at   = o;
            }
        }
        offset = at >= 50u ? static_cast<int32_t>(at) - 100 : static_cast<int32_t>(at);
        focus  = n != 0 && best > 0 ? static_cast<uint32_t>(best * 1000 / (static_cast<int64_t>(n) * 32767)) : 0u;
    }
};

// Кадров в секунду эмулируемой машины.
uint32_t emu_rate(const EmuStream& e) {
    switch (e.machine) {
        case Machine::Sndh:
            return e.sn.rate();
        case Machine::Sap:
            return e.sp.rate();
        case Machine::Kss:
            return e.ks.rate();
        case Machine::Ym:
            return e.ym.dump().rate();
        case Machine::Nsf:
            return e.ns.rate();
        case Machine::Sid:
            return e.sd.rate();
        case Machine::Ay:
            break;
    }
    return 50u;
}

// Чипов AY и биперов в журнале .ay. Пара AY - у TurboSound и у Dual Core, где
// слышны оба: у немого второго громкость первого делилась бы зря.
struct AyChips {
    bool ay2, beeper, beeper2;
    explicit AyChips(const Probe& p)
        : ay2(p.dual ? p.part[0].heard && p.part[1].heard : p.part[0].ts)
        , beeper(p.dual || (!p.part[0].saa && !p.part[0].cpc))
        , beeper2(p.dual && p.part[0].beeper && p.part[1].beeper) {}
    // Машина, чей AY - первый в журнале.
    static const AyPart& first(const Probe& p) { return p.part[p.dual && !p.part[0].heard && p.part[1].heard ? 1 : 0]; }
};

uint32_t ay_clock(const AyPart& p) {
    return p.cpc ? 1000000u : p.ay_hz;
}

// Вторая машина Dual Core: своя память Z80, кадр - как у первой.
SOUNDSINTH_COLD const char* open_dual(EmuStream& e, const Probe& p, const uint8_t* file, uint32_t len, memory::TrackMemory& mem) {
    AyDual* const d = memory::arena_new<AyDual>(mem.resident);
    auto* const ram = memory::psram_resident_new<uint8_t>(mem.psram, AyEmul::kMemBytes);
    if (d == nullptr || ram == nullptr) return "no memory for the second machine";
    d->events = memory::psram_resident_new<AyDual::Event>(mem.psram, AyDual::kEvents);
    if (d->events == nullptr) return "no memory for the second machine";
    d->ay.open(file, len, ram, static_cast<int32_t>(p.song + 1u));
    d->ay.set_beeper(!p.part[1].cpc);
    d->ay.set_frame_ticks(e.ay.frame_ticks());
    const AyChips chips(p);
    if (chips.ay2) {
        d->ay_to[1] = 3;
    } else if (&AyChips::first(p) == &p.part[1]) {
        d->ay_to[0] = AyDual::kNone;
        d->ay_to[1] = 0;
    }
    if (chips.beeper2) {
        d->beep_to[1] = 4;
    } else if (!p.part[0].beeper && p.part[1].beeper) {
        d->beep_to[0] = AyDual::kNone;
        d->beep_to[1] = 2;
    }
    e.dual = d;
    return nullptr;
}

// Прогон песни SID вперёд: замолчала - длина известна.
SOUNDSINTH_COLD void sid_length(Sid& sid, Probe& p, util::ServiceFn service, void* user) {
    constexpr uint32_t kScanSecs = 8; // девять из десяти коротких песен HVSC стихают раньше
    const CmdSink sink{nullptr, [](void*, uint32_t, const uint8_t*, uint32_t) {}};
    // Стихла к концу прогона - дождаться решения.
    for (uint32_t i = 0; !sid.over() && (i < kScanSecs * sid.rate() || i > sid.heard_to() + sid.rate()); ++i) {
        if (service != nullptr) service(user);
        sid.frame(sink);
    }
    if (!sid.over()) return;
    p.fade   = 1;
    p.length = sid.heard_to() + sid.rate() / 2u;
}

// Эмулятор заново в постоянной памяти трека; число кадров с затуханием.
// nullptr - открыт, иначе причина отказа.
SOUNDSINTH_COLD const char* open_emulator(EmuStream& e, Probe& p, const uint8_t* file, uint32_t len, memory::TrackMemory& mem, util::ServiceFn service,
                                          void* user) {
    e.machine       = p.machine;
    uint32_t zbytes = p.machine == Machine::Sndh  ? Sndh::ram_need(len)
                      : p.machine == Machine::Sap ? Sap::kMemBytes
                      : p.machine == Machine::Kss ? Kss::kMemBytes
                      : p.machine == Machine::Nsf ? Nsf::kMemBytes
                      : p.machine == Machine::Sid ? Sid::kMemBytes
                      : p.machine == Machine::Ym  ? YmFx::need(file, len)
                                                  : AyEmul::kMemBytes;
    // SNDH - 4 МБ, как у psgplay, если PSRAM хватает; уходят вместе с треком.
    uint8_t* zmem = p.machine == Machine::Sndh ? memory::psram_resident_new<uint8_t>(mem.psram, Sndh::kRamMax) : nullptr;
    if (zmem != nullptr) zbytes = Sndh::kRamMax;
    if (zmem == nullptr) zmem = memory::psram_resident_new<uint8_t>(mem.psram, zbytes);
    // Банки берутся из файла по ходу игры - его копия.
    const bool banks    = p.machine == Machine::Kss || p.machine == Machine::Nsf;
    uint8_t* const copy = banks ? memory::psram_resident_new<uint8_t>(mem.psram, len) : nullptr;
    if (zmem == nullptr || (banks && copy == nullptr)) return "no memory for the emulated machine";
    switch (p.machine) {
        case Machine::Sndh:
            // Окно держит Z80 с начала загрузки; 68000 до этого не исполнялся.
            platform::hot_code_load(platform::HotCode::M68k);
            new (&e.sn) Sndh();
            if (!e.sn.open(file, len, zmem, zbytes, p.song == Probe::kDefaultSong ? 0 : static_cast<int32_t>(p.song) + 1, service, user)) {
                return "the SNDH INIT did not return";
            }
            p.song   = e.sn.sub() - 1u;
            p.length = e.sn.periods();
            copy_text(p.title, sizeof(p.title), e.sn.title());
            copy_text(p.author, sizeof(p.author), e.sn.composer());
            break;
        case Machine::Sap:
            new (&e.sp) Sap();
            if (!e.sp.open(file, len, zmem, static_cast<int32_t>(p.song))) return "the SAP INIT did not return";
            break;
        case Machine::Kss:
            std::memcpy(copy, file, len);
            new (&e.ks) Kss();
            e.ks.open(copy, len, zmem, p.song);
            break;
        case Machine::Nsf:
            std::memcpy(copy, file, len);
            new (&e.ns) Nsf();
            e.ns.open(copy, len, static_cast<int32_t>(p.song));
            e.ns.start(zmem);
            e.mem = zmem;
            break;
        case Machine::Sid:
            new (&e.sd) Sid();
            if (const char* why = e.sd.open(file, len, static_cast<int32_t>(p.song)); why != nullptr) return why;
            platform::hot_code_load(platform::HotCode::Sid);
            e.sd.start(zmem);
            // Длины в файле нет, а рядом с музыкой лежат звуки в пару секунд.
            if (e.sd.songs() > 1 && p.pick_seconds == 0) {
                sid_length(e.sd, p, service, user);
                new (&e.sd) Sid();
                e.sd.open(file, len, static_cast<int32_t>(p.song));
                e.sd.start(zmem);
            }
            break;
        case Machine::Ym: {
            auto* const work = memory::psram_temp_new<Lh5Work>(mem.psram, 1);
            if (work == nullptr) return "no memory for the emulated machine";
            new (&e.ym) YmFx();
            if (!e.ym.open(file, len, zmem, zbytes, *work)) return "the YM file is damaged";
            p.length = e.ym.periods();
            break;
        }
        case Machine::Ay:
            new (&e.ay) AyEmul();
            e.ay.open(file, len, zmem, static_cast<int32_t>(p.song));
            e.ay.set_beeper(!p.part[0].saa && !p.part[0].cpc);
            e.ay.set_frame_ticks(p.part[0].pentagon ? AyEmul::kPentagonTicks : AyEmul::kFrameTicks);
            if (p.dual) {
                if (const char* why = open_dual(e, p, file, len, mem); why != nullptr) return why;
            }
            break;
    }
    // Длина из плейлиста: затухание - за ней, внутри длины трека.
    if (p.pick_seconds != 0) {
        const uint32_t rate = emu_rate(e);
        p.fade              = p.pick_fade != 0 ? p.pick_fade * rate : 1u;
        p.length            = p.pick_seconds * rate + p.fade;
    }
    // FadeLength .ay, плейлист или замолчавшая песня SID - затухание внутри длины, как у ZXTune;
    // иначе своё затухание за концом песни.
    if ((p.machine == Machine::Ay || p.machine == Machine::Sid || p.pick_seconds != 0) && p.fade != 0 && p.fade < p.length) {
        e.frames = p.length;
        e.fade   = p.fade;
    } else {
        e.frames = p.length + kFadeSeconds * emu_rate(e);
    }
    return nullptr;
}

// Дополнительный заголовок: частота второго AY, у пары на разных машинах.
SOUNDSINTH_COLD void second_ay_clock(Writer& w, uint32_t hz) {
    w.le32(kHdrExtra, w.at - kHdrExtra);
    const uint8_t extra[] = {
        12, 0, 0, 0, 8, 0, 0, 0, 0, 0, 0, 0, 1, kChipIdAy, static_cast<uint8_t>(hz), static_cast<uint8_t>(hz >> 8), static_cast<uint8_t>(hz >> 16), 0};
    for (const uint8_t b : extra) {
        w.put(b);
    }
}

// Дополнительный заголовок: VRC7 на 7.3 дБ и 5B на 2.2 дБ громче, чем в
// журнале VGM, - уровни железа против 2A03.
SOUNDSINTH_COLD void nsf_volumes(Writer& w) {
    static constexpr uint8_t kExtra[] = {12, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 2, 0x01, 0, 0x52, 0x82, 0x12, 0, 0x4a, 0x81};
    w.le32(kHdrExtra, w.at - kHdrExtra);
    for (const uint8_t b : kExtra) {
        w.put(b);
    }
}

// Заголовок VGM с тегом и начальными записями: по ним плеер заводит чипы.
SOUNDSINTH_COLD void emu_header(Writer& w, const EmuStream& e, const Probe& p, bool ym) {
    uint8_t* const feed = w.out;
    std::memset(feed, 0, kLogHeader);
    w.at = kLogHeader;
    gd3(w, p.title, p.system, p.author);
    if (e.machine == Machine::Nsf) nsf_volumes(w);
    const AyPart& part = AyChips::first(p);
    const AyChips chips(p);
    if (e.machine == Machine::Ay && p.dual && chips.ay2 && ay_clock(p.part[0]) != ay_clock(p.part[1])) second_ay_clock(w, ay_clock(p.part[1]));
    const uint32_t data = w.at;
    // Начальные записи - состояние чипа после сброса: плеер заводит только
    // чипы, в которые журнал пишет.
    const uint8_t kss_chips = p.kss_chips;
    switch (e.machine) {
        case Machine::Sndh:
        case Machine::Ym:
            w.put3(kCmdAy, 8, 0);
            break;
        case Machine::Nsf:
            w.put3(kCmdNes, 0x15, 0);
            if ((e.ns.chips() & Nsf::kVrc7) != 0) w.put3(kCmdOpll, 0x0e, 0);
            if ((e.ns.chips() & Nsf::k5b) != 0) w.put3(kCmdAy, 8, 0);
            if ((e.ns.chips() & Nsf::kCart) != 0) w.put3(kCmdNesCart, chips::NesCart::kRegN163Level, e.ns.n163_level());
            break;
        case Machine::Sid:
            w.put3(kCmdSid, 0x18, 0);
            w.put(0);
            break;
        case Machine::Sap:
            w.put3(kCmdPokey, 0x08, 0);
            if (e.sp.stereo()) w.put3(kCmdPokey, kSecondChip | 0x08u, 0);
            break;
        case Machine::Kss:
            if ((kss_chips & Kss::kAy) != 0) w.put3(kCmdAy, 8, 0);
            if ((kss_chips & Kss::kScc) != 0) {
                w.put3(kCmdScc, 2, 0);
                w.put(0);
            }
            if ((kss_chips & Kss::kOpll) != 0) w.put3(kCmdOpll, 0x0e, 0);
            if ((kss_chips & Kss::kY8950) != 0) w.put3(kCmdY8950, 0xb0, 0);
            if ((kss_chips & Kss::kSn) != 0) {
                w.put(kCmdSn);
                w.put(0x9f);
            }
            break;
        case Machine::Ay:
            if (part.ay) w.put3(kCmdAy, 8, 0);
            if (chips.ay2) w.put3(kCmdAy, kSecondChip | 8u, 0);
            if (part.saa) w.put3(kCmdSaa, 0x1c, 0);
            break;
    }
    uint32_t samples = 0;
    switch (e.machine) {
        case Machine::Sndh:
            samples = static_cast<uint32_t>(static_cast<uint64_t>(e.frames) * e.sn.period_cycles() * vgm::kRate / Sndh::kCpuHz);
            break;
        case Machine::Sap:
            samples = static_cast<uint32_t>(static_cast<uint64_t>(e.frames) * e.sp.period_cycles() * vgm::kRate / e.sp.clock());
            break;
        case Machine::Kss:
            samples = e.frames * e.ks.period_samples();
            break;
        case Machine::Nsf:
            samples = static_cast<uint32_t>(static_cast<uint64_t>(e.frames) * e.ns.period_cycles() * vgm::kRate / e.ns.clock());
            break;
        case Machine::Sid:
            samples = static_cast<uint32_t>(static_cast<uint64_t>(e.frames) * e.sd.period_cycles() * vgm::kRate / e.sd.clock());
            break;
        case Machine::Ym:
            samples = static_cast<uint32_t>(static_cast<uint64_t>(e.frames) * vgm::kRate / e.ym.dump().rate());
            break;
        case Machine::Ay:
            samples = static_cast<uint32_t>(static_cast<uint64_t>(e.frames) * e.ay.frame_ticks() * AyEmul::kSampleMul / AyEmul::kSampleDiv);
            break;
    }
    vgm_header(w, kLogHeader, data, samples, emu_rate(e), false);
    if (e.fade != 0 && e.machine == Machine::Ay) {
        w.le32(kHdrTrackFade, static_cast<uint32_t>(static_cast<uint64_t>(e.fade) * e.ay.frame_ticks() * AyEmul::kSampleMul / AyEmul::kSampleDiv));
    } else if (e.fade != 0 && e.machine == Machine::Kss) {
        w.le32(kHdrTrackFade, e.fade * e.ks.period_samples());
    } else if (e.fade != 0 && e.machine == Machine::Sid) {
        w.le32(kHdrTrackFade, static_cast<uint32_t>(static_cast<uint64_t>(e.fade) * e.sd.period_cycles() * vgm::kRate / e.sd.clock()));
    }
    switch (e.machine) {
        case Machine::Sndh:
            w.le32(kHdrAyClock, Sndh::kYmHz);
            feed[kHdrAyType]  = kAyTypeYm2149;
            feed[kHdrAyFlags] = kAyFlagLegacy | kAyFlagSingle; // каналы ST соединены на 1 кОм
            // DMA STE: такт звука 8010613 / 4.
            w.le32(kHdrSteDmaClock, Sndh::kYmHz | kStandby);
            break;
        case Machine::Nsf:
            w.le32(kHdrNesClock, e.ns.clock() | ((e.ns.chips() & Nsf::kFds) != 0 ? kClockBit31 : 0u));
            if ((e.ns.chips() & Nsf::kVrc7) != 0) w.le32(kHdrOpllClock, 3579545u | kClockBit31);
            if ((e.ns.chips() & Nsf::k5b) != 0) w.le32(kHdrAyClock, 1789773);
            if ((e.ns.chips() & Nsf::kCart) != 0) w.le32(kHdrNesCartClock, e.ns.clock());
            feed[kHdrNesCartChips] = e.ns.chips() & Nsf::kCart;
            feed[kHdrAyType]       = kAyTypeYm2149;
            feed[kHdrAyFlags]      = kAyFlagLegacy | kAyFlagPin26;
            break;
        case Machine::Sid:
            w.le32(kHdrSidClock, e.sd.clock());
            feed[kHdrSidKind] = static_cast<uint8_t>((e.sd.chips() - 1u) | e.sd.old_chips() << 2);
            break;
        case Machine::Ym:
            w.le32(kHdrAyClock, e.ym.dump().clock());
            feed[kHdrAyType]  = e.ym.dump().chip_type() == Dump::ChipType::Ym || ym ? kAyTypeYm2149 : kAyTypeAy8910;
            feed[kHdrAyFlags] = kAyFlagLegacy;
            break;
        case Machine::Sap:
            // POKEY точной модели; разряд 31 - пара по сторонам.
            w.le32(kHdrPokeyHwClock, e.sp.clock() | (e.sp.stereo() ? kClockDual | kClockBit31 : 0u));
            break;
        case Machine::Kss:
            // Частоты MSX и Sega: Z80 3579545 Гц, AY и SCC - половина.
            if ((kss_chips & Kss::kAy) != 0) w.le32(kHdrAyClock, 1789772);
            if ((kss_chips & Kss::kScc) != 0) w.le32(kHdrSccClock, 1789772);
            if ((kss_chips & Kss::kOpll) != 0) w.le32(kHdrOpllClock, 3579545);
            if ((kss_chips & Kss::kY8950) != 0) w.le32(kHdrY8950Clock, 3579545);
            if ((kss_chips & Kss::kSn) != 0) {
                w.le32(kHdrSnClock, 3579545);
                feed[kHdrSnFeedback] = 0x09; // обратная связь и ширина регистра шума Sega
                feed[kHdrSnWidth]    = 16;
            }
            break;
        case Machine::Ay:
            // AY у CPC - 1 МГц; бипер ZX - отдельный чип с kStandby:
            // порт мог молчать в пробном прогоне. TurboSound - пара AY.
            if (part.ay) w.le32(kHdrAyClock, ay_clock(part) | (chips.ay2 ? kClockDual : 0u));
            // Частота Z80: в телеметрии рядом с именем.
            if (chips.beeper) w.le32(kHdrBeeperClock, 3500000u | kStandby | (chips.beeper2 ? kClockDual : 0u));
            if (part.saa) w.le32(kHdrSaaClock, kSaaClockHz);
            feed[kHdrAyType]  = ym ? kAyTypeYm2149 : kAyTypeAy8910;
            feed[kHdrAyFlags] = kAyFlagLegacy;
            break;
    }
}

constexpr uint32_t kProbeFrames = 150;

} // namespace

SOUNDSINTH_COLD void probe_ay(AyEmul& ay, AyPart& p, util::ServiceFn service, void* user) {
    constexpr uint32_t kTuneFrames       = 1500; // 30 с
    constexpr uint32_t kTuneNotes        = 300;
    static constexpr uint32_t kBeeperMin = 16;  // переключений меньше - не бипер, а щелчки
    constexpr uint32_t kTuneMin          = 30;  // нот меньше - строй не решает
    constexpr uint32_t kTuneFocus        = 495; // тысячных: разброс шире - таблица не равномерная
    // Таблицы нот при 1.75 МГц: SoundTracker, PT2, ASC, PT3 "ST" - около -25
    // центов (под 1.7734 МГц), PT3.4 ASM - около 0 (Пентагон); основная и
    // "Real" PT3 - около +29, ни под одну машину. По коллекции .ay: -38..-22 и 0.
    constexpr int32_t kTuneNear    = 8;   // Пентагон: |отклонение| не больше
    constexpr int32_t kTune128     = -27; // середина окна 128K
    constexpr int32_t kTune128Near = 10;
    const AySink sink{nullptr, [](void*, uint32_t, uint32_t, uint8_t, uint8_t) {}};
    Tuning tuning;
    // Строй - дольше пробы, пока не наберётся нот: вступление бывает тихим.
    // Не нужен он у SAA и CPC и у бипера без нот AY - там проба кончается на
    // kProbeFrames: кадр бипера считается до 4 мс.
    auto beeper_only = [&ay, &tuning] { return ay.beeper_toggles() >= kBeeperMin && tuning.n == 0; };
    auto tune_needed = [&ay, &beeper_only] { return !ay.saa_used() && !ay.cpc() && !beeper_only(); };
    for (uint32_t i = 0; i < kProbeFrames || (i < kTuneFrames && tuning.n < kTuneNotes && tune_needed()); ++i) {
        if (service != nullptr) service(user);
        ay.frame(sink);
        tuning.frame(ay.regs(0));
        const uint8_t* const r  = ay.regs(0) + kAyRegVolumeA;
        p.heard                |= ((r[0] | r[1] | r[2]) & 0x1fu) != 0;
    }
    p.beeper = ay.beeper_toggles() >= kBeeperMin;
    p.saa    = ay.saa_used();
    p.ts     = ay.ts_used();
    p.ay     = ay.ay_used() || p.beeper || !p.saa;
    p.cpc    = ay.cpc();
    p.length = ay.length();
    p.fade   = ay.fade();
    // ZX: машина по строю нот; неясный строй - 1.75 МГц и 50 Гц.
    int32_t off    = 0;
    uint32_t focus = 0;
    tuning.mean(off, focus);
    if (!p.saa && !p.cpc && tuning.n >= kTuneMin && focus >= kTuneFocus) {
        if (off >= -kTuneNear && off <= kTuneNear) {
            p.pentagon = true;
        } else if (off >= kTune128 - kTune128Near && off <= kTune128 + kTune128Near) {
            p.ay_hz = chips::kZx128AyHz;
        }
    } else if (beeper_only() && p.heard) {
        p.ay_hz = chips::kZx128AyHz; // бипер и ударные AY вместе - Spectrum 128
    }
}

SOUNDSINTH_COLD void describe_ay(Probe& p) {
    AyPart& a = p.part[0];
    AyPart& b = p.part[1];
    p.length  = a.length;
    p.fade    = a.fade;
    if (p.dual) {
        // Длина - большая: короткая половина играет дальше. Кадр у машин
        // общий: Пентагона - только когда другая не против.
        p.length   = std::max(a.length, b.length);
        p.fade     = std::max(a.fade, b.fade);
        a.pentagon = (a.pentagon || !a.heard) && (b.pentagon || !b.heard) && (a.pentagon || b.pentagon) && !a.cpc && !b.cpc;
        p.system   = a.cpc != b.cpc ? "Amstrad CPC + ZX Spectrum" : a.cpc ? "2 x Amstrad CPC" : "2 x ZX Spectrum";
        return;
    }
    p.system = a.saa ? "SAM Coupe" : a.cpc ? "Amstrad CPC" : a.pentagon ? "Pentagon" : a.ay_hz == chips::kZx128AyHz ? "ZX Spectrum 128" : p.system;
}

SOUNDSINTH_COLD void probe_kss(Kss& kss, Probe& p, util::ServiceFn service, void* user) {
    p.length = kss.frames();
    // Песню выбрал подбор: его снимок после тех же кадров с открытия.
    if (kss.probed(p.kss_chips)) return;
    static_assert(Kss::kProbeFrames == kProbeFrames, "the song pick snapshot is taken at the probe length");
    const CmdSink sink{nullptr, [](void*, uint32_t, const uint8_t*, uint32_t) {}};
    for (uint32_t i = 0; i < kProbeFrames; ++i) {
        if (service != nullptr) service(user);
        kss.frame(sink);
    }
    p.kss_chips = static_cast<uint8_t>(kss.chips() | kss.flagged());
}

// После пробы и scratch_leave: эмулятор в постоянной памяти трека,
// заголовок журнала и плеер с подачей.
SOUNDSINTH_COLD bool load_emulated(Probe& p, const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out,
                                   const char** error, util::ServiceFn service, void* user) {
    EmuStream* const e = memory::arena_new<EmuStream>(mem.resident);
    if (e == nullptr) return fail(error, "no memory for the emulated machine");
    if (const char* why = open_emulator(*e, p, file, len, mem, service, user); why != nullptr) return fail(error, why);
    uint8_t* const feed = memory::psram_resident_new<uint8_t>(mem.psram, EmuStream::kFeedBytes);
    if (feed == nullptr) return fail(error, "no memory for the emulated machine");
    Writer w;
    w.out = feed;
    w.cap = EmuStream::kFeedBytes;
    emu_header(w, *e, p, ym);
    // Память чипов (ОЗУ сэмплов Y8950 у KSS с MSX-AUDIO) - по заголовку,
    // до заморозки данных трека.
    vgm::Info info;
    size_t ram_bytes = vgm::parse(feed, w.at, info) ? vgm::Player::ram_need(info) : 0u;
    uint8_t* ram     = ram_bytes != 0 ? memory::psram_resident_new<uint8_t>(mem.psram, static_cast<uint32_t>(ram_bytes)) : nullptr;
    if (ram_bytes != 0 && ram == nullptr) return fail(error, "no PSRAM for the sample memory of the module chips");
    if (p.machine == Machine::Nsf) {
        ram       = e->mem;
        ram_bytes = Nsf::kMemBytes;
    }
    // Файл больше не нужен: временное уходит вместе с хвостом блока.
    memory::psram_freeze_track_data(mem.psram);
    const uint8_t ay_layout = p.machine == Machine::Sndh || p.machine == Machine::Nsf ? 2 : layout; // YM у ST и 5B - моно
    if (const char* why = make_player(out, feed, w.at, EmuStream::kFeedBytes, vgm::Feed{e, &EmuStream::fill_frame}, ay_layout, mem, ram, ram_bytes);
        why != nullptr) {
        return fail(error, why);
    }
    out.frames    = e->frames;
    out.log_bytes = EmuStream::kFeedBytes;
    out.tricks    = &e->tricks.found;
    // Частота кадров с сотыми: у Пентагона 48.83, у SAP - по строкам кадра.
    out.frame_centi_hz = p.part[0].pentagon ? (3500000u * 100u + AyEmul::kPentagonTicks / 2u) / AyEmul::kPentagonTicks
                         : p.machine == Machine::Sap
                             ? static_cast<uint32_t>((static_cast<uint64_t>(e->sp.clock()) * 100u + e->sp.period_cycles() / 2u) / e->sp.period_cycles())
                             : emu_rate(*e) * 100u;
    return true;
}

} // namespace soundsinth::chiptune::detail
