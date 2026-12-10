// SPDX-License-Identifier: MIT
#include "util/log_history.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#include "util/crc32.h"

namespace util {

namespace {

// Раскладка области: заголовок, таблица сжатия, сырой блок, кольцо.
struct Header {
    uint32_t magic;
    uint32_t bytes; // размер области: другой - другая раскладка
    uint32_t raw_fill;
    uint32_t head; // куда ляжет следующий сжатый блок
    uint32_t tail; // самый старый
    uint32_t count;
    uint32_t lost;
    uint32_t seq;    // номер следующего сжатого блока
    uint32_t packed; // байт сжатого в кольце
};
constexpr uint32_t kMagic       = 0x32474c50u; // "PLG2"
constexpr uint32_t kHeaderBytes = 64;
static_assert(sizeof(Header) <= kHeaderBytes, "the header fits its place");
constexpr uint32_t kHashBytes = kLzHashEntries * sizeof(uint16_t);
constexpr uint32_t kRingAt    = kHeaderBytes + kHashBytes + kLogRawBytes;
// Запись в кольце: длина сжатого (2 байта), номер блока и CRC32 сжатого (по
// 4), сам блок. Номер и CRC пишутся до того, как блок войдёт в заголовок:
// выгрузка отличит блок от мусора. Длина kWrap - дальше до конца кольца
// пусто, следующая запись - с начала.
constexpr uint32_t kRecordHead = 10;
constexpr uint16_t kWrap       = 0xffffu;
constexpr uint32_t kPackedMax  = lz_bound(kLogRawBytes);
constexpr uint32_t kRecordMax  = kRecordHead + kPackedMax;

uint8_t* s_mem = nullptr;
uint32_t s_ring_bytes;
Header s_h; // рабочая копия; в памяти - её отражение
// Пауза ставится с другого ядра. busy - писатель в памяти истории (байт
// или сжатие), пауза его дожидается. Писателей два - задача логгера и
// прямая печать с любого ядра: busy берётся обменом, второй в это время
// отдаёт байт в потери. Потери - отдельным счётчиком: их считают оба.
std::atomic<bool> s_paused{false};
std::atomic<bool> s_busy{false};
std::atomic<uint32_t> s_lost_paused{0};

Header* mirror() {
    return reinterpret_cast<Header*>(s_mem);
}
uint16_t* hash_table() {
    return reinterpret_cast<uint16_t*>(s_mem + kHeaderBytes);
}
uint8_t* raw() {
    return s_mem + kHeaderBytes + kHashBytes;
}
uint8_t* ring() {
    return s_mem + kRingAt;
}

void publish() {
    *mirror() = s_h;
}

uint16_t get16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0] | (p[1] << 8));
}
uint32_t get32(const uint8_t* p) {
    return p[0] | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
}
void put32(uint8_t* p, uint32_t v) {
    for (uint32_t i = 0; i < 4; ++i) {
        p[i] = static_cast<uint8_t>(v >> (8 * i));
    }
}

// Начало записи с позиции q: хвост кольца короче заголовка записи или
// метка конца - с нуля.
uint32_t record_at(uint32_t q) {
    if (q + kRecordHead > s_ring_bytes || get16(ring() + q) == kWrap) return 0;
    return q;
}

// Запись на q целиком в кольце. false - длина испорчена.
bool record_whole(uint32_t q) {
    const uint32_t n = get16(ring() + q);
    return n <= kPackedMax && q + kRecordHead + n <= s_ring_bytes;
}

// Вытеснить самый старый блок. tail всегда - начало записи.
void drop_oldest() {
    const uint32_t n  = get16(ring() + s_h.tail);
    s_h.packed       -= n;
    s_h.tail         += kRecordHead + n;
    s_h.tail          = --s_h.count == 0 ? s_h.head : record_at(s_h.tail);
}

// Освободить [at, end): вытеснять, пока самый старый блок начинается там.
// Блоки идут от tail по кольцу до head, поэтому за самым старым в этом
// месте лежат только более новые - они уходят следом.
void make_room(uint32_t at, uint32_t end) {
    while (s_h.count != 0 && s_h.tail >= at && s_h.tail < end) {
        drop_oldest();
    }
}

bool header_valid(const Header& h, uint32_t bytes, uint32_t ring_bytes) {
    return h.magic == kMagic && h.bytes == bytes && h.raw_fill <= kLogRawBytes && h.head < ring_bytes && h.tail < ring_bytes &&
           h.count <= ring_bytes / kRecordHead;
}

// Цепочка записей от tail: шапка могла остаться от прерванной публикации.
// Верная цепочка - номера подряд до seq - 1; блоки до первого сбоя (длина,
// номер) остаются, count, head и packed - по ним. За head лежат старые
// записи с верной CRC: без сверки номеров счётчик из порванной шапки взял
// бы и их.
void trim_chain() {
    uint32_t q = s_h.tail, packed = 0, seq0 = 0, k = 0;
    for (; s_h.count != 0 && k < s_ring_bytes / kRecordHead; ++k) {
        if (k != 0 && seq0 + k == s_h.seq) break;
        q = record_at(q);
        if (!record_whole(q)) break;
        const uint32_t seq = get32(ring() + q + 2);
        if (k == 0) seq0 = seq;
        if (seq != seq0 + k || seq >= s_h.seq) break;
        packed += get16(ring() + q);
        q      += kRecordHead + get16(ring() + q);
    }
    s_h.count  = k;
    s_h.head   = k == 0 ? s_h.tail : q;
    s_h.packed = packed;
}

// Байт в сырой блок; сначала - потери, накопленные на паузе.
void put_byte(uint8_t b) {
    if (s_lost_paused.load(std::memory_order_relaxed) != 0) {
        s_h.lost       += s_lost_paused.exchange(0);
        mirror()->lost  = s_h.lost;
    }
    // В отражение - только меняющееся поле: запись идёт на каждый байт.
    if (s_h.raw_fill == kLogRawBytes) {
        mirror()->lost = ++s_h.lost;
    } else {
        raw()[s_h.raw_fill++] = b;
        mirror()->raw_fill    = s_h.raw_fill;
    }
}

// Войти в память истории: false - пауза или другой писатель внутри.
bool enter() {
    if (s_busy.exchange(true, std::memory_order_seq_cst)) return false;
    if (!s_paused.load(std::memory_order_seq_cst)) return true;
    s_busy.store(false, std::memory_order_release);
    return false;
}

void leave() {
    s_busy.store(false, std::memory_order_release);
}

} // namespace

bool log_history_attach(uint8_t* mem, uint32_t bytes) {
    s_mem = nullptr;
    if (mem == nullptr || bytes < kRingAt + 2u * kRecordMax) return false;
    s_mem           = mem;
    s_ring_bytes    = bytes - kRingAt;
    s_h             = *mirror();
    const bool kept = header_valid(s_h, bytes, s_ring_bytes);
    if (kept) {
        trim_chain();
        publish();
    } else {
        log_history_reset();
    }
    return kept;
}

void log_history_reset() {
    if (s_mem == nullptr) return;
    s_h       = Header{};
    s_h.magic = kMagic;
    s_h.bytes = kRingAt + s_ring_bytes;
    s_lost_paused.store(0, std::memory_order_relaxed);
    publish();
}

void log_history_put(uint8_t b) {
    if (s_mem == nullptr) return;
    if (!enter()) {
        s_lost_paused.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    put_byte(b);
    leave();
}

uint32_t log_history_room() {
    if (s_mem == nullptr || s_paused.load(std::memory_order_relaxed)) return UINT32_MAX;
    return kLogRawBytes - s_h.raw_fill;
}

uint32_t log_history_service() {
    if (s_mem == nullptr || s_h.raw_fill != kLogRawBytes || !enter()) return 0;
    // Блок целиком в хвост кольца; не влезает до конца - метка и с начала.
    uint32_t at = s_h.head;
    if (s_ring_bytes - at < kRecordMax) {
        make_room(at, s_ring_bytes);
        if (s_ring_bytes - at >= kRecordHead) {
            ring()[at]     = static_cast<uint8_t>(kWrap);
            ring()[at + 1] = static_cast<uint8_t>(kWrap >> 8);
        }
        at = 0;
    }
    // Пока блок жмётся, отражение не ссылается на его место: вытеснено под
    // худший размер и опубликовано. После - вернуть то, что блок не занял.
    const Header keep = s_h;
    make_room(at, at + kRecordMax);
    publish();
    const uint32_t n = lz_compress(raw(), kLogRawBytes, ring() + at + kRecordHead, kPackedMax, hash_table());
    if (n == 0) {
        s_h.lost += kLogRawBytes; // место испорчено: вытесненное не вернуть
    } else {
        s_h.tail   = keep.tail;
        s_h.count  = keep.count;
        s_h.packed = keep.packed;
        make_room(at, at + kRecordHead + n);
        uint8_t* const r   = ring() + at;
        const uint32_t crc = crc32_update(kCrc32Init, r + kRecordHead, n) ^ kCrc32Init;
        put32(r + 2, s_h.seq++);
        put32(r + 6, crc);
        r[0] = static_cast<uint8_t>(n);
        r[1] = static_cast<uint8_t>(n >> 8);
        if (s_h.count++ == 0) s_h.tail = at;
        s_h.head    = at + kRecordHead + n;
        s_h.packed += n;
    }
    // Сырой блок пуст - последним: оборвись публикация на середине, текст
    // в истории повторится, а не пропадёт.
    s_h.raw_fill = kLogRawBytes;
    publish();
    std::atomic_thread_fence(std::memory_order_release);
    s_h.raw_fill       = 0;
    mirror()->raw_fill = 0;
    leave();
    return n;
}

void log_history_pause(bool on) {
    s_paused.store(on, std::memory_order_seq_cst);
    // Задача логгера на другом ядре уже в памяти истории - дождаться.
    while (on && s_busy.load(std::memory_order_seq_cst)) {
    }
}

LogHistoryInfo log_history_info() {
    LogHistoryInfo i{};
    i.attached = s_mem != nullptr;
    if (!i.attached) return i;
    i.blocks = s_h.count;
    i.text   = s_h.count * kLogRawBytes + s_h.raw_fill;
    i.lost   = s_h.lost + s_lost_paused.load(std::memory_order_relaxed);
    i.packed = s_h.packed;
    i.seq    = s_h.seq;
    return i;
}

bool log_history_dump(bool (*out)(void* user, const uint8_t* p, uint32_t n), void* user, uint8_t* work) {
    if (s_mem == nullptr) return true;
    uint8_t* const packed = work;
    uint8_t* const text   = work + kPackedMax;
    uint32_t q            = s_h.tail;
    char note[64];
    const auto say = [&](const char* fmt, uint32_t v) {
        const int len = std::snprintf(note, sizeof(note), fmt, static_cast<unsigned long>(v));
        return out(user, reinterpret_cast<const uint8_t*>(note), static_cast<uint32_t>(len));
    };
    for (uint32_t k = 0; k < s_h.count; ++k) {
        q = record_at(q);
        // Длина испорчена - дальше идти не по чему; сырой блок выгружается всё равно.
        if (!record_whole(q)) {
            if (!say("\n[log chain broken at block %lu]\n", k)) return false;
            break;
        }
        const uint8_t* r = ring() + q;
        const uint32_t n = get16(r);
        std::memcpy(packed, r + kRecordHead, n);
        const bool whole = (crc32_update(kCrc32Init, packed, n) ^ kCrc32Init) == get32(r + 6);
        const uint32_t t = whole ? lz_decompress(packed, n, text, kLogRawBytes) : 0u;
        // Битый блок - пометка вместо текста, остальные выгружаются.
        if (t != 0 ? !out(user, text, t) : !say("\n[log block %lu damaged]\n", get32(r + 2))) return false;
        q += kRecordHead + n;
    }
    std::memcpy(text, raw(), s_h.raw_fill);
    return s_h.raw_fill == 0 || out(user, text, s_h.raw_fill);
}

} // namespace util
