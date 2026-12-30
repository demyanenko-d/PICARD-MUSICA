// SPDX-License-Identifier: MIT
// Загрузчики трекеров AdLib с общей сеткой (opl_grid.h).

#include "core/chiptune/opl_grid.h"

#include <cstring>
#include <new>

#include "core/chiptune/cff_unpack.h"
#include "core/sample_rate.h"

namespace soundsinth::chiptune {

namespace {

constexpr char kDamaged[] = "the AdLib module is damaged";
constexpr char kNoRoom[]  = "the AdLib module does not fit PSRAM";

constexpr uint16_t kNotesSat[12]   = {340, 363, 385, 408, 432, 458, 485, 514, 544, 577, 611, 647};
constexpr uint16_t kNotesSharp[12] = {363, 385, 408, 432, 458, 485, 514, 544, 577, 611, 647, 686}; // с до-диеза

constexpr uint32_t kSatBytes   = 5;
constexpr char kAmdSign[]      = "<o\xefQU\xeeRoR";
constexpr char kXmsSign[]      = "MaDoKaN96";
constexpr uint32_t kAmdSignAt  = 1062;
constexpr uint32_t kSignBytes  = 9;
constexpr char kCffSign[]      = "<CUD-FM-File>\x1a\xde\xe0";
constexpr uint32_t kCffSignLen = 16;
constexpr char kDtmSign[]      = "DeFy DTM ";
constexpr char kMadSign[]      = "MAD+";
constexpr char kDfmSign[]      = "DFM\x1a";
constexpr char kMtr1Sign[]     = "MTRAC ";
constexpr char kMtr2Sign[]     = "MTRACK NC";
constexpr char kFmcSign[]      = "FMC!";
constexpr uint8_t kDtmRepeat   = 0xd0;
constexpr uint32_t kMtrTimer   = 0x428f;
constexpr uint32_t kTimerHz    = 1193180;

constexpr uint32_t hertz(uint32_t hz) {
    return static_cast<uint32_t>((static_cast<uint64_t>(kSampleRateHz) << 16) / hz);
}

bool is(const uint8_t* d, uint32_t avail, const char* sign, uint32_t n) {
    return avail > n && std::memcmp(d, sign, n) == 0;
}

// Число из n шестнадцатеричных цифр.
uint32_t hex(const uint8_t* p, uint32_t n) {
    uint32_t v = 0;
    for (; n != 0; --n, ++p) {
        const uint32_t c = *p | 0x20u;
        v                = v << 4 | (c >= 'a' && c <= 'f' ? c - 'a' + 10u : c & 15u);
    }
    return v;
}

} // namespace

bool OplGrid::sniff(const uint8_t* d, uint32_t avail) {
    if (is(d, avail, "SAdT", 4)) return d[4] >= 1 && d[4] <= 9;
    if (avail > kAmdSignAt + kSignBytes) {
        const uint8_t* const p = d + kAmdSignAt;
        if (std::memcmp(p, kAmdSign, kSignBytes) == 0 || std::memcmp(p, kXmsSign, kSignBytes) == 0) return true;
    }
    return is(d, avail, kCffSign, kCffSignLen) || is(d, avail, kDtmSign, sizeof(kDtmSign) - 1u) || is(d, avail, kMadSign, 4) || is(d, avail, kDfmSign, 4) ||
           is(d, avail, kMtr1Sign, 6) || is(d, avail, kMtr2Sign, 9) || is(d, avail, kFmcSign, 4);
}

const char* OplGrid::open(const uint8_t* d, uint32_t size, const Room& room) {
    new (this) OplGrid();
    notes_  = kNotesSat;
    tempo_  = 125;
    active_ = ~0u;
    Reader r{d, d + size};
    const char* why = nullptr;
    if (is(d, size, "SAdT", 4)) {
        why = open_sat(r, room);
    } else if (is(d, size, kCffSign, kCffSignLen)) {
        why = open_cff(r, room);
    } else if (is(d, size, kDtmSign, sizeof(kDtmSign) - 1u)) {
        why = open_dtm(r, room);
    } else if (is(d, size, kMadSign, 4)) {
        why = open_mad(r, room);
    } else if (is(d, size, kDfmSign, 4)) {
        why = open_dfm(r, room);
    } else if (is(d, size, kMtr1Sign, 5)) {
        why = open_mtr(r, room);
    } else if (is(d, size, kFmcSign, 4)) {
        why = open_fmc(r, room);
    } else {
        why = open_amd(r, room);
    }
    if (why != nullptr) return why;
    return length_ != 0 && restart_ < length_ ? nullptr : kDamaged;
}

bool OplGrid::make(const Room& room, uint32_t patterns, uint32_t rows, uint32_t channels, uint32_t instruments) {
    patterns_             = patterns;
    rows_                 = rows;
    channels_             = channels;
    insts_                = instruments;
    const uint32_t tracks = patterns * channels, cells = tracks * rows;
    cells_  = room.get<Cell>(cells);
    tracks_ = room.get<uint16_t>(tracks);
    inst_   = room.get<Instrument>(instruments);
    if (cells_ == nullptr || tracks_ == nullptr || inst_ == nullptr) return false;
    std::memset(static_cast<void*>(cells_), 0, cells * sizeof(Cell));
    std::memset(static_cast<void*>(inst_), 0, instruments * sizeof(Instrument));
    for (uint32_t i = 0; i < tracks; ++i) {
        tracks_[i] = static_cast<uint16_t>(i + 1u);
    }
    return true;
}

// order - место в файле регистров C0, пар 20, 60, 80, E0, 40 (модулятор,
// несущая).
void OplGrid::read_instrument(Instrument& i, const uint8_t* p, const InstrumentOrder& order) {
    i.connection = p[order[0]];
    for (uint32_t n = 0; n < 2; ++n) {
        i.mode[n]    = p[order[1 + n]];
        i.attack[n]  = p[order[3 + n]];
        i.sustain[n] = p[order[5 + n]];
        i.wave[n]    = p[order[7 + n]];
        i.level[n]   = p[order[9 + n]];
    }
}

// Строка без управляющих знаков, повторных и крайних пробелов.
void OplGrid::text(char (&out)[kTextBytes], const uint8_t* p, uint32_t n) {
    uint32_t k = 0;
    for (; n != 0 && *p != 0 && k + 1u < kTextBytes; --n, ++p) {
        const bool blank = *p <= ' ' || *p == 0xff;
        if (blank && (k == 0 || out[k - 1u] == ' ')) continue;
        out[k++] = blank ? ' ' : static_cast<char>(*p);
    }
    while (k != 0 && out[k - 1u] == ' ') {
        --k;
    }
    out[k] = '\0';
}

// Расширенная команда ProTracker: x - команда, y - параметр.
void OplGrid::extended(Cell& c) {
    static constexpr uint8_t kFx[9] = {kTremoloDepth, kVibratoDepth, kNone, kRetrigger, kVolumeUp, kVolumeDown, kFineUp, kFineDown, kRowDelay};
    c.fx                            = c.x < 9 ? kFx[c.x] : kNone;
    c.x                             = 0;
}

const char* OplGrid::open_sat(Reader& r, const Room& room) {
    static constexpr uint8_t kFx[16]        = {kArpeggio, kSlideUp, kSlideDown,   kToNote, kVibrato, kToNoteVolume, kVibratoVolume, kNone,
                                               kRelease,  kNone,    kVolumeSlide, kJump,   kVolume,  kBreak,        kNone,          kSpeedTempo};
    static constexpr InstrumentOrder kOrder = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
    static constexpr uint32_t kInstruments = 31, kNames = 29, kNameBytes = 17, kOrders = 128, kPatterns = 64;

    r.skip(4);
    version_                   = r.get();
    format_                    = version_ < 8 ? "SAT" : "SA2";
    const bool old             = version_ < 7;
    const uint32_t inst_bytes  = version_ < 4 ? 11u : 15u;
    const uint8_t* const inst  = r.take(kInstruments * inst_bytes);
    const uint8_t* const names = r.take(kNames * kNameBytes);
    r.skip(3);
    order_ = r.take(kOrders);
    if (version_ == 1) r.skip(127);
    const uint32_t patterns = r.word();
    length_                 = r.get();
    restart_                = r.get();
    const uint32_t tempo    = r.word();
    if (r.done() || patterns == 0 || patterns > kPatterns || length_ > kOrders) return kDamaged;
    if (tempo != 0) tempo_ = static_cast<uint16_t>(old ? tempo * 5u / 2u : tempo); // до версии 7 - Гц
    if (version_ >= 5) arps_ = r.take(512);
    const uint8_t* const tracks = version_ >= 8 ? r.take(kPatterns * kChipChannels) : nullptr;
    if (version_ >= 9) {
        const uint32_t mask = r.word();
        active_             = 0;
        for (uint32_t ch = 0; ch < kChipChannels; ++ch) {
            active_ |= (mask >> (15u - ch) & 1u) << ch;
        }
    }
    if (!make(room, kPatterns, 64, kChipChannels, kInstruments)) return kNoRoom;
    for (uint32_t i = 0; i < kInstruments; ++i) {
        const uint8_t* const p = inst + i * inst_bytes;
        read_instrument(inst_[i], p, kOrder);
        if (version_ >= 4) {
            inst_[i].arp_start = p[11];
            inst_[i].arp_speed = p[12];
        }
    }
    for (uint32_t i = 0; tracks != nullptr && i < kPatterns * kChipChannels; ++i) {
        tracks_[i] = tracks[i];
    }

    // До версии 8 паттерн - строка за строкой, дальше - дорожка за дорожкой.
    const uint32_t up = version_ < 3 ? 24u : version_ < 6 ? 12u : 0u;
    for (uint32_t i = 0; i < kPatterns * kChipChannels * 64u && !r.done(); ++i) {
        const uint32_t row = i / kChipChannels;
        Cell& c            = version_ >= 8 ? cells_[i] : cell(row / 64u * kChipChannels + i % kChipChannels, row % 64u);
        const uint8_t a    = r.get();
        const uint8_t b    = r.get();
        const uint8_t e    = r.get();
        if (old) {
            c   = {static_cast<uint8_t>(a != 0 ? a + up : 0u), b, kFx[e & 15u], r.get(), 0};
            c.y = r.get();
        } else {
            c = {static_cast<uint8_t>(a >> 1), static_cast<uint8_t>((a & 1u) << 4 | b >> 4), kFx[b & 15u], static_cast<uint8_t>(e >> 4),
                 static_cast<uint8_t>(e & 15u)};
        }
    }

    // Название - в кавычках в именах инструментов.
    uint8_t name[64];
    uint32_t n = 0, last = 0;
    bool inside = false;
    for (uint32_t i = 0; i < kNames * kNameBytes && n < sizeof(name); ++i) {
        const uint8_t c = i % kNameBytes == 0 ? uint8_t{' '} : names[i];
        if (inside) {
            if (c == '"') last = n;
            name[n++] = c != 0 ? c : uint8_t{' '};
        }
        inside = inside || c == '"';
    }
    text(title_, name, last);
    return nullptr;
}

const char* OplGrid::open_amd(Reader& r, const Room& room) {
    static constexpr uint8_t kFx[10] = {kArpeggio, kSlideUp, kSlideDown, kOneVolume, kLoudness, kJump, kBreak, kSpeedOrTempo, kToNote, kNone};
    // Громкость команды 4.
    static constexpr uint8_t kLevels[64]    = {0x00, 0x00, 0x00, 0x01, 0x01, 0x02, 0x02, 0x03, 0x03, 0x04, 0x04, 0x05, 0x05, 0x06, 0x06, 0x07,
                                               0x07, 0x08, 0x09, 0x09, 0x0a, 0x0a, 0x0b, 0x0c, 0x0c, 0x0d, 0x0e, 0x0e, 0x0f, 0x10, 0x10, 0x11,
                                               0x12, 0x13, 0x14, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x1f, 0x21,
                                               0x22, 0x23, 0x25, 0x26, 0x28, 0x29, 0x2b, 0x2d, 0x2e, 0x30, 0x32, 0x35, 0x37, 0x3a, 0x3c, 0x3f};
    static constexpr InstrumentOrder kOrder = {33, 23, 28, 25, 30, 26, 31, 27, 32, 24, 29};
    static constexpr uint32_t kInstruments = 26, kInstrumentBytes = 34, kPatterns = 64;

    const uint8_t* const title  = r.take(24);
    const uint8_t* const author = r.take(24);
    const uint8_t* const inst   = r.take(kInstruments * kInstrumentBytes);
    length_                     = r.get();
    const uint32_t patterns     = r.get() + 1u;
    order_                      = r.take(128);
    r.skip(9);
    version_ = r.get();
    if (length_ > 128 || patterns > kPatterns) return kDamaged;
    text(title_, title, 24);
    text(author_, author, 24);
    format_  = "AMD";
    clock_   = Clock::Hertz;
    tempo_   = 50;
    decimal_ = true;
    if (!make(room, kPatterns, 64, kChipChannels, kInstruments)) return kNoRoom;
    for (uint32_t i = 0; i < kInstruments; ++i) {
        read_instrument(inst_[i], inst + i * kInstrumentBytes, kOrder);
    }

    auto read = [&r](Cell& c, uint8_t info) {
        const uint8_t b    = r.get();
        const uint8_t a    = r.get();
        const uint32_t cmd = b & 15u;
        if (cmd == 4) info = kLevels[info < 63 ? info : 63];
        c = {static_cast<uint8_t>(a >> 4 != 0 ? (a >> 1 & 7u) * 12u + (a >> 4) : 0u), static_cast<uint8_t>((a & 1u) << 4 | b >> 4),
             cmd < 10 ? kFx[cmd] : static_cast<uint8_t>(kNone), static_cast<uint8_t>(info / 10u), static_cast<uint8_t>(info % 10u)};
        if (cmd == 9 && (c.x == 2 || c.x == 3)) { // громкость вверх, вниз
            c.fx = kVolumeSlide;
            if (c.x == 2) {
                c.x = c.y;
                c.y = 0;
            } else {
                c.x = 0;
            }
        } else if (cmd == 9) {
            extended(c);
        }
    };
    if (version_ == 0x10) { // без сжатия, строка за строкой
        for (uint32_t i = 0; i < patterns * 64u * kChipChannels && !r.done(); ++i) {
            const uint32_t row = i / kChipChannels;
            read(cell(row / 64u * kChipChannels + i % kChipChannels, row % 64u), r.get() & 0x7fu);
        }
        return nullptr;
    }
    constexpr uint32_t kTracks = kPatterns * kChipChannels;
    for (uint32_t i = 0; i < patterns * kChipChannels; ++i) {
        const uint32_t track = r.word() + 1u;
        tracks_[i]           = static_cast<uint16_t>(track <= kTracks ? track : 0u);
    }
    for (uint32_t count = r.word(); count != 0 && !r.done(); --count) {
        const uint32_t track = r.word();
        for (uint32_t row = 0; row < 64; ++row) {
            const uint8_t info = r.get();
            Cell& c            = cell(track < kTracks ? track : kTracks - 1u, row);
            if ((info & 0x80u) == 0) {
                read(c, info);
            } else if ((info & 0x7fu) != 0) { // пустые ячейки
                row += (info & 0x7fu) - 1u;
            }
        }
    }
    return nullptr;
}

const char* OplGrid::open_cff(Reader& r, const Room& room) {
    static constexpr InstrumentOrder kOrder = {8, 1, 0, 5, 4, 7, 6, 10, 9, 3, 2};
    static constexpr uint32_t kInstruments = 47, kPatterns = 36, kOrders = 64, kSongBytes = 0x669;

    r.skip(kCffSignLen);
    version_             = r.get();
    const uint32_t bytes = r.word();
    const bool packed    = r.get() != 0;
    r.skip(12);
    if (packed) {
        uint8_t* const plain = room.get<uint8_t>(kCffPlainMax);
        uint32_t* const dict = room.get<uint32_t>(kCffDictionary);
        if (plain == nullptr || dict == nullptr) return kNoRoom;
        const uint32_t n = cff_unpack(r.p, bytes < r.left() ? bytes : r.left(), plain, dict);
        r                = {plain, plain + n};
    }
    const uint8_t* const d = r.p;
    if (r.left() < kSongBytes || std::memcmp(d + 0x5e1, "CUD-FM-File - SEND A POSTCARD -", 31) != 0) return kDamaged;
    const uint32_t patterns = d[0x5e0];
    if (patterns == 0 || patterns > kPatterns || r.left() < kSongBytes + patterns * 64u * kChipChannels * 3u) return kDamaged;
    text(title_, d + 0x614, 20);
    text(author_, d + 0x600, 20);
    format_ = "CFF";
    notes_  = kNotesSharp;
    own_    = true;
    order_  = d + 0x628;
    while (length_ < kOrders && (order_[length_] & 0x80u) == 0) {
        ++length_;
    }
    if (!make(room, patterns, 64, kChipChannels, kInstruments)) return kNoRoom;
    for (uint32_t i = 0; i < kInstruments; ++i) {
        read_instrument(inst_[i], d + i * 32u, kOrder);
    }

    r.skip(kSongBytes);
    uint8_t old[kChipChannels] = {}; // последний параметр канала в паттерне
    for (uint32_t i = 0; i < patterns * 64u * kChipChannels; ++i) {
        const uint32_t row = i / kChipChannels, ch = i % kChipChannels;
        if (row % 64u == 0) old[ch] = 0;
        Cell& c            = cell(row / 64u * kChipChannels + ch, row % 64u);
        const uint8_t note = r.get();
        const uint8_t fx   = r.get();
        uint8_t info       = r.get();
        if (info != 0) old[ch] = info;
        c.note = note == 0x6d ? kNoteOff : note;
        c.fx   = kNone;
        switch (fx) {
            case 'I':
                if (info < kInstruments) c.inst = static_cast<uint8_t>(info + 1u);
                break;
            case 'H':
                if (info < 16) c.fx = kTempo;
                info = 125;
                break;
            case 'A':
                c.fx = kSpeed;
                break;
            case 'L':
                c.fx = kBreak;
                break;
            case 'K':
                c.fx = kJump;
                break;
            case 'M':
                c.fx = kDepths;
                break;
            case 'C':
            case 'G':
                c.fx = fx == 'C' ? kModulatorVolume : kCarrierVolume;
                info = static_cast<uint8_t>(63u - info);
                break;
            case 'B':
                c.fx = kWaves;
                info = static_cast<uint8_t>(info << 4 | 15u);
                break;
            case 'E':
            case 'F':
                c.fx = fx == 'E' ? kFineDown : kFineUp;
                info = old[ch];
                break;
            case 'D':
                c.fx = (old[ch] & 15u) != 0 ? kVolumeDown : kVolumeUp;
                info = (old[ch] & 15u) != 0 ? old[ch] : old[ch] >> 4;
                break;
            case 'J':
                c.fx = kArpeggio;
                info = old[ch];
                break;
            default:
                break;
        }
        c.x = info >> 4;
        c.y = info & 15u;
    }
    return nullptr;
}

const char* OplGrid::open_dtm(Reader& r, const Room& room) {
    static constexpr InstrumentOrder kOrder = {8, 1, 0, 5, 4, 7, 6, 10, 9, 3, 2};
    static constexpr uint32_t kOrders = 100, kLines = 16, kMaxInstruments = 128, kPatternBytes = 64 * kChipChannels * 2;

    r.skip(12);
    version_                    = r.get();
    const uint8_t* const title  = r.take(20);
    const uint8_t* const author = r.take(20);
    const uint32_t patterns     = r.get();
    const uint32_t instruments  = r.get() + 1u;
    if (r.done() || version_ != 0x10 || patterns == 0 || instruments < kChipChannels || instruments > kMaxInstruments) return kDamaged;
    text(title_, title, 20);
    text(author_, author, 20);
    for (uint32_t i = 0; i < kLines; ++i) {
        r.skip(r.get()); // описание
    }
    format_ = "DTM";
    clock_  = Clock::Fixed;
    period_ = static_cast<uint32_t>((static_cast<uint64_t>(kSampleRateHz) << 16) * 10u / 182u);
    speed_  = 2;
    notes_  = kNotesSharp;
    own_    = true;
    if (!make(room, patterns, 64, kChipChannels, instruments)) return kNoRoom;
    for (uint32_t i = 0; i < instruments; ++i) {
        r.skip(r.get()); // название
        const uint8_t* const p = r.take(12);
        if (p == nullptr) return kDamaged;
        read_instrument(inst_[i], p, kOrder);
    }
    order_ = r.take(kOrders);
    if (order_ == nullptr) return kDamaged;
    while (length_ < kOrders && (order_[length_] & 0x80u) == 0) {
        ++length_;
    }
    if (length_ < kOrders && order_[length_] != 0xff) restart_ = order_[length_] & 0x7fu;

    for (uint32_t pattern = 0; pattern < patterns; ++pattern) {
        const uint32_t bytes = r.word();
        Reader in{r.p, bytes < r.left() ? r.p + bytes : r.end};
        r.skip(bytes);
        uint8_t first = 0, repeat = 0, value = 0;
        for (uint32_t i = 0; i < kPatternBytes; ++i) {
            for (repeat = repeat != 0 ? static_cast<uint8_t>(repeat - 1u) : uint8_t{0}; repeat == 0;) {
                if (in.done()) return kDamaged;
                value  = in.get();
                repeat = 1;
                if ((value & 0xf0u) != kDtmRepeat) continue;
                repeat = value & 15u;
                value  = in.get();
            }
            if ((i & 1u) == 0) {
                first = value;
                continue;
            }
            const uint32_t at = i / 2u;
            Cell& c           = cell(pattern * kChipChannels + at % kChipChannels, at / kChipChannels);
            const uint8_t x   = value & 15u;
            c.fx              = kNone;
            if (first == 0x80) {
                if (value < instruments) c.inst = static_cast<uint8_t>(value + 1u);
                continue;
            }
            c.note = static_cast<uint8_t>(first != 0 && first != kNoteOff ? first + 1u : first);
            switch (value >> 4) {
                case 0x0:
                    if (x == 1) c.fx = kBreak;
                    break;
                case 0x1:
                    c = {c.note, 0, kSlideCount, x, 0};
                    break;
                case 0x2:
                    c = {c.note, 0, kSlideCount, 0, x};
                    break;
                case 0xa:
                case 0xc:
                    c = {c.note, 0, kCarrierVolume, 3, static_cast<uint8_t>(15u - x)};
                    break;
                case 0xb:
                    c = {c.note, 0, kModulatorVolume, 3, static_cast<uint8_t>(15u - x)};
                    break;
                case 0xf:
                    c = {c.note, 0, kBreak, 0, x};
                    break;
                default:
                    break;
            }
        }
    }
    return nullptr;
}

const char* OplGrid::open_mad(Reader& r, const Room& room) {
    static constexpr InstrumentOrder kOrder = {10, 1, 0, 5, 4, 7, 6, 9, 8, 3, 2};
    static constexpr uint32_t kRows         = 32;

    r.skip(4);
    const uint8_t* const inst = r.take(kChipChannels * 20u);
    r.skip(1);
    length_                 = r.get();
    const uint32_t patterns = r.get();
    const uint32_t rate     = r.get();
    if (r.done() || patterns == 0 || rate == 0) return kDamaged;
    format_ = "MAD";
    clock_  = Clock::Fixed;
    period_ = hertz(rate);
    speed_  = 1;
    own_    = true;
    if (!make(room, patterns, kRows, kChipChannels, kChipChannels)) return kNoRoom;
    for (uint32_t i = 0; i < kChipChannels; ++i) {
        read_instrument(inst_[i], inst + i * 20u + 8u, kOrder);
        inst_[i].connection = 0;
    }
    for (uint32_t i = 0; i < patterns * kRows * kChipChannels; ++i) {
        const uint32_t row                                                 = i / kChipChannels;
        const uint8_t event                                                = r.get();
        cell(row / kRows * kChipChannels + i % kChipChannels, row % kRows) = Cell{event <= 0x60 ? event : uint8_t{0}, 0,
                                                                                  static_cast<uint8_t>(event == 0xff   ? kRelease
                                                                                                       : event == 0xfe ? kBreak
                                                                                                                       : kNone),
                                                                                  0, 0};
    }
    // Позиции в файле - с единицы.
    uint8_t* const order = room.get<uint8_t>(256);
    if (order == nullptr) return kNoRoom;
    for (uint32_t i = 0; i < length_; ++i) {
        order[i] = static_cast<uint8_t>(r.get() - 1u);
    }
    order_ = order;
    return nullptr;
}

const char* OplGrid::open_dfm(Reader& r, const Room& room) {
    static constexpr uint8_t kFx[8]         = {kNone, kNone, kLoudness, kSpeed, kFineUp, kFineDown, kNone, kBreak};
    static constexpr InstrumentOrder kOrder = {10, 0, 1, 4, 5, 6, 7, 8, 9, 2, 3};
    static constexpr uint32_t kInstruments = 32, kNameBytes = 12, kOrders = 128, kPatterns = 64;

    r.skip(4);
    version_                    = r.get() << 8;
    version_                   |= r.get();
    const uint8_t* const title  = r.take(33);
    speed_                      = r.get();
    r.skip(kInstruments * kNameBytes);
    const uint8_t* const inst = r.take(kInstruments * 11u);
    order_                    = r.take(kOrders);
    const uint32_t patterns   = r.get();
    if (r.done() || version_ >= 0x200 || patterns > kPatterns || title[0] > 32) return kDamaged;
    if (speed_ == 0) speed_ = 1;
    text(title_, title + 1, title[0]);
    format_ = "DFM";
    clock_  = Clock::Fixed;
    period_ = hertz(125);
    while (length_ < kOrders && order_[length_] != 0x80) {
        ++length_;
    }
    if (!make(room, kPatterns, 64, kChipChannels, kInstruments)) return kNoRoom;
    for (uint32_t i = 0; i < kInstruments; ++i) {
        read_instrument(inst_[i], inst + i * 11u, kOrder);
    }
    for (uint32_t i = 0; i < patterns; ++i) {
        const uint32_t number = r.get();
        if (number >= patterns) return kDamaged;
        for (uint32_t at = 0; at < 64u * kChipChannels; ++at) {
            Cell& c            = cell(number * kChipChannels + at % kChipChannels, at / kChipChannels);
            const uint8_t note = r.get();
            c                  = {static_cast<uint8_t>((note & 15u) == 15 ? kNoteOff : (note >> 4 & 7u) * 12u + (note & 15u)), 0, kNone, 0, 0};
            if ((note & 0x80u) == 0) continue;
            const uint8_t fx = r.get();
            uint32_t info    = fx & 31u;
            if (fx >> 5 == 1) {
                c.inst = static_cast<uint8_t>(info + 1u);
                continue;
            }
            c.fx = kFx[fx >> 5];
            if (c.fx == kLoudness) info = 63u - info * 2u;
            c.x = static_cast<uint8_t>(info >> 4);
            c.y = info & 15u;
        }
    }
    return nullptr;
}

const char* OplGrid::open_mtr(Reader& r, const Room& room) {
    static constexpr uint8_t kFx[16]           = {kArpeggio, kSlideUp, kSlideDown, kFineUp,     kFineDown, kVolume, kNone, kNone,
                                                  kNone,     kNone,    kNone,      kSpeedTempo, kNone,     kNone,   kNone, kNone};
    static constexpr InstrumentOrder kOrder    = {4, 0, 6, 2, 8, 3, 9, 5, 11, 1, 7};
    static constexpr uint32_t kInstrumentBytes = 64;

    // Числа заголовка - шестнадцатеричным текстом.
    const uint8_t* const head = r.take(50);
    if (head == nullptr) return kDamaged;
    version_                = head[5] == 'K' ? 2 : 1;
    const uint8_t* const at = head + (version_ == 2 ? 10 : 27);
    const uint32_t channels = hex(at, 2) + 1u;
    const uint8_t* const p  = version_ == 2 ? at + 6 : at + 3; // у версии 2 - ещё число цифровых голосов
    const uint32_t patterns = hex(p, 2) + 1u;
    length_                 = hex(p + 3, 2) + 1u;
    uint32_t timer = 0, instruments = 64;
    if (version_ == 2) {
        instruments = hex(p + 6, 2);
        restart_    = hex(p + 9, 2);
        timer       = hex(p + 12, 4);
        if (const uint8_t* const title = r.take(20); title != nullptr) text(title_, title, 20);
    } else {
        restart_ = hex(p + 6, 2);
        text(title_, head + 6, 20);
        timer = r.word();
        r.skip(1);
    }
    if (channels > kChannels || instruments == 0) return kDamaged;
    format_ = "MTR";
    clock_  = Clock::Fixed;
    period_ = hertz(kTimerHz / (timer != 0 && kTimerHz / timer <= kMaxHertz ? timer : kMtrTimer));
    order_  = r.take(256);
    if (order_ == nullptr) return kDamaged;
    if (!make(room, patterns, 64, channels, instruments)) return kNoRoom;
    for (uint32_t i = 0; i < instruments; ++i) {
        const uint8_t* const inst = r.take(kInstrumentBytes);
        if (inst == nullptr) return kDamaged;
        if (inst[20] == 2) read_instrument(inst_[i], inst + 21, kOrder);
    }
    for (uint32_t i = 0; i < patterns * 64u * channels && !r.done(); ++i) {
        const uint32_t row = i / channels;
        Cell& c            = cell(row / 64u * channels + i % channels, row % 64u);
        const uint8_t note = r.get();
        c.note             = static_cast<uint8_t>((note & 15u) + (note >> 4) * 12u);
        c.inst             = r.get() & 63u;
        const uint8_t fx   = r.get() & 15u;
        uint8_t info       = r.get();
        c.fx               = kFx[fx];
        if (c.fx == kVolume) info = static_cast<uint8_t>(info <= 63 ? 63u - info : 63u);
        if (fx == 15 && info == 1) {
            c.fx = kBreak;
            info = 0;
        } else if (fx == 15 && info == 2) {
            c.note = kNoteOff;
            c.inst = 0;
        }
        c.x = info >> 4;
        c.y = info & 15u;
    }
    return nullptr;
}

const char* OplGrid::open_fmc(Reader& r, const Room& room) {
    static constexpr uint8_t kFx[16]       = {kArpeggio, kSlideUp, kSlideDown,  kToNote, kVibrato, kRelease, kNone,      kNone,
                                              kNone,     kNone,    kFastVolume, kJump,   kVolume,  kBreak,   kRetrigger, kSpeedTempo};
    static constexpr uint32_t kInstruments = 32, kInstrumentBytes = 48, kPatterns = 64, kOrders = 256;

    r.skip(4);
    const uint8_t* const title = r.take(21);
    const uint32_t channels    = r.get();
    order_                     = r.take(kOrders);
    r.skip(2);
    const uint8_t* const inst = r.take(kInstruments * kInstrumentBytes);
    if (r.done() || channels == 0 || channels > kChannels) return kDamaged;
    text(title_, title, 20);
    format_ = "FMC";
    clock_  = Clock::Fixed;
    period_ = hertz(50);
    faust_  = true;
    while (length_ < kOrders && order_[length_] < 0xfe) {
        ++length_;
    }
    if (!make(room, kPatterns, 64, channels, kInstruments)) return kNoRoom;
    for (uint32_t i = 0; i < kInstruments; ++i) {
        const uint8_t* p = inst + i * kInstrumentBytes;
        Instrument& to   = inst_[i];
        to.connection    = static_cast<uint8_t>((~p[0] & 1u) | (p[1] & 7u) << 1);
        to.slide         = static_cast<int8_t>(p[26]);
        // Операторы: атака, спад, уровень, затухание, громкость, KSL,
        // множитель, волна, удержание, KSR, вибрато, тремоло.
        for (uint32_t n = 0; n < 2; ++n) {
            const uint8_t* const o = p + 2 + n * 12u;
            to.attack[n]           = static_cast<uint8_t>(o[0] << 4 | (o[1] & 15u));
            to.sustain[n]          = static_cast<uint8_t>((~o[2] & 15u) << 4 | (o[3] & 15u));
            to.level[n]            = static_cast<uint8_t>((~o[4] & 63u) | o[5] << 6);
            to.wave[n]             = o[7] & 3u;
            to.mode[n]             = static_cast<uint8_t>((o[6] & 15u) | (o[8] & 1u) << 5 | (o[9] & 1u) << 4 | (o[10] & 1u) << 6 | (o[11] & 1u) << 7);
        }
    }
    for (uint32_t i = 0; i < kPatterns * channels * 64u && !r.done(); ++i) {
        const uint8_t a = r.get();
        const uint8_t b = r.get();
        const uint8_t e = r.get();
        uint8_t x = e >> 4, y = e & 15u;
        const uint8_t fx = kFx[b & 15u];
        if (fx == kFastVolume) { // обе половины сразу - разница
            const uint8_t both  = x < y ? x : y;
            x                  -= both;
            y                  -= both;
        }
        cells_[i] = {static_cast<uint8_t>(a & 0x7fu), static_cast<uint8_t>((a >> 7 << 4) + (b >> 4) + 1u), fx, x, y};
    }
    return nullptr;
}

} // namespace soundsinth::chiptune
