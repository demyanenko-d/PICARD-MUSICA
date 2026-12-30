// SPDX-License-Identifier: MIT
#include "core/chiptune/chiptune_track.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <new>
#include <type_traits>

#include "platform/compiler.h"
#include "platform/log.h"
#include "core/chips/ay_chip.h"
#include "core/memory/arena.h"
#include "core/memory/psram_store.h"
#include "core/chiptune/asc.h"
#include "core/chiptune/ayemul.h"
#include "core/chiptune/chiptune_emu.h"
#include "core/chiptune/dump.h"
#include "core/chiptune/etracker.h"
#include "core/chiptune/ftc.h"
#include "core/chiptune/gtr.h"
#include "core/chiptune/ice.h"
#include "core/chiptune/kss.h"
#include "core/chiptune/mtc.h"
#include "core/chiptune/nsf.h"
#include "core/chiptune/sid.h"
#include "core/chiptune/opl_track.h"
#include "core/chiptune/psc.h"
#include "core/chiptune/psm.h"
#include "core/chiptune/pt1.h"
#include "core/chiptune/pt2.h"
#include "core/chiptune/pt3.h"
#include "core/chiptune/s98.h"
#include "core/chiptune/sap.h"
#include "core/chiptune/sndh.h"
#include "core/chiptune/sqt.h"
#include "core/chiptune/stc.h"
#include "core/chiptune/stp.h"
#include "core/chiptune/tfe.h"
#include "core/chiptune/tfm.h"
#include "core/chiptune/unpack.h"
#include "core/vgm/vgm_format.h"
#include "core/vgm/vgm_track.h"

namespace soundsinth::chiptune {

using namespace detail;

namespace {

// Перевод в журнал отдаёт время обслуживанию раз в столько кадров.
constexpr uint32_t kServiceEveryFrames = 256;
// Шина при поиске модуля в файле - раз на столько смещений (степень двойки).
constexpr uint32_t kSearchServeEvery = 512;
constexpr uint32_t kMaxEmptyBlocks   = 64; // распакованных блоков без модуля в поиске
static_assert(Kss::kNtscSamples == vgm::kRate / 60 && Kss::kPalSamples == vgm::kRate / 50, "KSS frame in samples");

using namespace vgm::fmt;
constexpr uint32_t kOpnClockHz = 3500000; // TurboSound FM
constexpr uint8_t kThreeAyGain = 28;      // байт 0x7C: 2^(28/32), чип громок, как в паре AY
// Регистры SAA1099, которые пишет E-Tracker; 0x1C - включение звука.
constexpr uint8_t kSaaWritten[] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x08, 0x09, 0x0a, 0x0b, 0x0c,
                                   0x0d, 0x10, 0x11, 0x12, 0x14, 0x15, 0x16, 0x18, 0x19, 0x1c};
constexpr uint8_t kSaaEnv0      = 0x18; // огибающие SAA: пишутся каждый кадр
constexpr uint8_t kSaaEnv1      = 0x19;

// Подвал пары 02TS; пара PT3 - до 65534 байт перед ним.
constexpr uint32_t kTailBytes = 16;
constexpr uint32_t kTsFileMax = kTailBytes + 65534u;

// Подвал: метки с '!', длины модулей; стоит сразу за вторым модулем.
// false - подвала нет.
bool ts_footer(const uint8_t* tail, uint32_t size, uint32_t& s1, uint32_t& s2) {
    if (size < kTailBytes || std::memcmp(tail + 12, "02TS", 4) != 0) return false;
    auto id = [](const uint8_t* p) { return p[0] < 0x80 && p[1] < 0x80 && p[2] < 0x80 && p[3] == '!'; };
    if (!id(tail) || !id(tail + 6) || tail[5] > 0x7f || tail[11] > 0x7f) return false;
    s1                = static_cast<uint32_t>(tail[4] | tail[5] << 8);
    s2                = static_cast<uint32_t>(tail[10] | tail[11] << 8);
    const uint32_t at = size - kTailBytes;
    return at == s1 + s2 && at >= 256u && size <= kTsFileMax;
}

// Пара TurboSound двумя файлами TR-DOS (X1 и X2 подряд, Ugly Player отдаёт
// X1 до конца X2): второй модуль PT3 с границы сектора, у половин одно
// непустое название, число позиций и петля. false - второго модуля нет.
bool ts_split(const uint8_t* file, uint32_t size, uint32_t& s1) {
    constexpr uint32_t kTitle = 0x1e, kTitleBytes = 32, kPositions = 0x65, kPositionList = 0xc9;
    for (uint32_t at = 256; at + kPositionList < size; at += 256) {
        const uint8_t* b = file + at;
        if (std::memcmp(b, "ProTracker 3.", 13) != 0 && std::memcmp(b, "Vortex Tracker II", 17) != 0) continue;
        bool blank = true;
        for (uint32_t i = 0; i < kTitleBytes; ++i) {
            if (file[kTitle + i] > ' ') blank = false;
        }
        if (blank || std::memcmp(b + kTitle, file + kTitle, kTitleBytes) != 0 || std::memcmp(b + kPositions, file + kPositions, 2) != 0) return false;
        s1 = at;
        return true;
    }
    return false;
}

// Партии контейнера MTC: FM на паре YM2203 (или без неё) и до трёх AY, все с
// общим кадром. С FM партии AY - SSG той же пары, как на TurboSound FM; без
// неё - пара AY, третий - SSG одиночного YM2203. Лежит во временном PSRAM.
struct Multi {
    static constexpr uint32_t kMaxAy = 3;
    enum class Fm : uint8_t { None, Tfd, Tfc, Tfe };
    // Партия AY: PT3 (один или два чипа) или запись PSG.
    struct Ay {
        bool psg = false;
        Pt3 pt3;
        Dump dump;
        uint32_t loops() const { return psg ? dump.loops() : pt3.loops(); }
        uint32_t chips() const { return psg ? 1u : pt3.chips(); }
    };
    Fm fm = Fm::None;
    Tfd tfd;
    Tfc tfc;
    Tfe tfe;
    Ay ay[kMaxAy];
    uint32_t ays   = 0; // партий AY
    uint32_t chips = 0; // чипов AY у них
    // Ведёт самая длинная партия, как у ZXTune: последняя, что дошла до конца.
    uint32_t main           = 0;
    uint32_t done           = 0; // разряд на партию: 0 - FM, дальше AY
    char title[kTextBytes]  = {};
    char author[kTextBytes] = {};

    uint32_t part_loops(uint32_t i) const {
        if (i != 0) return ay[i - 1u].loops();
        return fm == Fm::Tfd ? tfd.loops() : fm == Fm::Tfc ? tfc.loops() : tfe.loops();
    }
    // Партии, дошедшие до конца в этом кадре.
    void mark() {
        for (uint32_t i = fm == Fm::None ? 1u : 0u; i <= ays; ++i) {
            if ((done >> i & 1u) != 0 || part_loops(i) == 0) continue;
            done |= 1u << i;
            main  = i;
        }
    }
    uint32_t loops() const {
        const uint32_t all = ((2u << ays) - 1u) & (fm == Fm::None ? ~1u : ~0u);
        return done == all ? part_loops(main) : 0u;
    }
};

// Проигрыватели модуля, живут в сценарии AyModule. .ay, KSS и SAP здесь
// только открываются для пробного прогона, SNDH только опознаётся.
struct Modules {
    enum class Kind : uint8_t {
        Pt3,
        Pt3Pair,
        Pt2,
        Stc,
        Asc,
        Stp,
        Psm,
        Gtr,
        Pt1,
        Sqt,
        Psc,
        Ftc,
        ETracker,
        Tfd,
        Tfc,
        Tfe,
        Dump,
        AyEmul,
        Kss,
        Sap,
        Sndh,
        Nsf,
        Sid,
        SqtPair,
        StcPair,
        Mtc
    };
    Kind kind = Kind::Pt3;
    // Проигрыватель вида kind - живёт только он; каждую попытку открытия
    // начинает fresh (пара 02TS - оба pt3).
    union {
        Pt3 pt3[2];
        // Пары 02TS не из PT3 (TurboSound): в корпусе только SQT и STC.
        Sqt sqt_pair[2];
        Stc stc_pair[2];
        Pt2 pt2;
        Stc stc;
        Asc asc;
        Stp stp;
        Psm psm;
        Gtr gtr;
        Pt1 pt1;
        Sqt sqt;
        Psc psc;
        Ftc ftc;
        ETracker etr;
        Tfd tfd;
        Tfc tfc;
        Tfe tfe;
        Dump dump;
        AyEmul ayemul;
        Kss kss;
        Sap sap;
        Nsf nsf;
        chiptune::Sid sid;
    };
    Modules() {}
    uint8_t prev[Multi::kMaxAy][kSaaRegs] = {};      // записанное в журнал - для записи изменений
    Multi* multi                          = nullptr; // партии MTC
    uint8_t* image                        = nullptr; // Stc::kImageMax байт под образ ST1/ST3, берётся при первом ST1/ST3
    // Буфер из временного PSRAM: у TF0/TFE заголовок и используемые
    // паттерны, у записей регистров распакованное; psram == nullptr - TF0,
    // TFE, ST1/ST3 и записи с распаковкой не открывать.
    memory::PsramStore* psram = nullptr;
    uint8_t* big              = nullptr;
    uint32_t big_cap          = 0;
    bool no_psram             = false; // буфер не дан: отказ открытия - от нехватки PSRAM, не от формата
    bool asc_early            = false; // перед модулем проигрыватель ASM до 0.12
    // Обслуживание шины на время прогонов Z80 при открытии: подбор песни KSS,
    // пробный прогон .ay и KSS.
    util::ServiceFn service = nullptr;
    void* user              = nullptr;
    SongPick pick;

    // Однокристальный проигрыватель AY вида kind: fn(проигрыватель), true.
    // Остальные виды - false.
    template <typename Self, typename Fn>
    static bool single(Self& self, Fn&& fn) {
        switch (self.kind) {
            case Kind::Pt2:
                fn(self.pt2);
                return true;
            case Kind::Stc:
                fn(self.stc);
                return true;
            case Kind::Asc:
                fn(self.asc);
                return true;
            case Kind::Stp:
                fn(self.stp);
                return true;
            case Kind::Psm:
                fn(self.psm);
                return true;
            case Kind::Gtr:
                fn(self.gtr);
                return true;
            case Kind::Pt1:
                fn(self.pt1);
                return true;
            case Kind::Sqt:
                fn(self.sqt);
                return true;
            case Kind::Psc:
                fn(self.psc);
                return true;
            case Kind::Ftc:
                fn(self.ftc);
                return true;
            case Kind::Dump:
                fn(self.dump);
                return true;
            case Kind::Pt3:
            case Kind::Pt3Pair:
            case Kind::SqtPair:
            case Kind::StcPair:
            case Kind::ETracker:
            case Kind::Tfd:
            case Kind::Tfc:
            case Kind::Tfe:
            case Kind::AyEmul:
            case Kind::Kss:
            case Kind::Sap:
            case Kind::Sndh:
            case Kind::Nsf:
            case Kind::Sid:
            case Kind::Mtc:
                return false;
        }
        return false;
    }

    // Чипов AY в журнале.
    bool pair() const { return kind == Kind::Pt3Pair || kind == Kind::SqtPair || kind == Kind::StcPair; }
    uint32_t chips() const { return pair() ? 2u : kind == Kind::Pt3 ? pt3[0].chips() : kind == Kind::Mtc ? multi->chips : 1u; }

    // Длина и петля - по первому модулю, как у ZXTune.
    uint32_t loops() const {
        uint32_t n = 0;
        if (single(*this, [&n](const auto& p) { n = p.loops(); })) return n;
        switch (kind) {
            case Kind::ETracker:
                return etr.loops();
            case Kind::Tfd:
                return tfd.loops();
            case Kind::Tfc:
                return tfc.loops();
            case Kind::Tfe:
                return tfe.loops();
            case Kind::Pt3:
            case Kind::Pt3Pair:
                return pt3[0].loops();
            case Kind::SqtPair:
                return sqt_pair[0].loops();
            case Kind::StcPair:
                return stc_pair[0].loops();
            case Kind::Mtc:
                return multi->loops();
            default: // .ay, KSS, SAP, SNDH в журнал целиком не переводятся
                return 0;
        }
    }
    uint32_t rate() const {
        if (kind == Kind::Mtc && multi->fm == Multi::Fm::Tfc) return multi->tfc.rate();
        return kind == Kind::Tfc ? tfc.rate() : kind == Kind::Dump ? dump.rate() : 50u;
    }

    // Кадр модуля в журнал. В журнал - изменившиеся регистры (в первом
    // кадре все). R13 AY - когда кадр его пишет (запись перезапускает
    // огибающую); огибающие SAA - каждый кадр, как исходный проигрыватель
    // E-Tracker; записи YM2203 - все и по порядку, как в потоке.
    void frame(Writer& w, bool first) {
        ChipRegs ay[Multi::kMaxAy + 1u]; // с местом под второй чип последней партии
        if (!single(*this, [&ay](auto& p) { p.frame(ay[0]); })) {
            switch (kind) {
                case Kind::ETracker: {
                    SaaRegs sa;
                    etr.frame(sa);
                    for (const uint8_t r : kSaaWritten) {
                        const uint8_t v     = sa.r[r];
                        const bool envelope = r == kSaaEnv0 || r == kSaaEnv1;
                        const bool changed  = first || v != prev[0][r];
                        if (!envelope && !changed) continue;
                        w.put3(kCmdSaa, r, v);
                        prev[0][r] = v;
                    }
                    return;
                }
                case Kind::Tfd:
                case Kind::Tfc:
                case Kind::Tfe: {
                    const TfmSink sink{&w, opn_put};
                    if (kind == Kind::Tfd) {
                        tfd.frame(sink);
                    } else if (kind == Kind::Tfc) {
                        tfc.frame(sink);
                    } else {
                        tfe.frame(sink);
                    }
                    return;
                }
                case Kind::Pt3:
                    pt3[0].frame(ay);
                    break;
                case Kind::Pt3Pair: {
                    ChipRegs r[2];
                    pt3[0].frame(r);
                    ay[0] = r[0];
                    pt3[1].frame(r);
                    ay[1] = r[0];
                    break;
                }
                case Kind::SqtPair:
                    sqt_pair[0].frame(ay[0]);
                    sqt_pair[1].frame(ay[1]);
                    break;
                case Kind::StcPair:
                    stc_pair[0].frame(ay[0]);
                    stc_pair[1].frame(ay[1]);
                    break;
                case Kind::Mtc: {
                    Multi& p = *multi;
                    const TfmSink sink{&w, opn_put};
                    if (p.fm == Multi::Fm::Tfd) p.tfd.frame(sink);
                    if (p.fm == Multi::Fm::Tfc) p.tfc.frame(sink);
                    if (p.fm == Multi::Fm::Tfe) p.tfe.frame(sink);
                    for (uint32_t i = 0, c = 0; i < p.ays; c += p.ay[i++].chips()) {
                        if (p.ay[i].psg) {
                            p.ay[i].dump.frame(ay[c]);
                        } else {
                            p.ay[i].pt3.frame(ay + c);
                        }
                    }
                    p.mark();
                    break;
                }
                default: // .ay, KSS, SAP, SNDH в журнал целиком не переводятся
                    return;
            }
        }
        const uint32_t n = chips();
        for (uint32_t c = 0; c < n; ++c) {
            for (uint32_t r = 0; r < kAySoundRegs; ++r) {
                const uint8_t v  = ay[c].r[r];
                const bool write = r == kAyRegEnvShape ? ay[c].env : first || v != prev[c][r];
                if (!write) continue;
                if (kind == Kind::Mtc && (multi->fm != Multi::Fm::None || c == 2u)) {
                    opn_put(&w, multi->fm != Multi::Fm::None ? c : 0u, static_cast<uint8_t>(r), v); // SSG YM2203
                } else {
                    w.put3(kCmdAy, static_cast<uint8_t>(r | (c != 0 ? kSecondChip : 0u)), v);
                }
                prev[c][r] = v;
            }
        }
    }
    // Запись в чип chip пары YM2203.
    static void opn_put(void* writer, uint32_t chip, uint8_t reg, uint8_t val) {
        static_cast<Writer*>(writer)->put3(chip != 0 ? kCmdOpn + kCmdSecondFm : kCmdOpn, reg, val);
    }
};
// renew строит поверх и scratch_leave бросает без деструктора.
static_assert(std::is_trivially_destructible_v<Modules>, "Modules is dropped without a destructor");
static_assert(sizeof(Modules) <= memory::kAyModuleScratchBytes, "the module players fit their scratch");

// Проигрыватель заново на месте члена объединения перед попыткой открытия.
template <typename T>
T& fresh(T& slot) {
    return *new (&slot) T();
}

// Буфер растёт по нужде и переживает renew: второй проход открывает модуль
// в нём же. false - места нет.
bool grow(Modules& m, uint32_t need) {
    if (m.big_cap >= need) return true;
    if (m.psram == nullptr) return false;
    m.big       = memory::psram_temp_new<uint8_t>(*m.psram, need);
    m.big_cap   = m.big != nullptr ? need : 0u;
    m.no_psram |= m.big == nullptr;
    return m.big != nullptr;
}

// Буфер образа ST1/ST3 - при первой нужде; nullptr - места нет.
uint8_t* st_image(Modules& m) {
    if (m.image != nullptr || m.psram == nullptr) return m.image;
    m.image     = memory::psram_temp_new<uint8_t>(*m.psram, Stc::kImageMax);
    m.no_psram |= m.image == nullptr;
    return m.image;
}

// TF0/TFE - после всех AY, как в списке плагинов ZXTune.
bool open_tfe(Modules& m, const uint8_t* file, uint32_t size) {
    if (!Tfe::sniff(file, size)) return false;
    const uint32_t need = Tfe::need(file, size);
    if (need == 0 || !grow(m, need)) return false;
    m.kind = Modules::Kind::Tfe;
    return fresh(m.tfe).open(file, size, m.big, m.big_cap);
}

// .ay: память Z80 в буфере.
bool open_ayemul(Modules& m, const uint8_t* file, uint32_t size) {
    if (!AyEmul::sniff(file, size) || !grow(m, AyEmul::kMemBytes)) return false;
    m.kind = Modules::Kind::AyEmul;
    return fresh(m.ayemul).open(file, size, m.big, m.pick.song != SongPick::kAuto ? m.pick.song : -1);
}

// KSS: память Z80 и страница записей в ПЗУ банка в буфере; песня - подбором.
bool open_kss(Modules& m, const uint8_t* file, uint32_t size) {
    if (!Kss::sniff(file, size) || !grow(m, Kss::kMemBytes)) return false;
    m.kind = Modules::Kind::Kss;
    if (m.pick.song != SongPick::kAuto) return fresh(m.kss).reopen(file, size, m.big, m.pick.song);
    return fresh(m.kss).open_auto(file, size, m.big, m.service, m.user);
}

// SNDH: только опознать - ОЗУ машины (от 1 МБ) берётся один раз, уже в
// постоянной памяти трека, там же исполняется INIT.
bool open_sndh(Modules& m, uint32_t size) {
    if (Sndh::ram_need(size) == 0) return false;
    m.kind = Modules::Kind::Sndh;
    return true;
}

// SAP: память 6502 в буфере; песня - DEFSONG.
bool open_sap(Modules& m, const uint8_t* file, uint32_t size) {
    if (!grow(m, Sap::kMemBytes)) return false;
    m.kind = Modules::Kind::Sap;
    return fresh(m.sap).open(file, size, m.big, m.pick.song != SongPick::kAuto ? m.pick.song : -1, m.service, m.user);
}

// NSF: только разбор заголовка - память машины нужна уже треку.
SOUNDSINTH_COLD const char* open_nsf(Modules& m, const uint8_t* file, uint32_t size) {
    m.kind = Modules::Kind::Nsf;
    if (!fresh(m.nsf).open(file, size, m.pick.song != SongPick::kAuto ? m.pick.song : -1)) return "the NSF file is damaged";
    return nullptr;
}

// PSID и RSID: только разбор заголовка.
SOUNDSINTH_COLD const char* open_sid(Modules& m, const uint8_t* file, uint32_t size) {
    m.kind = Modules::Kind::Sid;
    return fresh(m.sid).open(file, size, m.pick.song != SongPick::kAuto ? m.pick.song : -1);
}

// Машина по частоте AY/YM из файла (до 0.5%: MSX и ZX - 0.9%): Atari ST 2 МГц,
// ZX 1.7734 и Пентагон 1.75, CPC 1 МГц (и 3.5468 у рипов CPC в MYM),
// MSX 1.7898; иначе - пусто.
const char* system_by_clock(uint32_t hz) {
    struct Machine {
        uint32_t hz;
        const char* name;
    };
    static constexpr Machine kMachines[] = {{2000000, "Atari ST"},    {chips::kZx128AyHz, "ZX Spectrum"}, {1750000, "Pentagon"},
                                            {1000000, "Amstrad CPC"}, {kMymCpcRipHz, "Amstrad CPC"},      {1789773, "MSX"}};
    for (const Machine& mc : kMachines) {
        const uint32_t d = hz > mc.hz ? hz - mc.hz : mc.hz - hz;
        if (d * 200u <= mc.hz) return mc.name;
    }
    return "";
}

// Записи регистров AY, уже опознанные: у распаковки в начале буфера таблицы
// -lh5-, за ними распакованное.
bool open_dump_known(Modules& m, const uint8_t* file, uint32_t size) {
    constexpr uint32_t kWork = memory::align_up(sizeof(Lh5Work), 8u);
    const uint32_t need      = Dump::need(file, size);
    if (need != 0 && !grow(m, kWork + need)) return false;
    m.kind = Modules::Kind::Dump;
    if (need == 0) return fresh(m.dump).open(file, size, nullptr, 0, nullptr);
    return fresh(m.dump).open(file, size, m.big + kWork, need, reinterpret_cast<Lh5Work*>(m.big));
}

bool open_dump(Modules& m, const uint8_t* file, uint32_t size) {
    return Dump::sniff(file, size, size) && open_dump_known(m, file, size);
}

// MYM, уже опознанный: только распаковка потока (буфер - из числа кадров).
bool open_mym_known(Modules& m, const uint8_t* file, uint32_t size) {
    constexpr uint32_t kWork = memory::align_up(sizeof(Lh5Work), 8u);
    const uint32_t need      = Dump::mym_need(file, size);
    if (!grow(m, kWork + need)) return false;
    m.kind = Modules::Kind::Dump;
    return fresh(m.dump).open_mym_known(file, size, m.big + kWork, need);
}

// MYM без подписи - разбором всего потока, затем распаковка.
bool open_mym(Modules& m, const uint8_t* file, uint32_t size) {
    return Dump::sniff_mym(file, size) && open_mym_known(m, file, size);
}

// Модули без подписи - в порядке списка плагинов ZXTune; вид ставится только
// у открывшегося. Последний - TF0/TFE.
bool open_unsigned(Modules& m, const uint8_t* file, uint32_t size) {
    using Kind = Modules::Kind;
    struct Opener {
        Kind kind;
        bool (*open)(Modules& m, const uint8_t* file, uint32_t size);
    };
    static constexpr Opener kOpeners[] = {
        {Kind::Pt2, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.pt2).open(f, n); }},
        {Kind::Stc,
         [](Modules& m, const uint8_t* f, uint32_t n) {
             if (fresh(m.stc).open(f, n)) return true;
             if (!Stc::sniff_st1(f, n) && !Stc::sniff_st3(f, n)) return false;
             uint8_t* const image = st_image(m);
             return image != nullptr && (m.stc.open_st1(f, n, image) || m.stc.open_st3(f, n, image));
         }},
        {Kind::Asc, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.asc).open(f, n, m.asc_early); }},
        {Kind::Stp, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.stp).open(f, n); }},
        {Kind::Psm, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.psm).open(f, n); }},
        {Kind::Gtr, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.gtr).open(f, n); }},
        {Kind::Pt1, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.pt1).open(f, n); }},
        {Kind::Sqt, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.sqt).open(f, n); }},
        {Kind::Psc, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.psc).open(f, n); }},
        {Kind::Ftc, [](Modules& m, const uint8_t* f, uint32_t n) { return fresh(m.ftc).open(f, n); }},
    };
    for (const Opener& o : kOpeners) {
        if (o.open(m, file, size)) {
            m.kind = o.kind;
            return true;
        }
    }
    return open_tfe(m, file, size);
}

// Текст блока MTC: печатные знаки как есть, прочие - пробелом.
void mtc_text(char (&out)[kTextBytes], const Mtc::Part& p) {
    uint32_t n = 0;
    for (; n < p.size && n + 1u < kTextBytes; ++n) {
        out[n] = p.data[n] < ' ' ? ' ' : static_cast<char>(p.data[n]);
    }
    out[n] = '\0';
}

// Партия AY; у PT3 с подвалом 02TS - две. false - не PT3 и не PSG или чипов
// уже больше трёх.
bool open_mtc_ay(Multi& t, const uint8_t* d, uint32_t size) {
    uint32_t s1 = size, s2 = 0;
    const bool pair = size >= kTailBytes && ts_footer(d + size - kTailBytes, size, s1, s2);
    for (uint32_t i = 0; i < (pair ? 2u : 1u); ++i) {
        if (t.ays == Multi::kMaxAy) return false;
        Multi::Ay& a            = t.ay[t.ays];
        const uint8_t* const at = i != 0 ? d + s1 : d;
        const uint32_t n        = i != 0 ? s2 : s1;
        a.psg                   = Dump::sniff(at, n, n) && Dump::need(at, n) == 0;
        if (!(a.psg ? a.dump.open(at, n, nullptr, 0, nullptr) && a.dump.kind() == Dump::Kind::Psg : a.pt3.open(at, n))) return false;
        ++t.ays;
        t.chips += a.chips();
    }
    return t.chips <= Multi::kMaxAy;
}

SOUNDSINTH_COLD const char* open_mtc(Modules& m, const uint8_t* file, uint32_t size) {
    using Fm = Multi::Fm;
    Mtc box;
    if (!box.parse(file, size)) return "the MTC container is damaged";
    if (m.psram == nullptr) return "no room for the MTC parts";
    m.multi     = memory::psram_temp_new<Multi>(*m.psram, 1);
    m.no_psram |= m.multi == nullptr;
    if (m.multi == nullptr) return "no room for the MTC parts";
    Multi& t = *new (m.multi) Multi();
    for (uint32_t i = 0; i < box.parts; ++i) {
        const uint8_t* const d = box.part[i].data;
        const uint32_t n       = box.part[i].size;
        const Fm fm            = Tfd::sniff(d, n) ? Fm::Tfd : Tfc::sniff(d, n) ? Fm::Tfc : Tfe::sniff(d, n) ? Fm::Tfe : Fm::None;
        bool ok                = fm == Fm::None || t.fm == Fm::None; // FM-партия одна
        if (fm != Fm::None) t.fm = fm;
        if (ok && fm == Fm::Tfe) {
            const uint32_t need = Tfe::need(d, n);
            ok                  = need != 0 && grow(m, need) && t.tfe.open(d, n, m.big, m.big_cap);
        } else if (ok) {
            ok = fm == Fm::Tfd ? t.tfd.open(d, n) : fm == Fm::Tfc ? t.tfc.open(d, n) : open_mtc_ay(t, d, n);
        }
        if (!ok) return "a part of the MTC container is not supported";
    }
    if (t.fm != Fm::None && t.chips > 2u) return "the MTC container needs more than two AY with FM";
    mtc_text(t.title, box.name);
    mtc_text(t.author, box.author);
    m.kind = Modules::Kind::Mtc;
    return nullptr;
}

SOUNDSINTH_COLD const char* open_modules(Modules& m, const uint8_t* file, uint32_t size) {
    if (Mtc::sniff(file, size)) return open_mtc(m, file, size);
    if (open_dump(m, file, size) || open_ayemul(m, file, size) || open_kss(m, file, size)) return nullptr;
    if (Sap::sniff(file, size)) return open_sap(m, file, size) ? nullptr : "the SAP file is damaged or of type D or S, which are not supported";
    if (Sndh::sniff(file, size)) return open_sndh(m, size) ? nullptr : "the SNDH file needs more than 4 MB of Atari ST memory";
    if (Nsf::sniff(file, size)) return open_nsf(m, file, size);
    if (Sid::sniff(file, size)) return open_sid(m, file, size);
    if (Tfd::sniff(file, size)) {
        m.kind = Modules::Kind::Tfd;
        return fresh(m.tfd).open(file, size) ? nullptr : "the TFD stream is damaged";
    }
    if (Tfc::sniff(file, size)) {
        m.kind = Modules::Kind::Tfc;
        return fresh(m.tfc).open(file, size) ? nullptr : "the TFC stream is damaged";
    }
    const int32_t etr = ETracker::sniff(file, size, size);
    if (etr >= 0) {
        m.kind = Modules::Kind::ETracker;
        return fresh(m.etr).open(file + etr, size - static_cast<uint32_t>(etr)) ? nullptr : "the E-Tracker module is damaged";
    }
    uint32_t s1 = size, s2 = 0;
    m.kind = size >= kTailBytes && ts_footer(file + size - kTailBytes, size, s1, s2) ? Modules::Kind::Pt3Pair : Modules::Kind::Pt3;
    if (!fresh(m.pt3[0]).open(file, s1)) {
        if (m.kind == Modules::Kind::Pt3Pair) {
            // Пара не из PT3: каждый модуль своим проигрывателем, как у ZXTune.
            if (fresh(m.sqt_pair[0]).open(file, s1) && fresh(m.sqt_pair[1]).open(file + s1, s2)) {
                m.kind = Modules::Kind::SqtPair;
                return nullptr;
            }
            if (fresh(m.stc_pair[0]).open(file, s1) && fresh(m.stc_pair[1]).open(file + s1, s2)) {
                m.kind = Modules::Kind::StcPair;
                return nullptr;
            }
            return "the 02TS pair is neither PT3, SQT nor STC";
        }
        return open_unsigned(m, file, size) ? nullptr : "not a chiptune module";
    }
    if (m.kind == Modules::Kind::Pt3) {
        if (m.pt3[0].chips() != 1 || !ts_split(file, size, s1)) return nullptr;
        if (fresh(m.pt3[1]).open(file + s1, size - s1) && m.pt3[1].chips() == 1) m.kind = Modules::Kind::Pt3Pair;
        return nullptr;
    }
    if (!fresh(m.pt3[1]).open(file + s1, s2)) return "the second module of the 02TS pair is not PT3";
    if (m.pt3[0].chips() != 1 || m.pt3[1].chips() != 1) return "a TurboSound module inside the 02TS pair";
    return nullptr;
}

// Свежие проигрыватели под следующую попытку; буферы и service остаются.
void renew(Modules& m) {
    uint8_t* const image            = m.image;
    memory::PsramStore* const psram = m.psram;
    uint8_t* const big              = m.big;
    const uint32_t big_cap          = m.big_cap;
    const util::ServiceFn service   = m.service;
    void* const user                = m.user;
    new (&m) Modules();
    m.image   = image;
    m.psram   = psram;
    m.big     = big;
    m.big_cap = big_cap;
    m.service = service;
    m.user    = user;
}

// Шина между смещениями поиска: 64 КБ без неё - сотни миллисекунд.
void serve_search(const Modules& m, uint32_t at) {
    if ((at & (kSearchServeEvery - 1u)) == 0 && m.service != nullptr) m.service(m.user);
}

// Начало модуля внутри файла: первая подпись, с которой модуль открылся;
// size - не нашёлся. У PT3 подпись - текст в начале модуля, у E-Tracker
// она за 10 байтами смещений.
uint32_t find_signed(Modules& m, const uint8_t* file, uint32_t size) {
    struct Sign {
        const char* text;
        uint32_t at; // где подпись от начала модуля
    };
    static constexpr Sign kSigns[] = {{"MTC1", 0}, {"ProTracker 3.", 0}, {"Vortex Tracker II", 0}, {"TFMcom", 0},
                                      {"TFMD", 0}, {"ETracker", 10},     {"TFMfmtV2", 0}};
    for (uint32_t at = 0; at < size; ++at) {
        serve_search(m, at);
        for (const Sign& s : kSigns) {
            // Первый байт - до сравнения целиком: почти все смещения отсеиваются им.
            if (file[at] != static_cast<uint8_t>(s.text[0])) continue;
            const uint32_t n = static_cast<uint32_t>(std::strlen(s.text));
            if (at < s.at || n > size - at || std::memcmp(file + at, s.text, n) != 0) continue;
            const uint32_t start = at - s.at;
            renew(m);
            if (open_modules(m, file + start, size - start) == nullptr) return start;
        }
    }
    return size;
}

// Начало модуля внутри файла: сперва по подписи, затем модуль без подписи
// (PT2, STC, ASC и прочие) по раскладке заголовка; size - не нашёлся.
uint32_t find_any(Modules& m, const uint8_t* file, uint32_t size) {
    const uint32_t signed_at = find_signed(m, file, size);
    if (signed_at < size) return signed_at;
    // MYM без подписи - только весь файл: разбор потока до конца файла.
    renew(m);
    if (open_mym(m, file, size)) return 0;
    for (uint32_t at = 0; at < size; ++at) {
        serve_search(m, at);
        const uint8_t* p = file + at;
        const uint32_t n = size - at;
        if (!Pt2::sniff(p, n) && !Stc::sniff(p, n) && !Stc::sniff_st1(p, n) && !Stc::sniff_st3(p, n) && Asc::sniff(p, n) < 0 && !Stp::sniff(p, n) &&
            !Psc::sniff(p, n) && !Ftc::sniff(p, n) && !Psm::sniff(p, n) && !Gtr::sniff(p, n) && !Pt1::sniff(p, n) && !Tfe::sniff(p, n) && !Sqt::sniff(p, n)) {
            continue;
        }
        renew(m);
        m.asc_early = Asc::early_player(file, at);
        if (open_modules(m, p, n) == nullptr) return at;
    }
    return size;
}

// Модуль внутри файла: в самом файле, иначе в распакованных блоках Hrust 1,
// MicroSpace, LZS (буфер под распакованное - из временной PSRAM). На выходе
// file и len - модуль, at - где в файле подпись или блок, packer - чем
// упакован (nullptr - ничем). false - модуля нет.
bool find_module(Modules& m, uint8_t*& file, uint32_t& len, Track& out) {
    uint32_t at = find_any(m, file, len);
    if (at < len) {
        file   += at;
        len    -= at;
        out.at  = at;
        return true;
    }
    uint8_t* const unpacked = memory::psram_temp_new<uint8_t>(*m.psram, kUnpackMax);
    if (unpacked == nullptr) return false;
    uint32_t empty = 0; // распакованных блоков без модуля
    for (at = 0; at < len && empty < kMaxEmptyBlocks; ++at) {
        serve_search(m, at);
        const char* packer = nullptr;
        const uint32_t n   = unpack(file + at, len - at, unpacked, &packer);
        if (n == 0) continue;
        const uint32_t s = find_any(m, unpacked, n);
        if (s >= n) {
            ++empty;
            continue;
        }
        file       = unpacked + s;
        len        = n - s;
        out.at     = at;
        out.packer = packer;
        return true;
    }
    return false;
}

// Модуль кадр за кадром: песня, ещё раз её петля и время затухания; после
// кадра - пауза кадра (у частоты не 50 и не 60 - точной длины с переносом
// остатка). Возвращает число отсчётов 44100 Гц.
SOUNDSINTH_COLD uint32_t render(Modules& m, Writer& w) {
    const uint32_t rate = m.rate();
    uint32_t samples = 0, frames = 0, rest = 0, fade = kFadeSeconds * rate;
    while (samples < kMaxSeconds * vgm::kRate && w.at <= w.cap) {
        if (m.service != nullptr && frames % kServiceEveryFrames == 0) m.service(m.user);
        if (m.loops() >= vgm::kTrackLoops) {
            if (fade == 0) break;
            --fade;
        }
        m.frame(w, frames == 0);
        rest             += vgm::kRate;
        const uint32_t n  = rest / rate;
        rest             %= rate;
        w.wait(n);
        samples += n;
        ++frames;
    }
    w.put(kCmdEnd);
    return samples;
}

// Описание трека .ay, KSS, SAP и SNDH и пробный прогон в проигрывателях
// загрузки; метка формата - сразу в out.
SOUNDSINTH_COLD Probe probe_emulated(Modules& m, const uint8_t* file, uint32_t len, Track& out) {
    Probe p;
    p.pick_seconds = m.pick.seconds;
    p.pick_fade    = m.pick.fade;
    switch (m.kind) {
        case Modules::Kind::Sndh:
            // Название и автор - после INIT, в load_emulated; номер песни с 0.
            p.machine = Machine::Sndh;
            p.song    = m.pick.song != SongPick::kAuto ? m.pick.song : Probe::kDefaultSong;
            p.system  = "Atari ST";
            std::memcpy(out.format, "SND", 4);
            break;
        case Modules::Kind::Sap:
            p.machine = Machine::Sap;
            p.length  = m.sap.periods();
            p.song    = m.sap.song();
            p.system  = "Atari XL/XE";
            copy_text(p.title, sizeof(p.title), m.sap.name());
            copy_text(p.author, sizeof(p.author), m.sap.author());
            std::memcpy(out.format, "SAP", 4);
            break;
        case Modules::Kind::Nsf:
            p.machine = Machine::Nsf;
            p.length  = m.nsf.periods();
            p.song    = m.nsf.song();
            p.system  = (m.nsf.chips() & Nsf::kFds) != 0 ? "Famicom Disk System" : "NES";
            copy_text(p.title, sizeof(p.title), m.nsf.title());
            copy_text(p.author, sizeof(p.author), m.nsf.author());
            std::memcpy(out.format, "NSF", 4);
            break;
        case Modules::Kind::Sid:
            p.machine = Machine::Sid;
            p.length  = m.sid.periods();
            p.song    = m.sid.song();
            p.system  = "Commodore 64";
            copy_text(p.title, sizeof(p.title), m.sid.title());
            copy_text(p.author, sizeof(p.author), m.sid.author());
            std::memcpy(out.format, "SID", 4);
            break;
        case Modules::Kind::Kss: {
            p.machine = Machine::Kss;
            p.system  = m.kss.gg() ? "Game Gear" : m.kss.sega() ? "Sega Master System" : "MSX";
            p.song    = m.kss.song();
            // Название - номер песни: в KSS названий нет.
            const char text[] = {
                's', 'o', 'n', 'g', ' ', static_cast<char>('0' + p.song / 100), static_cast<char>('0' + p.song / 10 % 10), static_cast<char>('0' + p.song % 10),
                '\0'};
            copy_text(p.title, sizeof(p.title), text);
            std::memcpy(out.format, "KSS", 4);
            probe_kss(m.kss, p, m.service, m.user);
            break;
        }
        case Modules::Kind::Dump: // YM5/YM6 с эффектами таймеров
            p.machine = Machine::Ym;
            p.system  = m.dump.clock() != 0 ? system_by_clock(m.dump.clock()) : "Atari ST";
            m.dump.text(false, p.title, sizeof(p.title));
            m.dump.text(true, p.author, sizeof(p.author));
            out.version = static_cast<uint16_t>(m.dump.version());
            std::memcpy(out.format, "YM", 3);
            break;
        default: // AyEmul: load_track зовёт пробу только для видов с подачей
            m.ayemul.text(false, p.title, sizeof(p.title));
            m.ayemul.text(true, p.author, sizeof(p.author));
            std::memcpy(out.format, "AY", 3);
            p.song = m.ayemul.song();
            p.dual = AyEmul::dual(file, p.song);
            if (p.dual && (p.song & 1u) != 0) fresh(m.ayemul).open(file, len, m.big, static_cast<int32_t>(--p.song));
            probe_ay(m.ayemul, p.part[0], m.service, m.user);
            if (p.dual) {
                p.dual = fresh(m.ayemul).open(file, len, m.big, static_cast<int32_t>(p.song + 1u));
                if (p.dual) probe_ay(m.ayemul, p.part[1], m.service, m.user);
            }
            describe_ay(p);
            break;
    }
    return p;
}

} // namespace

namespace detail {

namespace {

// Байт CP866 в UTF-16 для тега GD3: ASCII, кириллица; прочее - '?'.
uint16_t utf16(uint8_t c) {
    if (c < 0x80) return c;
    if (c < 0xb0) return static_cast<uint16_t>(0x0410 + (c - 0x80));              // А-п
    if (c >= 0xe0 && c < 0xf0) return static_cast<uint16_t>(0x0440 + (c - 0xe0)); // р-я
    if (c == 0xf0) return 0x0401;
    if (c == 0xf1) return 0x0451;
    return '?';
}

} // namespace

SOUNDSINTH_COLD void gd3(Writer& w, const char* title, const char* system, const char* author) {
    const char* fields[kGd3Fields];
    for (const char*& f : fields) {
        f = "";
    }
    fields[kGd3Title]  = title;
    fields[kGd3System] = system;
    fields[kGd3Author] = author;
    uint32_t units     = 0;
    for (const char* f : fields) {
        units += static_cast<uint32_t>(std::strlen(f)) + 1u;
    }
    const char head[] = {'G', 'd', '3', ' ', 0, 1, 0, 0};
    for (char b : head) {
        w.put(static_cast<uint8_t>(b));
    }
    const uint32_t bytes = units * 2u;
    for (uint32_t i = 0; i < 4; ++i) {
        w.put(static_cast<uint8_t>(bytes >> (8 * i)));
    }
    for (const char* f : fields) {
        for (const char* p = f;; ++p) {
            const uint16_t u = utf16(static_cast<uint8_t>(*p));
            w.put(static_cast<uint8_t>(u));
            w.put(static_cast<uint8_t>(u >> 8));
            if (*p == '\0') break;
        }
    }
}

void copy_text(char* out, uint32_t cap, const char* text) {
    uint32_t n = 0;
    while (n + 1u < cap && text[n] != '\0') {
        out[n] = text[n];
        ++n;
    }
    out[n] = '\0';
}

bool fail(const char** error, const char* why) {
    *error = why;
    return false;
}

SOUNDSINTH_COLD void vgm_header(Writer& w, uint32_t gd3_at, uint32_t data_at, uint32_t samples, uint32_t rate, bool whole) {
    static constexpr uint8_t kSign[4] = {'V', 'g', 'm', ' '};
    std::memcpy(w.out, kSign, sizeof(kSign));
    if (whole) w.le32(kHdrEof, w.at - kHdrEof);
    w.le32(kHdrVersion, kVersion171);
    w.le32(kHdrGd3, gd3_at - kHdrGd3);
    w.le32(kHdrSamples, samples);
    w.le32(kHdrRate, rate);
    w.le32(kHdrData, data_at - kHdrData);
}

SOUNDSINTH_COLD const char* make_player(Track& out, uint8_t* log, uint32_t bytes, uint32_t cap, const vgm::Feed& feed, uint8_t layout, memory::TrackMemory& mem,
                                        uint8_t* ram, size_t ram_bytes, const std::atomic<uint32_t>* ready) {
    vgm::Info info;
    if (!vgm::parse(log, bytes, info) || info.count == 0) return "the module log is broken";
    const size_t need         = vgm::Player::memory_need(info);
    void* const chip_mem      = memory::arena_alloc(mem.resident, need, 8);
    vgm::Player* const player = memory::arena_new<vgm::Player>(mem.resident);
    if (chip_mem == nullptr || player == nullptr) {
        debug_logf("vgm: chips need %u B, the arena has %u\n", static_cast<unsigned>(need), static_cast<unsigned>(memory::arena_free(mem.resident)));
        return "no memory for the module chips";
    }
    player->set_chip_ram(ram, ram_bytes);
    if (const size_t want = vgm::Player::spare_want(info); want != 0) {
        constexpr size_t kLeave = 1024;
        const size_t have       = memory::arena_free(mem.resident);
        const size_t bytes      = std::min(want, have > kLeave ? have - kLeave : 0u) & ~size_t{7};
        player->set_spare(bytes != 0 ? memory::arena_alloc(mem.resident, bytes, 8) : nullptr, bytes);
    }
    player->set_ay_layout(layout);
    const bool opened = feed.self != nullptr ? player->open_feed(log, bytes, cap, feed, chip_mem, need)
                        : ready != nullptr   ? player->open_loading(log, bytes, ready, chip_mem, need, 1)
                                             : player->open(log, bytes, chip_mem, need, vgm::looped(info) ? 0 : 1);
    if (!opened) return "no memory for the module chips";
    out.player = player;
    return nullptr;
}

} // namespace detail

namespace {

// S98: журнал с петлёй - как VGM, без проигрывателя модуля.
SOUNDSINTH_COLD bool load_s98(const uint8_t* file, uint32_t len, memory::TrackMemory& mem, uint8_t layout, Track& out, const char** error,
                              util::ServiceFn service, void* user) {
    Writer log;
    log.out = memory::psram_track_open(mem.psram, &log.cap);
    if (log.cap < kLogHeader * 2u) return fail(error, "the module log does not fit PSRAM");
    out.version        = bcd_version(file[3] - '0', 0); // после закрытия журнала файл не читать
    const S98Info info = s98_log(file, len, log, service, user);
    if (info.error != nullptr) return fail(error, info.error);
    if (log.at > log.cap) return fail(error, "the module log does not fit PSRAM");
    memory::psram_track_close(mem.psram, log.at);
    memory::psram_freeze_track_data(mem.psram);
    if (info.opm && !memory::track_memory_hot_code(mem, platform::HotCode::Opm)) return fail(error, "no room for the YM2151 code");
    if (const char* why = make_player(out, log.out, log.at, 0, vgm::Feed{}, layout, mem, nullptr, 0); why != nullptr) return fail(error, why);
    std::memcpy(out.format, "S98", 4);
    out.frames    = info.frames;
    out.log_bytes = log.at;
    return true;
}

} // namespace

SOUNDSINTH_COLD bool sniff(const uint8_t* head, uint32_t head_bytes, uint32_t size) {
    if (size > kMaxFile) return false;
    const uint32_t avail     = size < head_bytes ? size : head_bytes;
    const bool signed_format = Mtc::sniff(head, avail) || Tfd::sniff(head, avail) || Tfc::sniff(head, avail) || ETracker::sniff(head, avail, size) >= 0 ||
                               Dump::sniff(head, avail, size) || AyEmul::sniff(head, avail) || Kss::sniff(head, avail) || Sap::sniff(head, avail) ||
                               Sndh::sniff(head, avail) || Nsf::sniff(head, avail) || Sid::sniff(head, avail) || s98_sniff(head, avail) ||
                               opl_sniff(head, avail, size) || (avail >= 4 && std::memcmp(head, "ICE!", 4) == 0);
    // У пары 02TS в начале - первый её модуль.
    return signed_format || Pt3::sniff(head, avail);
}

SOUNDSINTH_COLD bool load_track(io::ByteSource src, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error, util::ServiceFn service,
                                void* user, bool search, const SongPick& pick) {
    if (!load_track_start(src, mem, layout, ym, out, error, service, user, search, pick)) return false;
    if (Conversion* const c = out.conversion; c != nullptr) {
        while (convert_step(*c)) {
            if (service != nullptr) service(user);
        }
        out = c->track;
    }
    return true;
}

SOUNDSINTH_COLD bool load_track_start(io::ByteSource src, memory::TrackMemory& mem, uint8_t layout, bool ym, Track& out, const char** error,
                                      util::ServiceFn service, void* user, bool search, const SongPick& pick) {
    memory::track_memory_reset_for_new_track(mem);
    // Ядро Z80 - в окно сменного кода раньше проигрывателей загрузки: они
    // встают на вершину пула, а пробный прогон .ay и KSS исполняет Z80.
    // SNDH перед INIT ставит в окно ядро 68000.
    if (!memory::track_memory_hot_code(mem, platform::HotCode::Z80)) return fail(error, "no room for the Z80 core");
    const uint32_t whole = src.size(src.self);
    if (whole > kMaxFile) return fail(error, "the module is longer than 2 MB");
    uint8_t* file = memory::psram_temp_new<uint8_t>(mem.psram, whole);
    if (file == nullptr) return fail(error, "the module does not fit PSRAM");
    if (!src.seek(src.self, 0) || src.read(src.self, file, whole) != whole) return fail(error, "the module was not read to the end");

    // Файл, сжатый Pack-Ice (SNDH): дальше - распакованное.
    uint32_t len = whole;
    if (const uint32_t n = ice_unpacked(file, whole); n != 0) {
        uint8_t* const plain = n <= kMaxFile ? memory::psram_temp_new<uint8_t>(mem.psram, n) : nullptr;
        if (plain == nullptr) return fail(error, "the unpacked module does not fit PSRAM");
        if (!ice_unpack(file, whole, plain)) return fail(error, "the ICE archive is damaged");
        file       = plain;
        len        = n;
        out.packer = "ICE";
    }

    if (s98_sniff(file, len)) return load_s98(file, len, mem, layout, out, error, service, user);
    if (opl_sniff(file, len, len)) return load_opl(file, len, mem, layout, out, error, service, user);

    void* const room = memory::scratch_take(mem.scratch, memory::Scratch::AyModule, sizeof(Modules));
    if (room == nullptr) return fail(error, "no room for the module players");
    auto leave = [&mem]() { memory::scratch_leave(mem.scratch, memory::Scratch::AyModule); };
    Modules* m = new (room) Modules();
    m->psram   = &mem.psram;
    m->service = service;
    m->user    = user;
    m->pick    = pick;
    if (search) {
        if (!find_module(*m, file, len, out)) {
            leave();
            return false;
        }
    } else if (const char* why = open_modules(*m, file, len); why != nullptr) {
        // Буфер не дан - формат мог и подойти: причина - память, не формат.
        if (m->no_psram) why = "the module buffers do not fit PSRAM";
        leave();
        return fail(error, why);
    }
    const Modules::Kind kind = m->kind;
    const bool fed           = kind == Modules::Kind::AyEmul || kind == Modules::Kind::Kss || kind == Modules::Kind::Sap || kind == Modules::Kind::Sndh ||
                     kind == Modules::Kind::Nsf || kind == Modules::Kind::Sid || (kind == Modules::Kind::Dump && m->dump.fx());
    if (fed) {
        Probe probe = probe_emulated(*m, file, len, out);
        leave();
        return load_emulated(probe, file, len, mem, layout, ym, out, error, service, user);
    }
    // Описание - в том же Probe, что у ветки машин: компилятор кладёт обе
    // ветки в один кадр, и вторые title и author стоили бы 144 Б стека Core1.
    Probe desc;
    auto& title         = desc.title;
    auto& author        = desc.author;
    const char*& system = desc.system;
    uint16_t version    = 0;
    switch (kind) {
        case Modules::Kind::ETracker:
            system  = "SAM Coupe";
            version = bcd_version(1, 0);
            std::memcpy(out.format, "COP", 4);
            break;
        case Modules::Kind::Tfd:
            copy_text(title, sizeof(title), m->tfd.text().title);
            copy_text(author, sizeof(author), m->tfd.text().author);
            std::memcpy(out.format, "TFD", 4);
            break;
        case Modules::Kind::Tfc: {
            copy_text(title, sizeof(title), m->tfc.text().title);
            copy_text(author, sizeof(author), m->tfc.text().author);
            const char* v = m->tfc.version(); // "1.1"
            if (v[0] >= '0' && v[0] <= '9' && v[2] >= '0' && v[2] <= '9') {
                version = bcd_version(static_cast<uint32_t>(v[0] - '0'), static_cast<uint32_t>(v[2] - '0'));
            }
            std::memcpy(out.format, "TFC", 4);
            break;
        }
        case Modules::Kind::Tfe:
            m->tfe.text(false, title, sizeof(title));
            m->tfe.text(true, author, sizeof(author));
            version = bcd_version(1, m->tfe.v13() ? 3 : 0);
            std::memcpy(out.format, m->tfe.v13() ? "TFE" : "TF0", 4);
            break;
        case Modules::Kind::Pt2:
            m->pt2.text(false, title, sizeof(title));
            version = m->pt2.version();
            std::memcpy(out.format, "PT2", 4);
            break;
        case Modules::Kind::Stc: {
            static constexpr char kNames[][4] = {"STC", "ST1", "ST3"};
            static_assert(std::size(kNames) == static_cast<uint32_t>(Stc::Variant::Count), "a name for every variant");
            const auto v = static_cast<uint32_t>(m->stc.variant());
            m->stc.text(false, title, sizeof(title));
            version = m->stc.version();
            std::memcpy(out.format, kNames[v], 4);
            break;
        }
        case Modules::Kind::Asc:
            m->asc.text(false, title, sizeof(title));
            m->asc.text(true, author, sizeof(author));
            version = m->asc.version();
            std::memcpy(out.format, "ASC", 4);
            break;
        case Modules::Kind::Stp:
            m->stp.text(false, title, sizeof(title));
            version = m->stp.version();
            std::memcpy(out.format, "STP", 4);
            break;
        case Modules::Kind::Pt1:
            m->pt1.text(false, title, sizeof(title));
            version = m->pt1.version();
            std::memcpy(out.format, "PT1", 4);
            break;
        case Modules::Kind::Gtr:
            m->gtr.text(false, title, sizeof(title));
            version = m->gtr.version();
            std::memcpy(out.format, "GTR", 4);
            break;
        case Modules::Kind::Psm:
            m->psm.text(false, title, sizeof(title));
            version = m->psm.version();
            std::memcpy(out.format, "PSM", 4);
            break;
        case Modules::Kind::Ftc:
            m->ftc.text(false, title, sizeof(title));
            version = m->ftc.version();
            std::memcpy(out.format, "FTC", 4);
            break;
        case Modules::Kind::Psc:
            m->psc.text(false, title, sizeof(title));
            m->psc.text(true, author, sizeof(author));
            version = m->psc.version();
            std::memcpy(out.format, "PSC", 4);
            break;
        case Modules::Kind::Dump: {
            // Машина - по частоте из файла (YM5/6, VTX, MYM бывают с разных машин);
            // без частоты - по формату: PSG - ZX, YM2/3 - Atari ST.
            static constexpr char kNames[][4]   = {"PSG", "YM", "VTX", "AYC", "MYM"};
            static constexpr const char* kSys[] = {"ZX Spectrum", "Atari ST", "ZX Spectrum", "Amstrad CPC", ""};
            static_assert(std::size(kNames) == static_cast<uint32_t>(Dump::Kind::Count) && std::size(kSys) == std::size(kNames), "a name for every kind");
            const auto k = static_cast<uint32_t>(m->dump.kind());
            m->dump.text(false, title, sizeof(title));
            m->dump.text(true, author, sizeof(author));
            // MYM: 1.7734 - частота MYMPlay, не машины (туда пересчитаны и мелодии ST).
            const bool mym = m->dump.kind() == Dump::Kind::Mym;
            system         = mym && m->dump.clock() != kMymCpcRipHz ? "" : m->dump.clock() != 0 ? system_by_clock(m->dump.clock()) : kSys[k];
            version        = static_cast<uint16_t>(m->dump.version());
            std::memcpy(out.format, kNames[k], 4);
            break;
        }
        case Modules::Kind::Sqt:
        case Modules::Kind::SqtPair:
            version = bcd_version(1, 0);
            std::memcpy(out.format, "SQT", 4);
            break;
        case Modules::Kind::StcPair:
            m->stc_pair[0].text(false, title, sizeof(title));
            version = m->stc_pair[0].version();
            std::memcpy(out.format, "STC", 4);
            break;
        case Modules::Kind::Pt3:
        case Modules::Kind::Pt3Pair:
            m->pt3[0].text(false, title, sizeof(title));
            m->pt3[0].text(true, author, sizeof(author));
            version = m->pt3[0].version();
            std::memcpy(out.format, "PT3", 4);
            break;
        case Modules::Kind::Mtc:
            copy_text(title, sizeof(title), m->multi->title);
            copy_text(author, sizeof(author), m->multi->author);
            version = bcd_version(1, 0);
            std::memcpy(out.format, "MTC", 4);
            break;
        case Modules::Kind::AyEmul:
        case Modules::Kind::Kss:
        case Modules::Kind::Sap:
        case Modules::Kind::Sndh:
        case Modules::Kind::Nsf:
        case Modules::Kind::Sid:
            break; // описаны в probe_emulated, сюда не доходят
    }
    // Один проход: журнал пишется прямо в данные трека до временной зоны
    // (там проигрыватели), занимается ровно записанное.
    Writer log;
    log.out = memory::psram_track_open(mem.psram, &log.cap);
    if (log.cap < kLogHeader) {
        leave();
        return fail(error, "the module log does not fit PSRAM");
    }
    std::memset(log.out, 0, kLogHeader);
    log.at                 = kLogHeader;
    const uint32_t chips   = m->chips();
    const bool mtc_fm      = kind == Modules::Kind::Mtc && m->multi->fm != Multi::Fm::None;
    const uint32_t rate    = m->rate();
    const uint32_t samples = render(*m, log);
    // Частота и тип чипа записи регистров: m после leave() не читать.
    const uint32_t dump_clock = kind == Modules::Kind::Dump ? m->dump.clock() : 0u;
    const Dump::ChipType chip = kind == Modules::Kind::Dump ? m->dump.chip_type() : Dump::ChipType::BySetting;
    const bool mym            = kind == Modules::Kind::Dump && m->dump.kind() == Dump::Kind::Mym;
    // VTX: раскладка каналов из заголовка (моно, ABC, ACB), как у ZXTune; прочие
    // значения и прочие форматы - настройка.
    const uint8_t vtx_mode = kind == Modules::Kind::Dump ? m->dump.layout_mode() : 0xffu;
    const uint8_t sides    = vtx_mode == 0 ? vgm::kAyMono : vtx_mode == 1 ? vgm::kAyAbc : vtx_mode == 2 ? vgm::kAyAcb : layout;
    leave();
    const uint32_t gd3_at = log.at;
    gd3(log, title, system, author);
    if (log.at > log.cap) return fail(error, "the module log does not fit PSRAM");
    memory::psram_track_close(mem.psram, log.at);
    // Модуль больше не нужен: временное уходит вместе с хвостом блока.
    memory::psram_freeze_track_data(mem.psram);

    vgm_header(log, gd3_at, kLogHeader, samples, rate, true);
    switch (kind) {
        case Modules::Kind::ETracker:
            log.le32(kHdrSaaClock, kSaaClockHz);
            break;
        case Modules::Kind::Tfd:
        case Modules::Kind::Tfc:
        case Modules::Kind::Tfe:
            log.le32(kHdrOpnClock, kOpnClockHz | kClockDual);
            break;
        default: {
            if (mtc_fm) {
                log.le32(kHdrOpnClock, kOpnClockHz | kClockDual);
                break;
            }
            if (chips == 3) {
                // Третий AY - SSG YM2203; нормировка набора считает и его
                // молчащую FM - усиление возвращает потерянное.
                log.le32(kHdrOpnClock, kOpnClockHz);
                log.out[kHdrVolume] = kThreeAyGain;
            }
            const uint32_t clock = dump_clock != 0 ? dump_clock : chips::kAyClockHz;
            log.le32(kHdrAyClock, clock | (chips >= 2 ? kClockDual : 0u));
            log.out[kHdrAyType]  = (chip != Dump::ChipType::BySetting ? chip == Dump::ChipType::Ym : ym) ? kAyTypeYm2149 : kAyTypeAy8910;
            log.out[kHdrAyFlags] = kAyFlagLegacy;
            break;
        }
    }

    if (const char* why = make_player(out, log.out, log.at, 0, vgm::Feed{}, sides, mem, nullptr, 0); why != nullptr) return fail(error, why);
    out.version   = version;
    out.frames    = samples / (vgm::kRate / rate);
    out.log_bytes = log.at;
    // MYM: периоды пересчитаны под MYMPlay - отметка хосту.
    static const std::atomic<uint32_t> recalc{kTrickRecalc};
    out.tricks = mym ? &recalc : nullptr;
    // Источник: при kMymCpcRipHz - рип CPC, 1 МГц; иначе YM Atari ST, 2 МГц
    // (сверено на Starquake: MYM против SNDH).
    out.origin_hz = !mym ? 0u : dump_clock == kMymCpcRipHz ? 1000000u : 2000000u;
    return true;
}

} // namespace soundsinth::chiptune
