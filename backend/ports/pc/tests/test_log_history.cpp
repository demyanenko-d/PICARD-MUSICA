// SPDX-License-Identifier: MIT
// Сжатие блока и история журнала: распаковка даёт то же, кольцо держит
// хвост журнала с границы блока, история переживает повторное подключение.
#include "testing.h"

#include <cstdio>
#include <cstring>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "core/memory/psram_store.h"
#include "util/log_history.h"
#include "util/lz_block.h"

namespace {

using namespace util;

// Строки, похожие на журнал платы: одни и те же с меняющимися числами.
std::string log_like(uint32_t lines, uint32_t seed) {
    std::string s;
    char b[200];
    for (uint32_t i = 0; i < lines; ++i) {
        seed = seed * 1103515245u + 12345u;
        switch (i % 4) {
            case 0:
                std::snprintf(b, sizeof(b), "proto: command bytes %u, data bytes %u | porttab[CMD]=20010EF8 val=%u serve_late=0 lost=0\n", seed % 99999u,
                              seed >> 8, seed & 0xffu);
                break;
            case 1:
                std::snprintf(b, sizeof(b), "bus: trap queues lost (polls) rom_trap=0 join=0 route=0 detect=1 | stalls join=0 route=0\n");
                break;
            case 2:
                std::snprintf(b, sizeof(b), "core1: loops per second %u\n", 50000u + seed % 20000u);
                break;
            default:
                std::snprintf(b, sizeof(b), "diag: active_voices=%u peak=%u underrun=0 (+0) load=%u%% budget=80 culled=0\n", seed % 8u, seed % 9u, seed % 30u);
                break;
        }
        s += b;
    }
    return s;
}

void test_lz_round_trip() {
    static uint16_t hash[kLzHashEntries];
    std::vector<uint8_t> packed(lz_bound(kLzBlockMax));
    std::vector<uint8_t> back(kLzBlockMax);
    // Журнал, шум и пустой блок.
    const std::string text = log_like(400, 1).substr(0, 16384);
    std::vector<uint8_t> noise(5000);
    uint32_t r = 7;
    for (uint8_t& b : noise) {
        r = r * 1103515245u + 12345u;
        b = static_cast<uint8_t>(r >> 16);
    }
    const std::vector<std::vector<uint8_t>> inputs = {std::vector<uint8_t>(text.begin(), text.end()), noise, {}, std::vector<uint8_t>(300, 'a')};
    for (const auto& in : inputs) {
        const uint32_t n = lz_compress(in.data(), static_cast<uint32_t>(in.size()), packed.data(), static_cast<uint32_t>(packed.size()), hash);
        CHECK(n != 0);
        CHECK(n <= lz_bound(static_cast<uint32_t>(in.size())));
        const uint32_t m = lz_decompress(packed.data(), n, back.data(), static_cast<uint32_t>(back.size()));
        CHECK_EQ(m, static_cast<uint32_t>(in.size()));
        CHECK(std::equal(in.begin(), in.end(), back.begin()));
    }
    const uint32_t n = lz_compress(reinterpret_cast<const uint8_t*>(text.data()), 16384, packed.data(), static_cast<uint32_t>(packed.size()), hash);
    std::printf("  log text 16384 -> %u bytes\n", static_cast<unsigned>(n));
    CHECK(n < 16384u / 3u);
    // Мало места - отказ, а не порча.
    CHECK_EQ(lz_compress(noise.data(), 5000, packed.data(), 100, hash), 0u);
    // Испорченный вход - отказ.
    const uint8_t bad[] = {0x0f, 'a', 'b', 0x00};
    CHECK_EQ(lz_decompress(bad, sizeof(bad), back.data(), 16), 0u);
}

bool append(void* user, const uint8_t* p, uint32_t n) {
    static_cast<std::string*>(user)->append(reinterpret_cast<const char*>(p), n);
    return true;
}

// Как задача логгера: сжатие, затем кусок 1..64 байта, не больше места в
// сыром блоке.
void feed(const std::string& s, uint32_t seed = 1) {
    size_t at = 0;
    while (at < s.size()) {
        log_history_service();
        seed                = seed * 1103515245u + 12345u;
        uint32_t chunk      = 1u + (seed >> 16) % 64u;
        const uint32_t room = log_history_room();
        if (chunk > room) chunk = room;
        for (uint32_t k = 0; k < chunk && at < s.size(); ++k) {
            log_history_put(static_cast<uint8_t>(s[at++]));
        }
    }
}

constexpr uint32_t kTailAt  = 16; // Header::tail
constexpr uint32_t kCountAt = 20; // Header::count
constexpr uint32_t kRingAt  = 64u + kLzHashEntries * 2u + kLogRawBytes;

uint32_t get32(const std::vector<uint8_t>& m, uint32_t at) {
    uint32_t v = 0;
    std::memcpy(&v, m.data() + at, 4);
    return v;
}

// Выгрузка - хвост текста с границы блока.
bool dump_is_tail(const std::string& text, std::string* out = nullptr) {
    static std::vector<uint8_t> work(kLogDumpWorkBytes);
    std::string d;
    if (!log_history_dump(&append, &d, work.data())) return false;
    if (out != nullptr) *out = d;
    return d.size() == log_history_info().text && d.size() <= text.size() && text.compare(text.size() - d.size(), d.size(), d) == 0 &&
           (text.size() - d.size()) % kLogRawBytes == 0;
}

// Область как на плате, ровно по размеру: за её концом писать некуда.
void test_log_history_ring() {
    const uint32_t bytes = soundsinth::memory::kLogHistoryBytes;
    std::vector<uint8_t> mem(bytes, 0xa5);
    static std::vector<uint8_t> work(kLogDumpWorkBytes);
    CHECK(!log_history_attach(mem.data(), bytes));
    // Около 600 КБ текста: кольцо оборачивается много раз.
    const std::string text = log_like(8000, 3);
    feed(text);
    LogHistoryInfo i = log_history_info();
    CHECK(i.attached);
    CHECK(i.blocks >= 2);
    CHECK_EQ(i.lost, 0u);
    CHECK(i.packed <= bytes - kRingAt);
    std::printf("  history: text %u KB in %u blocks, %u bytes packed\n", static_cast<unsigned>(i.text / 1024u), static_cast<unsigned>(i.blocks),
                static_cast<unsigned>(i.packed));
    std::string out;
    CHECK(dump_is_tail(text, &out));

    // Битый блок: пометка с его номером вместо текста, остальные целы.
    const uint32_t tail             = get32(mem, kTailAt);
    const uint32_t seq              = get32(mem, kRingAt + tail + 2u);
    mem[kRingAt + tail + 10u + 5u] ^= 0x55u;
    std::string broken;
    CHECK(log_history_dump(&append, &broken, work.data()));
    char note[48];
    std::snprintf(note, sizeof(note), "\n[log block %u damaged]\n", static_cast<unsigned>(seq));
    CHECK(broken == note + out.substr(kLogRawBytes));
    mem[kRingAt + tail + 10u + 5u] ^= 0x55u;

    // Перезагрузка: та же память - история продолжается.
    CHECK(log_history_attach(mem.data(), bytes));
    CHECK(dump_is_tail(text));
    feed("after restart\n");
    std::string again;
    CHECK(log_history_dump(&append, &again, work.data()));
    CHECK(again.size() >= 14u && again.compare(again.size() - 14u, 14u, "after restart\n") == 0);

    // Порванная шапка: лишние блоки в счётчике - цепочка их не берёт.
    const LogHistoryInfo before = log_history_info();
    const uint32_t count        = get32(mem, kCountAt);
    const uint32_t more         = count + 3u;
    std::memcpy(mem.data() + kCountAt, &more, 4);
    CHECK(log_history_attach(mem.data(), bytes));
    CHECK_EQ(log_history_info().blocks, before.blocks);
    CHECK_EQ(log_history_info().packed, before.packed);
    // Испорченная длина самой старой записи - цепочка рвётся за ней, сырой
    // блок есть.
    mem[kRingAt + get32(mem, kTailAt)] ^= 0x40u;
    CHECK(log_history_attach(mem.data(), bytes));
    CHECK(log_history_info().blocks <= 1u); // испорченная запись придёт пометкой
    std::string raw_only;
    CHECK(log_history_dump(&append, &raw_only, work.data()));
    CHECK(raw_only.size() >= 14u && raw_only.compare(raw_only.size() - 14u, 14u, "after restart\n") == 0);

    // Пауза - байты в потерях; испорченная метка - история с нуля.
    log_history_pause(true);
    feed("xy");
    log_history_pause(false);
    CHECK_EQ(log_history_info().lost, 2u);
    mem[0] ^= 0xff;
    CHECK(!log_history_attach(mem.data(), bytes));
    CHECK_EQ(log_history_info().text, 0u);
    // Мало памяти - истории нет.
    log_history_attach(mem.data(), 1000);
    CHECK(!log_history_info().attached);
    log_history_attach(nullptr, 0);
}

// Размеры области на байт меньше: обороты кольца - по другим местам, в том
// числе хвост короче заголовка записи и запись без метки конца.
void test_log_history_sizes() {
    const std::string text = log_like(4000, 9);
    for (uint32_t d = 0; d < 16; ++d) {
        const uint32_t bytes = soundsinth::memory::kLogHistoryBytes - d;
        std::vector<uint8_t> mem(bytes, 0x5a);
        log_history_attach(mem.data(), bytes);
        feed(text, d + 1u);
        CHECK_EQ(log_history_info().lost, 0u);
        CHECK(dump_is_tail(text));
    }
    log_history_attach(nullptr, 0);
}

// Пауза против писателя в другом потоке: после возврата паузы область не
// меняется, пока пауза стоит.
void test_log_history_pause_race() {
    const uint32_t bytes = soundsinth::memory::kLogHistoryBytes;
    std::vector<uint8_t> mem(bytes, 0);
    log_history_attach(mem.data(), bytes);
    std::atomic<bool> stop{false};
    std::thread writer([&] {
        const std::string text = log_like(200, 5);
        while (!stop.load()) {
            for (const char c : text) {
                log_history_put(static_cast<uint8_t>(c));
                log_history_service();
            }
        }
    });
    uint32_t moved = 0;
    std::vector<uint8_t> snap(bytes);
    for (uint32_t i = 0; i < 300; ++i) {
        log_history_pause(true);
        std::memcpy(snap.data(), mem.data(), bytes);
        std::this_thread::yield();
        if (std::memcmp(snap.data(), mem.data(), bytes) != 0) ++moved;
        log_history_pause(false);
        std::this_thread::yield();
    }
    stop.store(true);
    writer.join();
    CHECK_EQ(moved, 0u);
    log_history_attach(nullptr, 0);
}

} // namespace

void run_log_history_tests() {
    test_lz_round_trip();
    test_log_history_ring();
    test_log_history_sizes();
    test_log_history_pause_race();
}
