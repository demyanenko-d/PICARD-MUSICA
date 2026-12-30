// SPDX-License-Identifier: MIT
// Загрузчик Adlib Tracker II (a2m.h).

#include <cstring>
#include <new>

#include "core/chiptune/a2m.h"

#include "util/le_bytes.h"
#include "core/chiptune/a2m_unpack.h"

namespace soundsinth::chiptune {

using util::le16;
using util::le32;

namespace {

constexpr char kDamaged[] = "the Adlib Tracker II module is damaged";
constexpr char kNoRoom[]  = "the Adlib Tracker II module does not fit PSRAM";

constexpr char kSign[]        = "_A2module_";
constexpr char kTinySign[]    = "_A2tiny_module_";
constexpr uint32_t kSignBytes = 10, kTinySignBytes = 15, kCrcBytes = 4;
constexpr uint32_t kLastVersion = 14;
constexpr uint32_t kMaxBlocks   = 21;
constexpr uint32_t kOldRows     = 64;
constexpr uint8_t kJump         = 0x80;

// Распакованная песня A2M: версии 1-8 и 9-14.
constexpr uint32_t kOldSongBytes = 11717, kSongBytes = 1138338;
constexpr uint32_t kOldInstruments = 250, kInstruments = 255;
constexpr uint32_t kOldInstrumentsAt = 8336, kOldOrderAt = 11586;
constexpr uint32_t kInstrumentsAt = 11051, kMacrosAt = 14621, kTablesAt = 991526, kOrderAt = 1124381, kColumnsAt = 1130042;
// Поля за списком позиций: темп, скорость, флаги, строки, дорожки, ускорение
// макросов, пары, замки.
constexpr uint32_t kFieldsAt = kOrderAt + 128;
// A2T: перед инструментами версий 12-14 - флаги пар и резерв, у 14 ещё темп.
constexpr uint32_t kReservedBytes = 129 + 1024, kBpmBytes = 3;

// Эффекты нового набора, нужные при переводе старых.
constexpr uint8_t kModulator = 9, kSlide = 10, kCarrier = 18, kWaves = 19, kFineSlide = 20, kRetrig = 21;
constexpr uint8_t kZ = 35, kAnd = 36;
constexpr uint8_t kOldFineTune = 22; // версии 5-8

// Эффекты версий 1-4; carrier - дальше огибающая меняется у несущей.
void convert(uint8_t& fx, uint8_t& val, bool& carrier) {
    static constexpr uint8_t kSame[15] = {0, 1, 2, 7, 8, 3, 5, 4, 6, 0, 12, 13, 11, 15, 14};
    static constexpr struct {
        uint8_t fx, high, up; // up - сдвиг полубайта
    } kExtended[16] = {{kZ, 0x00, 0},      {kZ, 0x10, 0}, {0, 0, 0},     {kAnd, 0x40, 0}, {kAnd, 0x50, 0}, {kSlide, 0, 4}, {kSlide, 0, 0}, {kFineSlide, 0, 4},
                       {kFineSlide, 0, 0}, {0, 0, 0},     {kZ, 0x20, 0}, {kZ, 0x30, 0},   {kZ, 0x40, 0},   {kZ, 0x50, 0},  {kZ, 0xa0, 0},  {0, 0, 0}};
    static constexpr uint8_t kSwitches[10] = {0xf0, 0xf2, 0xf3, 0xf4, 0xf5, 0, 0, 0xf7, 0xf6, 0xf8};
    const uint32_t x = val >> 4, y = val & 15u;
    if (fx == 9) {
        fx  = x != 0 ? kCarrier : y != 0 ? kModulator : uint8_t{0};
        val = static_cast<uint8_t>(val != 0 ? (x != 0 ? x : y) * 4u + 3u : 0u);
    } else if (fx < 15) {
        fx = kSame[fx];
    } else if (fx > 15) {
        fx = val = 0;
    } else if (x == 2) {
        fx  = kWaves;
        val = static_cast<uint8_t>(y < 4 ? y << 4 | 15u : 0xf0u | (y - 4u));
    } else if (x == 9) {
        fx  = kRetrig;
        val = static_cast<uint8_t>(y + 1u);
    } else if (x == 15) {
        if (y == 5 || y == 6) carrier = y == 5;
        val = y < 10 ? kSwitches[y] : uint8_t{0};
        fx  = val != 0 ? kZ : uint8_t{0};
    } else {
        const auto& e = kExtended[x];
        fx            = e.fx;
        val           = static_cast<uint8_t>((e.high + (carrier && x >= 10 && x <= 13 ? 0x40u : 0u)) | y << e.up);
    }
}

} // namespace

// Блоки файла: длины и распаковка подряд.
struct A2m::Loader {
    A2m& m;
    const Room& room;
    const uint8_t* at;
    const uint8_t* end;
    util::ServiceFn service;
    void* user;
    uint32_t* work              = nullptr;
    uint32_t next               = 0;
    uint32_t length[kMaxBlocks] = {};

    // Таблица длин из n слов по size байт; действуют первые used.
    bool lengths(uint32_t n, uint32_t size, uint32_t used) {
        if (static_cast<uint32_t>(end - at) < n * size) return false;
        for (uint32_t i = 0; i < n; ++i, at += size) {
            if (i < used) length[i] = size == 2 ? le16(at) : le32(at);
        }
        work = room.get<uint32_t>(kA2mUnpackWords);
        return true;
    }
    // Очередной блок в out, остаток - нули.
    bool unpack(uint8_t* out, uint32_t cap) {
        const uint32_t n = length[next++];
        if (n > static_cast<uint32_t>(end - at)) return false;
        if (service != nullptr) service(user);
        // Обнуляется только недописанное: блок - до 1.1 МБ PSRAM.
        const uint32_t got = n != 0 ? a2m_unpack(m.version_, at, n, out, cap, work) : 0u;
        std::memset(out + got, 0, cap - got);
        at += n;
        return true;
    }
    const uint8_t* block(uint32_t cap, const char*& why) {
        uint8_t* const out = room.get<uint8_t>(cap);
        if (out == nullptr) {
            why = kNoRoom;
        } else if (!unpack(out, cap)) {
            why = kDamaged;
        }
        return out;
    }
    bool old() const { return m.version_ < 9; }

    void instruments(const uint8_t* p) {
        m.insts_at_   = p;
        m.inst_bytes_ = old() ? kOldInstrument : kInstrument;
        m.insts_      = old() ? kOldInstruments : kInstruments;
    }
    void order(const uint8_t* p) { std::memcpy(m.order_, p, kOrders); }
    // Флаги, строки, дорожки, ускорение макросов, пары, замки.
    void fields(const uint8_t* p) {
        m.flags_   = p[0];
        m.rows_    = le16(p + 1);
        m.tracks_  = p[3];
        m.speedup_ = le16(p + 4);
        if (m.version_ < 10) return;
        m.pairs_ = p[6];
        std::memcpy(m.locks_, p + 7, kTracks);
    }
    const char* song();
    const char* tiny();
    const char* patterns(uint32_t count);
};

const char* A2m::Loader::song() {
    const char* why = nullptr;
    if (!(old() ? lengths(m.version_ < 5 ? 5 : 9, 2, m.patterns_ / (m.version_ < 5 ? 16u : 8u) + 2u) : lengths(17, 4, 17))) return kDamaged;
    if (work == nullptr) return kNoRoom;
    const uint8_t* const p = block(old() ? kOldSongBytes : kSongBytes, why);
    if (why != nullptr) return why;
    for (uint32_t i = 0; i < kTextBytes - 1u; ++i) {
        if (i < p[0]) m.title_[i] = static_cast<char>(p[1u + i]);
        if (i < p[kTextBytes]) m.author_[i] = static_cast<char>(p[kTextBytes + 1u + i]);
    }
    const uint8_t* const order_at = p + (old() ? kOldOrderAt : kOrderAt);
    order(order_at);
    m.song_tempo_ = order_at[kOrders];
    m.song_speed_ = order_at[kOrders + 1u];
    if (old()) {
        instruments(p + kOldInstrumentsAt);
        if (m.version_ > 4) m.flags_ = order_at[kOrders + 2u];
    } else {
        instruments(p + kInstrumentsAt);
        fields(p + kFieldsAt + 2u);
        m.macros_ = p + kMacrosAt;
        m.tables_ = p + kTablesAt;
        m.off_    = p + kColumnsAt;
    }
    return nullptr;
}

const char* A2m::Loader::tiny() {
    const uint32_t v = m.version_;
    if (end - at < 2) return kDamaged;
    m.song_tempo_        = at[0];
    m.song_speed_        = at[1];
    at                  += 2;
    const uint32_t head  = v < 5 ? 0u : v < 9 ? 1u : v < 10 ? 6u : 27u;
    if (static_cast<uint32_t>(end - at) < head) return kDamaged;
    if (v >= 9) {
        fields(at);
    } else if (v >= 5) {
        m.flags_ = at[0];
    }
    at                    += head;
    const uint32_t blocks  = v < 5 ? 6u : v < 9 ? 10u : v < 11 ? 20u : 21u;
    if (!lengths(blocks, old() ? 2 : 4, blocks)) return kDamaged;
    if (work == nullptr) return kNoRoom;

    const char* why       = nullptr;
    const uint32_t before = v < 12 ? 0u : kReservedBytes + (v == 14 ? kBpmBytes : 0u);
    const uint8_t* p      = block(before + (old() ? kOldInstruments * kOldInstrument : kInstruments * kInstrument), why);
    if (why != nullptr) return why;
    instruments(p + before);
    if (!old()) {
        m.macros_ = block(kInstruments * kMacroBytes, why);
        if (why == nullptr) m.tables_ = block(kInstruments * kTableBytes, why);
        if (why == nullptr && v >= 11) m.off_ = block(kInstruments * kColumns, why);
        if (why != nullptr) return why;
    }
    // Короткий список позиций кончается переходом на начало.
    const uint32_t bytes = length[next];
    if (bytes > static_cast<uint32_t>(end - at)) return kDamaged;
    std::memset(m.order_, kJump, kOrders);
    a2m_unpack(v, at, bytes, m.order_, kOrders, work);
    at += bytes;
    ++next;
    return nullptr;
}

const char* A2m::Loader::patterns(uint32_t count) {
    const uint32_t group = m.version_ < 5 ? 16u : 8u; // паттернов в блоке
    const uint32_t width = m.version_ < 5 ? 9u : old() ? 18u : kTracks;
    const uint32_t rows = old() ? kOldRows : kMaxRows, cell = old() ? 4u : 6u;
    // У версий 1-4 ячейки идут строками, дальше - дорожками.
    const uint32_t row_step = m.version_ < 5 ? width * cell : cell, track_step = m.version_ < 5 ? cell : rows * cell;
    const uint32_t bytes = width * rows * cell;

    m.events_           = room.get<Event>(count * m.tracks_ * m.rows_);
    uint8_t* const temp = room.get<uint8_t>(group * bytes);
    if (m.events_ == nullptr || temp == nullptr) return kNoRoom;
    bool carrier[kTracks] = {};
    Event* e              = m.events_;
    for (uint32_t p = 0; p < count; ++p) {
        if (p % group == 0) {
            if (next >= kMaxBlocks || !unpack(temp, group * bytes)) return kDamaged;
        }
        for (uint32_t t = 0; t < m.tracks_; ++t) {
            const uint8_t* c = temp + p % group * bytes + t * track_step;
            for (uint32_t r = 0; r < m.rows_; ++r, c += row_step, ++e) {
                *e = {c[0], c[1], {{c[2], c[3]}, {}}};
                if (!old()) {
                    e->cmd[1] = {c[4], c[5]};
                } else if (m.version_ < 5) {
                    convert(e->cmd[0].fx, e->cmd[0].val, carrier[t]);
                } else if (c[2] == kOldFineTune) {
                    e->cmd[0] = {kAnd, static_cast<uint8_t>(c[3] > 15 ? 0x40u | c[3] >> 4 : 0x50u | c[3])};
                }
            }
        }
    }
    m.patterns_ = count;
    return nullptr;
}

bool A2m::sniff(const uint8_t* d, uint32_t avail) {
    uint32_t version = 0;
    if (avail > kSignBytes + kCrcBytes && std::memcmp(d, kSign, kSignBytes) == 0) version = d[kSignBytes + kCrcBytes];
    if (avail > kTinySignBytes + kCrcBytes && std::memcmp(d, kTinySign, kTinySignBytes) == 0) version = d[kTinySignBytes + kCrcBytes];
    return version != 0 && version <= kLastVersion;
}

const char* A2m::open(const uint8_t* d, uint32_t size, const Room& room, util::ServiceFn service, void* user) {
    new (this) A2m();
    const bool tiny        = d[3] == kTinySign[3];
    const uint8_t* const p = d + (tiny ? kTinySignBytes : kSignBytes) + kCrcBytes;
    if (size < static_cast<uint32_t>(p - d) + 2u) return kDamaged;
    format_   = tiny ? "A2T" : "A2M";
    version_  = p[0];
    patterns_ = p[1];
    tracks_   = version_ < 5 ? 9 : 18;
    Loader l{*this, room, p + 2, d + size, service, user};
    if (const char* const why = tiny ? l.tiny() : l.song(); why != nullptr) return why;
    if (rows_ == 0 || rows_ > kMaxRows || tracks_ == 0 || tracks_ > kTracks) return kDamaged;
    const uint32_t most = version_ < 9 ? 64u : kOrders;
    if (const char* const why = l.patterns(patterns_ < most ? patterns_ : most); why != nullptr) return why;
    loops_left_ = room.get<uint8_t>(kTracks * kMaxRows);
    if (loops_left_ == nullptr) return kNoRoom;
    if (song_tempo_ == 0) song_tempo_ = 50;
    if (speedup_ == 0) speedup_ = 1;
    return set_order(0) ? nullptr : "the Adlib Tracker II module has no order to play";
}

} // namespace soundsinth::chiptune
