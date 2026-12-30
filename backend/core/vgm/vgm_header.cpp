// SPDX-License-Identifier: MIT
#include <algorithm>
#include <cstring>
#include <iterator>
#include <new>
#include <type_traits>

#include "util/align.h"

#include "core/vgm/vgm_format.h"
#include "core/vgm/vgm_kinds.h"

namespace soundsinth::vgm {

namespace {

// Вид чипа, по порядку Chip. gain - вес ядра в шине Q24.8 при громкости 0x100
// (256 - int16 как есть), подобран тоном в полный уровень под уровень VGMPlay.
// volume и weight2 - основная громкость и вес в сумме громкостей набора (в
// половинах), как у VGMPlay (GetChipVolume и сумма AbsVol).
struct KindInfo {
    const char* name;
    int32_t gain;
    uint16_t volume;
    uint8_t weight2;
};
// clang-format off
constexpr KindInfo kKinds[] = {
    {"SN76489", 128,  0x80,  2},
    {"AY8910",  128,  0x100, 4},
    {"YM2203",  256,  0x100, 2},
    {"OPL2",    256,  0x100, 4},
    {"OPL3",    128,  0x100, 4},
    {"SAA1099", 80,   0x100, 2},
    {"YM2612",  8192, 0x100, 2},
    {"YM2413",  2048, 0x200, 1},
    {"SCC",     819,  0xa0,  2},
    {"Y8950",   256,  0x100, 4},
    {"YM2151",  256,  0x100, 2},
    {"YM2610",  256,  0x100, 2},
    {"YM2608",  256,  0x100, 2},
    {"NES APU", 512,  0x100, 4},
    {"HuC6280", 256,  0x100, 2},
    {"DMG",     256,  0xc0,  4},
    {"OKIM6295", 256, 0x100, 4},
    {"OKIM6258", 256, 0x1c0, 4},
    {"K054539", 512,  0x100, 2},
    {"C140",    256,  0x100, 2},
    {"X1-010",  256,  0x100, 2},
    {"GA20",    512,  0x280, 2},
    {"K053260", 512,  0xb3,  2},
    {"VSU",     256,  0x100, 2},
    {"WonderSwan", 256, 0x100, 2},
    {"RF5C68",  256,  0xb0,  2},
    {"RF5C164", 256,  0x80,  4},
    {"SegaPCM", 256,  0x180, 2},
    {"C352",    1024, 0x40,  16},
    {"MultiPCM", 1024, 0x40, 8},
    {"YMZ280B", 1024, 0x98,  0}, // вес в нормировке - 32/19 громкости (normalize)
    {"POKEY",   256,  0x100, 2},
    {"BEEPER",  128,  0x100, 0}, // в нормировку не входит: AY рядом звучит как без него
    {"STEDMA",  128,  0x100, 0}, // в нормировку не входит: уровень задан против YM (SteDma)
    {"POKEY",   256,  0x100, 4}, // PokeyHw - SAP: вес 4, как у AY, громкость PT3 и SAP рядом
    {"NES CART", 512, 0x100, 0}, // в нормировку не входит: 2A03 рядом звучит как без него
    {"SID",     256,  0x100, 4},
};
// clang-format on
static_assert(sizeof(kKinds) / sizeof(kKinds[0]) == static_cast<size_t>(Chip::Sid) + 1u, "one KindInfo per Chip");
const KindInfo& kind_info(Chip kind) {
    return kKinds[static_cast<uint8_t>(kind)];
}
constexpr uint16_t kSsgVolume   = 0x80; // SSG YM2203
constexpr uint32_t kMinC140Rate = 8000;
// Предел громкости чипа: сумма каналов с усилением остаётся в int32. Тихие
// журналы OPL2 и OPL3 несут в заголовке до 28.8 дБ, их предел - по их сумме.
constexpr uint32_t max_volume(Chip kind) {
    return kind == Chip::Opl2 ? 0x2000u : kind == Chip::Opl3 ? 0x1000u : 0x800u;
}
// 2^(i/32) в Q15 - шаг усиления заголовка.
constexpr uint16_t kPow[32] = {32768, 33486, 34219, 34968, 35734, 36516, 37316, 38133, 38968, 39821, 40693, 41584, 42495, 43425, 44376, 45348,
                               46341, 47356, 48393, 49452, 50535, 51642, 52773, 53928, 55109, 56316, 57549, 58809, 60097, 61413, 62757, 64132};

using namespace fmt;

// Признаки вида в строке kSlots.
constexpr uint8_t kRowBit31   = 1; // разряд 31 частоты - вариант чипа (ChipSpec::ym)
constexpr uint8_t kRowSsg     = 2; // есть часть SSG
constexpr uint8_t kRowHdrWord = 4; // признаки чипа в заголовке - слово, не байт
constexpr uint8_t kRowStandby = 8; // разряд 31 частоты - чип, заведённый заранее (ChipSpec::standby)

// Чипы заголовка, которые плеер играет, в порядке полей: вид, номер чипа в
// формате, смещение поля частоты, команды записи первого и второго чипа
// пары, их вторые команды (ChipSpec::alt, 0 - нет), выбор чипа пары
// (ChipSpec::route), признаки вида, смещение признаков чипа в заголовке
// (ChipSpec::flags, 0 - нет).
struct Slot {
    Chip kind;
    uint8_t id, clock_field, cmd, cmd2, alt, alt2, route, traits, hdr;
};
// clang-format off
constexpr Slot kSlots[] = {
    {Chip::Sn76489,    0x00, 0x0c, kCmdSn,     kCmdSn2,    kCmdGg, kCmdGg2, kRouteNone, 0,                   0},
    {Chip::Ym2413,     0x01, 0x10, kCmdOpll,   0xa1,       0,      0,       kRouteNone, kRowBit31,           0},
    {Chip::Ym2612,     0x02, 0x2c, 0x52,       0xa2,       0x53,   0xa3,    kRouteNone, kRowBit31,           0},
    {Chip::Ym2151,     0x03, 0x30, 0x54,       0xa4,       0,      0,       kRouteNone, 0,                   0},
    {Chip::Ym2203,     0x06, 0x44, kCmdOpn,    0xa5,       0,      0,       kRouteNone, kRowSsg,             0},
    {Chip::Ym2608,     0x07, 0x48, 0x56,       0xa6,       0x57,   0xa7,    kRouteNone, kRowSsg,             0},
    {Chip::Ym2610,     0x08, 0x4c, 0x58,       0xa8,       0x59,   0xa9,    kRouteNone, kRowBit31 | kRowSsg, 0},
    {Chip::Opl2,       0x09, 0x50, 0x5a,       0xaa,       0,      0,       kRouteNone, 0,                   0}, // YM3812
    {Chip::Opl2,       0x0a, 0x54, 0x5b,       0xab,       0,      0,       kRouteNone, 0,                   0}, // YM3526
    {Chip::Y8950,      0x0b, 0x58, kCmdY8950,  0xac,       0,      0,       kRouteNone, 0,                   0},
    {Chip::Opl3,       0x0c, 0x5c, 0x5e,       0xae,       0x5f,   0xaf,    kRouteNone, 0,                   0},
    {Chip::Ay8910,     kChipIdAy, 0x74, kCmdAy,     kCmdAy,     kCmdAyPhase, kCmdAyPhase, kRouteA, 0,                0x79},
    {Chip::Scc,        0x19, 0x9c, kCmdScc,    kCmdScc,    0,      0,       kRouteA,    0,                   0},
    {Chip::NesApu,     0x14, kHdrNesClock, kCmdNes, kCmdNes,       0,      0,       kRouteA,    kRowBit31,           0},
    {Chip::Huc6280,    0x1b, 0xa4, 0xb9,       0xb9,       0,      0,       kRouteA,    kRowBit31,           0},
    {Chip::Dmg,        0x13, 0x80, 0xb3,       0xb3,       0,      0,       kRouteA,    kRowBit31,           0},
    {Chip::Okim6295,   0x18, 0x98, 0xb8,       0xb8,       0,      0,       kRouteA,    kRowBit31,           0},
    {Chip::Okim6258,   0x17, 0x90, 0xb7,       0xb7,       0,      0,       kRouteA,    0,                   0x94},
    {Chip::K054539,    0x1a, 0xa0, 0xd3,       0xd3,       0,      0,       kRouteA,    0,                   0x95},
    {Chip::C140,       0x1c, 0xa8, 0xd4,       0xd4,       0,      0,       kRouteA,    0,                   0x96},
    {Chip::X1010,      0x26, 0xd8, 0xc8,       0xc8,       0,      0,       kRouteA,    0,                   0},
    {Chip::Ga20,       0x28, 0xe0, 0xbf,       0xbf,       0,      0,       kRouteA,    0,                   0},
    {Chip::K053260,    0x1d, 0xac, 0xba,       0xba,       0,      0,       kRouteA,    0,                   0},
    {Chip::Vsu,        0x22, 0xc4, 0xc7,       0xc7,       0,      0,       kRouteA,    0,                   0},
    {Chip::WonderSwan, 0x21, 0xc0, 0xbc,       0xbc,       0xc6,   0xc6,    kRouteA,    0,                   0},
    {Chip::Rf5c68,     0x05, 0x40, 0xb0,       0xb0,       0xc1,   0xc1,    kRouteNone, 0,                   0},
    {Chip::Rf5c164,    0x10, 0x6c, 0xb1,       0xb1,       0xc2,   0xc2,    kRouteNone, kRowBit31,           0},
    {Chip::SegaPcm,    0x04, 0x38, 0xc0,       0xc0,       0,      0,       kRouteB,    kRowHdrWord,         0x3c},
    {Chip::C352,       0x27, 0xdc, 0xe1,       0xe1,       0,      0,       kRouteA,    0,                   0xd6},
    {Chip::MultiPcm,   0x15, 0x88, 0xb5,       0xb5,       0xc3,   0xc3,    kRouteA,    0,                   0},
    {Chip::Ymz280b,    0x0f, 0x68, 0x5d,       0xad,       0,      0,       kRouteNone, 0,                   0},
    {Chip::Pokey,      0x1e, 0xb0, kCmdPokey,  kCmdPokey,  0,      0,       kRouteA,    kRowBit31,           0},
    {Chip::Saa1099,    0x23, 0xc8, kCmdSaa,    kCmdSaa,    0,      0,       kRouteA,    0,                   0},
    {Chip::Beeper,     0x7f, 0xe4, kCmdBeeper, kCmdBeeper, 0,      0,       kRouteA,    kRowStandby,         0}, // поле 0xE4 в формате свободно
    {Chip::SteDma,     0x7e, 0xe8, kCmdSteDma, kCmdSteDma, 0,      0,       kRouteNone, kRowStandby,         0}, // поле 0xE8 свободно
    {Chip::PokeyHw,    0x1e, 0xec, kCmdPokey,  kCmdPokey,  0,      0,       kRouteA,    kRowBit31,           0}, // SAP: поле 0xEC свободно
    {Chip::NesCart,    0x7d, kHdrNesCartClock, kCmdNesCart, kCmdNesCart, 0, 0,  kRouteNone, 0,                   kHdrNesCartChips}, // поле 0xF4 свободно
    {Chip::Sid,        0x7c, kHdrSidClock, kCmdSid, kCmdSid,       0,      0,       kRouteNone, 0,                   kHdrSidKind}, // поле 0xFC свободно
};
// clang-format on

constexpr size_t slot_index(Chip kind) {
    for (size_t i = 0; i < std::size(kSlots); ++i) {
        if (kSlots[i].kind == kind) return i;
    }
    return std::size(kSlots);
}
// LMC1992 DMA STE ослабляет сумму чипов, заведённых до него (vgm_psg.cpp).
static_assert(slot_index(Chip::Ay8910) < slot_index(Chip::SteDma), "the YM of the STE is mixed before its DMA sound");

// Чипы заголовка, которых плеер не играет: смещение поля частоты и имя.
struct Other {
    uint8_t clock_field;
    const char* name;
};
// clang-format off
constexpr Other kOthers[] = {
    {0x60, "YMF278B"}, {0x64, "YMF271"},
    {0x70, "PWM"},     {0x8c, "uPD7759"},
    {0xb4, "QSound"},  {0xb8, "SCSP"},    {0xcc, "ES5503"},
    {0xd0, "ES5506"},
};
// clang-format on

// До версии 1.10 частота в поле 0x10 - общая для YM2413, YM2612 и YM2151.
// Чип файла - тот, чья команда в журнале первая; её код и возвращается
// (0x53 - как 0x52), 0 - команд FM нет.
uint8_t old_fm(const uint8_t* data, uint32_t size, uint32_t at, uint32_t version) {
    while (at < size && data[at] != kCmdEnd) {
        const uint8_t cmd = data[at];
        if (cmd >= 0x51 && cmd <= 0x54) return cmd == 0x53 ? uint8_t{0x52} : cmd;
        const uint32_t len = command_bytes(data + at, size - at, version);
        if (len == 0) break;
        at += len;
    }
    return 0;
}

// Чип заголовка, которому журнал ни разу не пишет, не заводится (кроме
// заведённых заранее): молчащий чип считался бы весь трек. Громкости остальных посчитаны вместе с ним.
// Если не пишут никому, остаётся первый: журнал из одних пауз - тишина.
void drop_unused(const uint8_t* data, uint32_t size, Info& info, util::ServiceFn service, void* user) {
    const uint32_t all = (1u << info.count) - 1u;
    uint32_t seen = 0, steps = 0;
    for (uint32_t at = info.data_start; seen != all && at < size && data[at] != kCmdEnd;) {
        const uint32_t len = command_bytes(data + at, size - at, info.version);
        if (len == 0) break;
        // Отсчёт ЦАП из банка - запись в регистр 0x2A первого YM2612.
        const bool dac    = data[at] >= kCmdOpn2Dac && data[at] <= kCmdOpn2DacLast;
        const uint8_t cmd = dac ? kCmdOpn2 : data[at];
        const uint8_t a   = dac ? kOpn2DacReg : len > 1 ? data[at + 1] : uint8_t{0};
        const uint8_t b   = !dac && len > 2 ? data[at + 2] : uint8_t{0};
        for (uint32_t k = 0; k < info.count; k++) {
            if (addressed(info.chips[k], cmd, a, b)) seen |= 1u << k;
        }
        at += len;
        if (service != nullptr && (++steps & 0xfffu) == 0) service(user);
    }
    if (seen == 0) seen = 1;
    uint32_t n = 0;
    for (uint32_t k = 0; k < info.count; k++) {
        if (((seen >> k) & 1u) != 0 || info.chips[k].standby) info.chips[n++] = info.chips[k];
    }
    info.count = n;
}

// Поля заголовка до его конца end; за концом - ноль.
struct Header {
    const uint8_t* data;
    uint32_t end;
    uint32_t field(uint32_t off) const { return off + 4 <= end ? le32(data + off) : 0u; }
    uint8_t byte(uint32_t off) const { return off < end ? data[off] : uint8_t{0}; }
};

// Чипы заголовка - в out.chips с основными громкостями; первый чип, которого
// плеер не играет, - в out.unsupported.
void parse_chips(const uint8_t* data, uint32_t size, const Header& h, Info& out) {
    SnVariant sn;
    const SnVariant none{};
    const uint8_t flags = out.version >= 0x151 ? data[kHdrSnFlags] : 0;
    if (out.version >= 0x110 && le16(data + kHdrSnFeedback) != 0) sn.taps = static_cast<uint16_t>(le16(data + kHdrSnFeedback));
    if (out.version >= 0x110 && data[kHdrSnWidth] != 0) sn.width = data[kHdrSnWidth];
    sn.freq0_max = (flags & kSnFlagFreq0Max) != 0;
    sn.negate    = (flags & kSnFlagNegate) != 0;
    sn.divide8   = (flags & kSnFlagNoDiv8) == 0;
    // До версии 1.10 поле 0x10 - частота того чипа FM, которому пишет журнал.
    const uint8_t fm = out.version < 0x110 && h.field(kHdrOpllClock) != 0 ? old_fm(data, size, out.data_start, out.version) : uint8_t{0};
    for (const Slot& s : kSlots) {
        const bool psg     = s.kind == Chip::Sn76489;
        const bool ay      = s.kind == Chip::Ay8910;
        const bool opn2    = s.kind == Chip::Ym2612;
        const bool shared  = out.version < 0x110 && (opn2 || s.kind == Chip::Ym2413 || s.kind == Chip::Ym2151);
        const uint32_t raw = shared ? (fm == s.cmd ? h.field(kHdrOpllClock) : 0u) : h.field(s.clock_field);
        if (psg && (raw & kClockBit31) != 0) {
            out.unsupported = "T6W28";
            continue;
        }
        // Поля с 0xE4 у журналов проекта (1.71) - свои чипы, с VGM 1.72 - чужие:
        // 0xE4 - Mikey (Atari Lynx, Furnace).
        if (s.clock_field >= kHdrBeeperClock && out.version >= 0x172) {
            if ((raw & kClockMask) != 0 && out.unsupported == nullptr) out.unsupported = s.kind == Chip::Beeper ? "Mikey" : "a VGM 1.72 chip";
            continue;
        }
        // AY8930 в расширенном режиме и AY-3-8914 (другая раскладка регистров)
        // ядром AY8910 звучат не так: молчат с меткой, а не играют неверно.
        if (ay && raw != 0 && (h.byte(kHdrAyType) == kAyType8930 || h.byte(kHdrAyType) == kAyType8914)) {
            if (out.unsupported == nullptr) out.unsupported = h.byte(kHdrAyType) == kAyType8930 ? "AY8930" : "AY-3-8914";
            continue;
        }
        // Разряд 30 частоты - два чипа; громкость каждого - половина. У AY
        // тип 0x1x - YM2149 и родня; разряд 4 признаков - вывод 26 в нуле,
        // вход делится на два.
        const uint32_t n = (raw & kClockDual) != 0 ? 2u : 1u;
        uint32_t clock   = (raw & kClockMask) >> (ay && (h.byte(kHdrAyFlags) & kAyFlagPin26) != 0 ? 1 : 0);
        // Медленнее выхода чипов не бывает: рендер считает, что в отсчёте есть
        // такт. У C140 здесь частота его отсчётов (21 кГц).
        if (clock < (s.kind == Chip::C140 ? kMinC140Rate : kRate)) clock = 0;
        // Разряд 31 частоты YM2612 - YM3438, YM2413 - VRC7, YM2610 - YM2610B,
        // NES APU - с FDS, HuC6280 - Honey in the Sky, DMG - CGB, OKIM6295 -
        // вывод 7, RF5C164 - нулевой отсчёт, POKEY - пара по сторонам (SAP).
        const bool flag    = (s.traits & kRowBit31) != 0;
        const bool variant = s.kind == Chip::Ym2203 || (ay && (h.byte(kHdrAyType) & kAyTypeYm2149) != 0) || (flag && (raw & kClockBit31) != 0);
        for (uint32_t i = 0; clock != 0 && i < n && out.count < kMaxChips; i++) {
            ChipSpec& c       = out.chips[out.count++];
            c                 = ChipSpec{s.kind, i != 0, i != 0 ? s.cmd2 : s.cmd, variant, clock, psg ? sn : none};
            c.id              = s.id;
            c.flags           = s.hdr == 0 ? 0u : (s.traits & kRowHdrWord) != 0 ? h.field(s.hdr) : h.byte(s.hdr);
            const uint8_t alt = i != 0 ? s.alt2 : s.alt;
            c.alt             = alt != 0 ? alt : c.cmd;
            c.route           = s.route;
            c.standby         = (s.traits & kRowStandby) != 0 && (raw & kClockBit31) != 0;
            // Пара POKEY по сторонам (SAP, разряд 31): у каждого своя сторона -
            // громкость не делится.
            const bool sides = variant && (s.kind == Chip::Pokey || s.kind == Chip::PokeyHw);
            c.volume         = static_cast<uint16_t>(kind_info(s.kind).volume / (sides ? 1u : n));
            const bool ssg   = (s.traits & kRowSsg) != 0;
            c.ssg_volume     = ssg ? static_cast<uint16_t>(kSsgVolume / n) : uint16_t{0};
        }
    }
    for (const Other& o : kOthers) {
        if (out.unsupported == nullptr && (h.field(o.clock_field) & kClockMask) != 0) out.unsupported = o.name;
    }
}

// Дополнительный заголовок ext: список громкостей чипов. Запись - номер чипа
// (разряд 7 - часть SSG), признак второго чипа и громкость: своя или, с
// разрядом 15, доля основной в 1/256. Действует первая запись чипа.
void parse_volumes(const uint8_t* data, uint32_t size, uint32_t ext, Info& out) {
    const uint32_t list_at = ext != 0 && le32(data + ext) >= 12 ? le32(data + ext + 8) : 0u;
    const uint32_t list    = list_at != 0 && list_at < size - ext - 8 ? ext + 8 + list_at : 0u;
    auto listed            = [&](uint16_t& to, uint32_t id, bool second) {
        for (uint32_t i = 0; list != 0 && i < data[list] && list + 5 + 4 * i <= size; i++) {
            const uint8_t* e = data + list + 1 + 4 * i;
            if (e[0] != id || ((e[1] & 1u) != 0) != second) continue;
            const uint32_t volume = le16(e + 2);
            to                    = static_cast<uint16_t>((volume & 0x8000u) != 0 ? (to * (volume & 0x7fffu) + 0x80u) >> 8 : volume);
            return;
        }
    };
    for (uint32_t k = 0; k < out.count; k++) {
        ChipSpec& c = out.chips[k];
        listed(c.volume, c.id, c.second);
        if (c.ssg_volume != 0) listed(c.ssg_volume, c.id | 0x80u, c.second);
    }
}

// Дополнительный заголовок ext: частоты вторых чипов - номер чипа и частота.
// Читается у AY; у прочих пар частота общая.
void parse_second_clocks(const uint8_t* data, uint32_t size, uint32_t ext, Info& out) {
    const uint32_t list_at = ext != 0 && le32(data + ext) >= 8 ? le32(data + ext + 4) : 0u;
    const uint32_t list    = list_at != 0 && list_at < size - ext - 4 ? ext + 4 + list_at : 0u;
    for (uint32_t i = 0; list != 0 && i < data[list] && list + 6 + 5 * i <= size; i++) {
        const uint8_t* e     = data + list + 1 + 5 * i;
        const uint32_t clock = le32(e + 1) & kClockMask;
        for (uint32_t k = 0; k < out.count; k++) {
            ChipSpec& c = out.chips[k];
            if (c.kind == Chip::Ay8910 && c.second && e[0] == c.id && clock >= 2u * kRate) c.clock = clock >> ((c.flags & kAyFlagPin26) != 0 ? 1 : 0);
        }
    }
}

// Нормировка набора: все громкости удваиваются или делятся пополам, пока их
// взвешенная сумма не встанет между 0x200 и 0x300; затем усиление заголовка
// gain (байт 0x7C).
void normalize(uint8_t gain, Info& out) {
    uint32_t sum = 0;
    for (uint32_t k = 0; k < out.count; k++) {
        const ChipSpec& c = out.chips[k];
        // Второй POKEY пары по сторонам (SAP) звучит на своей стороне: сторона
        // громка как моно, в сумму идёт один.
        if (c.second && c.variant && (c.kind == Chip::Pokey || c.kind == Chip::PokeyHw)) continue;
        // YMZ280B у VGMPlay весит громкость * 32 / 19.
        sum += (c.kind == Chip::Ymz280b ? c.volume * 64u / 19u : c.volume * kind_info(c.kind).weight2) + c.ssg_volume * 2u;
    }
    int32_t shift = 0;
    for (; sum != 0 && sum < 0x400u; sum *= 2u) {
        shift++;
    }
    for (; sum > 0x600u; sum /= 2u) {
        shift--;
    }
    // Усиление заголовка: 2^(n/32), n от -64 до 192; байт 0xC1 - это -64.
    const int32_t n     = gain <= 0xc0 ? gain : gain == 0xc1 ? -64 : gain - 0x100;
    const int32_t steps = n + 32 * shift + 32 * 16; // сдвиг и усиление одним показателем, от -16 октав
    for (uint32_t k = 0; k < out.count; k++) {
        ChipSpec& c = out.chips[k];
        for (uint16_t* to : {&c.volume, &c.ssg_volume}) {
            const uint64_t scaled = ((static_cast<uint64_t>(*to) * kPow[steps % 32]) << (steps / 32)) >> (15 + 16);
            *to                   = static_cast<uint16_t>(std::min<uint64_t>(scaled, max_volume(c.kind)));
        }
    }
}

// Чип вида T на месте p.
template <class T>
T* make(T* p, const Unit& base, const Blocks& blocks) {
    static_assert(alignof(T) <= 8, "a chip is placed at an 8-byte boundary (chip_bytes)");
    // Чипы лежат в арене трека, она сбрасывается без деструкторов.
    static_assert(std::is_trivially_destructible_v<T>, "a chip is trivially destructible");
    return new (p) T(base, blocks);
}

size_t chip_bytes(const ChipSpec& s) {
    return visit(s.kind, static_cast<void*>(nullptr), [&](auto* c) {
        using C = std::remove_pointer_t<decltype(c)>;
        if constexpr (OwnBytes<C>::value) {
            return util::align_up(C::bytes(s), size_t{8});
        } else {
            return util::align_up(sizeof(C), size_t{8});
        }
    });
}

} // namespace

const uint8_t* g_rhythm_rom = nullptr;

void set_rhythm_rom(const uint8_t* rom) {
    g_rhythm_rom = rom;
}

const char* chip_name(Chip kind) {
    return kind_info(kind).name;
}

const char* part_name(const ChipSpec& chip) {
    switch (chip.kind) {
        case Chip::Ay8910:
            return chip.variant ? "YM2149" : "AY8910";
        case Chip::Opl2:
            return chip.id == kYm3526 ? "YM3526" : "YM3812";
        case Chip::Opl3:
            return "YMF262";
        case Chip::Scc:
            return "K051649";
        case Chip::Ym2612:
            return chip.variant ? "YM3438" : "YM2612";
        case Chip::Ym2413:
            return chip.variant ? "VRC7" : "YM2413";
        case Chip::Ym2610:
            return chip.variant ? "YM2610B" : "YM2610";
        case Chip::NesCart:
            return chip.flags == chips::NesCart::kVrc6   ? "VRC6"
                   : chip.flags == chips::NesCart::kMmc5 ? "MMC5"
                   : chip.flags == chips::NesCart::kN163 ? "N163"
                                                         : chip_name(chip.kind);
        case Chip::Sid: {
            // Разные модели в одном файле - общим именем.
            const uint32_t count = (chip.flags & 3u) + 1u;
            const uint32_t old   = chip.flags >> 2 & ((1u << count) - 1u);
            return old == 0 ? "MOS8580" : old == (1u << count) - 1u ? "MOS6581" : "MOS6581+8580";
        }
        default:
            return chip_name(chip.kind);
    }
}

bool parse(const uint8_t* data, uint32_t size, Info& out) {
    out = Info{};
    if (data == nullptr || size < kHdrMinBytes || std::memcmp(data, "Vgm ", 4) != 0) return false;
    out.version       = le32(data + kHdrVersion);
    const uint32_t at = le32(data + kHdrData);
    out.data_start    = out.version >= 0x150 && at != 0 ? kHdrData + at : kHdrMinBytes;
    if (out.data_start < kHdrMinBytes || out.data_start > size) return false;
    out.total_samples   = le32(data + kHdrSamples);
    out.rate            = out.version >= 0x101 && out.data_start >= kHdrRate + 4 ? le32(data + kHdrRate) : 0u;
    out.loop_samples    = le32(data + kHdrLoopSamples);
    out.fade_samples    = out.version == 0x171 && out.data_start >= kHdrTrackFade + 4 ? le32(data + kHdrTrackFade) : 0u;
    const uint32_t loop = le32(data + kHdrLoop);
    if (loop != 0 && out.loop_samples != 0 && kHdrLoop + loop >= out.data_start && kHdrLoop + loop < size) out.loop_start = kHdrLoop + loop;
    // Заголовок кончается началом данных или дополнительным заголовком, если
    // тот лежит раньше: дальше байты - не поля заголовка.
    const uint32_t ext_at = kHdrExtra + 4 <= out.data_start ? le32(data + kHdrExtra) : 0u;
    const uint32_t ext    = ext_at != 0 && ext_at <= size && kHdrExtra + ext_at + 12 <= size ? kHdrExtra + ext_at : 0u;
    const Header h{data, ext != 0 && ext < out.data_start ? ext : out.data_start};
    // База повторов - с версии 1.50, множитель - с 1.51; ноль - множителя нет.
    if (out.version >= 0x150) out.loop_base = static_cast<int8_t>(h.byte(kHdrLoopBase));
    if (out.version >= 0x151 && h.byte(kHdrLoopModifier) != 0) out.loop_modifier = h.byte(kHdrLoopModifier);
    parse_chips(data, size, h, out);
    // Поправка VGMPlay для CP System (система в теге GD3 начинается с "CP"):
    // голоса OKIM6295 там громче остального, основная громкость - 110.
    const uint8_t* sys                   = nullptr;
    uint32_t sys_len                     = 0;
    static constexpr uint8_t kCpUtf16[4] = {'C', 0, 'P', 0};
    if (gd3_field(data, size, kGd3System, &sys, &sys_len) && sys_len >= 2 && std::memcmp(sys, kCpUtf16, sizeof(kCpUtf16)) == 0) {
        uint32_t okis = 0;
        for (uint32_t k = 0; k < out.count; k++) {
            okis += out.chips[k].kind == Chip::Okim6295 ? 1u : 0u;
        }
        for (uint32_t k = 0; k < out.count; k++) {
            if (out.chips[k].kind == Chip::Okim6295) out.chips[k].volume = static_cast<uint16_t>(110u / okis);
        }
    }
    parse_second_clocks(data, size, ext, out);
    parse_volumes(data, size, ext, out);
    normalize(h.byte(kHdrVolume), out);
    return true;
}

bool gd3_field(const uint8_t* data, uint32_t size, uint32_t index, const uint8_t** text, uint32_t* units) {
    *units = 0;
    if (data == nullptr || size < kHdrMinBytes) return false;
    const uint32_t rel = le32(data + kHdrGd3);
    if (rel == 0 || rel >= size - kHdrGd3 || size - kHdrGd3 - rel < 12 || std::memcmp(data + kHdrGd3 + rel, "Gd3 ", 4) != 0) return false;
    uint32_t p         = kHdrGd3 + rel + 12;
    const uint32_t len = le32(data + p - 4), end = len < size - p ? p + len : size;
    // Строки - UTF-16LE с нулём в конце, подряд.
    for (; index != 0 && p + 1 < end; p += 2) {
        if (data[p] == 0 && data[p + 1] == 0) index--;
    }
    if (index != 0) return false;
    uint32_t n = 0;
    while (p + 2 * n + 1 < end && (data[p + 2 * n] != 0 || data[p + 2 * n + 1] != 0)) {
        ++n;
    }
    *text  = data + p;
    *units = n;
    return n != 0;
}

bool gd3_text(const uint8_t* data, uint32_t size, uint32_t index, char* out, uint32_t cap) {
    if (cap == 0) return false;
    out[0]           = 0;
    const uint8_t* t = nullptr;
    uint32_t units   = 0;
    if (!gd3_field(data, size, index, &t, &units)) return false;
    uint32_t n = 0;
    for (; n < units && n + 1 < cap; ++n) {
        out[n] = t[2 * n + 1] == 0 && t[2 * n] >= 0x20 && t[2 * n] < 0x7f ? static_cast<char>(t[2 * n]) : '?';
    }
    out[n] = 0;
    return true;
}

// Память чипа в PSRAM: ОЗУ RF5C68/RF5C164; у Y8950 - ОЗУ сэмплов ADPCM,
// которое пишут регистрами (KSS с MSX-AUDIO), до 256 КБ.
namespace {
size_t chip_ram_bytes(Chip kind) {
    return kind == Chip::Rf5c68 || kind == Chip::Rf5c164 ? 0x10000u : kind == Chip::Y8950 ? kY8950RamBytes : 0u;
}
} // namespace

size_t Player::ram_need(const Info& info) {
    size_t n = 0;
    for (uint32_t i = 0; i < info.count; i++) {
        n += chip_ram_bytes(info.chips[i].kind);
    }
    return n;
}

// Виды POKEY в файле: разряд 0 - MAME, 1 - PokeyHw.
uint32_t pokey_kinds(const Info& info) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < info.count; i++) {
        k |= info.chips[i].kind == Chip::Pokey ? 1u : info.chips[i].kind == Chip::PokeyHw ? 2u : 0u;
    }
    return k;
}

constexpr size_t kP17Slot = util::align_up(size_t{chips::kPokeyP17Bytes}, size_t{8});

// Буферы батча: файлу из одного SID они не нужны.
size_t scratch_bytes(const Info& info) {
    return info.count == 1 && info.chips[0].kind == Chip::Sid ? 0 : util::align_up(sizeof(Scratch), size_t{8});
}

size_t Player::spare_want(const Info& info) {
    return info.count == 1 && info.chips[0].kind == Chip::Sid ? chips::SidMixes::bytes(chips::SidMixes::kSlots) : 0;
}

size_t Player::memory_need(const Info& info) {
    const uint32_t pk = pokey_kinds(info);
    size_t n          = scratch_bytes(info) + kP17Slot * ((pk & 1u) + (pk >> 1));
    for (uint32_t i = 0; i < info.count; i++) {
        n += chip_bytes(info.chips[i]);
    }
    return n;
}

bool Player::open(const uint8_t* data, uint32_t size, void* mem, size_t mem_bytes, uint32_t loops, util::ServiceFn service, void* user) {
    if (!parse(data, size, info_)) return false;
    drop_unused(data, size, info_, service, user);
    data_  = data;
    size_  = size;
    loops_ = loops;
    return setup(mem, mem_bytes);
}

bool Player::open_loading(const uint8_t* data, uint32_t size, const std::atomic<uint32_t>* ready, void* mem, size_t mem_bytes, uint32_t loops) {
    if (!parse(data, size, info_)) return false;
    data_  = data;
    size_  = size;
    loops_ = loops;
    ready_ = ready;
    return setup(mem, mem_bytes);
}

bool Player::setup(void* mem, size_t mem_bytes) {
    if (info_.count == 0 || mem == nullptr || mem_bytes < memory_need(info_)) return false;
    blocks_.data        = data_;
    cursor_             = Cursor{};
    cursor_.pos         = info_.data_start;
    auto* at            = static_cast<uint8_t*>(mem);
    const size_t batch  = scratch_bytes(info_);
    auto* const sc      = batch != 0 ? new (at) Scratch() : nullptr;
    size_t ram_used     = 0;
    at                 += batch;
    const uint32_t pk   = pokey_kinds(info_);
    if ((pk & 1u) != 0) {
        chips::Pokey::fill_p17(at);
        sc->pokey_p17  = at;
        at            += kP17Slot;
    }
    if ((pk & 2u) != 0) {
        chips::PokeyHw::fill_p17(at);
        sc->pokey_hw_p17  = at;
        at               += kP17Slot;
    }
    for (uint32_t i = 0; i < info_.count; i++) {
        ChipSpec& s = info_.chips[i];
        if (s.kind == Chip::Ay8910 || s.kind == Chip::Ym2203) s.layout = ay_layout_;
        const Unit base{s, (kind_info(s.kind).gain * s.volume) >> 8, sc, &fm_pieces_};
        units_[i] = visit(s.kind, static_cast<void*>(at), [&](auto* c) -> Unit* { return make(c, base, blocks_); });
        // Память чипа в PSRAM - по порядку чипов, как её считает ram_need.
        const size_t ram_of = chip_ram_bytes(s.kind);
        if (ram_of != 0 && ram_ != nullptr && ram_used + ram_of <= ram_bytes_) {
            units_[i]->ram  = ram_ + ram_used;
            ram_used       += ram_of;
        }
        // Рип NSF: отсчёты DMC - из памяти машины.
        if (s.kind == Chip::NesApu && ram_bytes_ >= 0x10000u) units_[i]->ram = ram_;
        at += chip_bytes(s);
    }
    return true;
}

bool Player::open_feed(uint8_t* buf, uint32_t used, uint32_t cap, const Feed& feed, void* mem, size_t mem_bytes) {
    if (!open(buf, used, mem, mem_bytes, 1)) return false;
    feed_     = feed;
    feed_buf_ = buf;
    feed_cap_ = cap;
    ahead_    = 0;
    return true;
}

} // namespace soundsinth::vgm
