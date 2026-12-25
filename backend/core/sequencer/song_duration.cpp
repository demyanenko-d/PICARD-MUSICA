// SPDX-License-Identifier: MIT
#include "core/sequencer/song_duration.h"

#include <cstring>
#include <new>
#include <type_traits>

#include "util/service.h"

namespace soundsinth::engine {

namespace {

// Позиции order ещё не было.
constexpr uint16_t kNoOrderPos = 0xffffu;

// Отметки посещённых (order_pos, row) - битовый массив в буфере
// вызывающего, без кучи: std::set берёт около 28 байт на каждую новую пару
// без предела, а на RP2350 после статических арен куча почти пустая -
// длинный трек роняет pico-sdk в "*** PANIC *** Out of memory".
//
// Пределы 256 x 256; позиции за ними (у .mid бывает больше 256) не
// отмечаются, общий предохранитель - kTickGuard.
constexpr uint32_t kVisitedOrderBound = 256;
constexpr uint32_t kVisitedRowBound   = 256;
constexpr uint32_t kVisitedBits       = kVisitedOrderBound * kVisitedRowBound; // 65536 бит = 8192 байта

// true, если (order_pos, row) уже была отмечена (бит взводится в любом случае).
bool visited_test_and_set(uint8_t* bits, uint16_t order_pos, uint16_t row) {
    if (order_pos >= kVisitedOrderBound || row >= kVisitedRowBound) return false;
    const uint32_t idx  = static_cast<uint32_t>(order_pos) * kVisitedRowBound + row;
    uint8_t& byte       = bits[idx / 8];
    const uint8_t mask  = static_cast<uint8_t>(1u << (idx % 8));
    const bool was_set  = (byte & mask) != 0;
    byte               |= mask;
    return was_set;
}

// Строки, пройденные при идущих петлях: отпечаток (order_pos, row,
// состояние счётчиков) в открытой адресации, 0 - пустой слот. OpenMPT
// RowVisitor хранит на строку набор состояний; заполненная на 3/4 таблица
// новых не берёт, строка тогда повтором не считается.
constexpr uint32_t kLoopStateSlots = kLoopStateScratchBytes / sizeof(uint32_t);

// Хеш ненулевых счётчиков петель (FNV-1a по каналу и счётчику); 0 - петель нет.
uint32_t loop_state_hash(const PlayState& ps) {
    uint32_t h   = 2166136261u;
    bool any     = false;
    uint32_t idx = 0;
    for (uint8_t counter : ps.loop_counter) {
        if (counter != 0) {
            h   = (h ^ idx) * 16777619u;
            h   = (h ^ counter) * 16777619u;
            any = true;
        }
        ++idx;
    }
    return any ? h : 0;
}

// true, если строка с этим состоянием уже была.
bool loop_state_test_and_set(uint32_t* slots, uint32_t& used, uint16_t order_pos, uint16_t row, uint32_t state) {
    uint32_t fp = (state ^ (static_cast<uint32_t>(order_pos) << 16 | row)) * 2654435761u;
    fp          = (fp ^ (fp >> 15)) | 1u;
    for (uint32_t i = fp % kLoopStateSlots;; i = (i + 1) % kLoopStateSlots) {
        if (slots[i] == fp) return true;
        if (slots[i] == 0) {
            if (used < kLoopStateSlots / 4 * 3) {
                slots[i] = fp;
                ++used;
            }
            return false;
        }
    }
}

// Раскладка буфера: отметки, отпечатки, за ними PlayState. false - буфер
// мал или не выровнен.
bool split_scratch(uint8_t* scratch, uint32_t scratch_bytes, uint8_t*& visited_bits_out, uint32_t*& loop_states_out, PlayState*& ps_out) {
    if (scratch == nullptr || scratch_bytes < kDurationScratchBytes) return false;
    if (reinterpret_cast<uintptr_t>(scratch) % alignof(PlayState) != 0) return false;
    visited_bits_out = scratch;
    std::memset(scratch, 0, kVisitedScratchBytes + kLoopStateScratchBytes);
    loop_states_out = reinterpret_cast<uint32_t*>(scratch + kVisitedScratchBytes);
    ps_out          = new (scratch + kVisitedScratchBytes + kLoopStateScratchBytes) PlayState();
    return true;
}

static_assert(kVisitedBits / 8 == kVisitedScratchBytes, "the size of the marks disagrees with the one declared in the .h");
static_assert((kVisitedScratchBytes + kLoopStateScratchBytes) % alignof(PlayState) == 0, "PlayState after the marks is not aligned");
static_assert(std::is_trivially_destructible_v<PlayState>, "PlayState in the buffer is not destroyed");

// Предел числа тиков - защита от вырожденных файлов, где цикл (order_pos,
// row) практически не замыкается: лучше остановиться с большой длиной, чем
// зависнуть. 20 млн тиков - больше 50 часов при tempo 255.
constexpr uint64_t kTickGuard = 20'000'000;

// Строк при идущих петлях за весь проход, как allowedPatternLoopComplexity у
// OpenMPT: вложенные петли, которые не замыкаются.
constexpr uint32_t kRowsInLoopsLimit = 32768;

// Отметки ставятся на настоящей смене строки (on_new_row): повтор строки
// Pattern Delay её не читает.
struct WalkCtx {
    RowObserver on_row        = nullptr;
    void* on_row_user         = nullptr;
    uint8_t* visited_bits     = nullptr;
    uint32_t* loop_states     = nullptr;
    uint32_t loop_states_used = 0;
    const PlayState* ps       = nullptr;
    uint16_t prev_order_pos   = kNoOrderPos;
    uint32_t rows_in_loops    = 0;
    uint64_t frames           = 0; // отсчётов до текущей строки
    DurationStats stats;
};

void walk_row(void* user, const soundsinth::model::PatternCell* cells, uint8_t channel_count) {
    WalkCtx& c          = *static_cast<WalkCtx*>(user);
    const PlayState& ps = *c.ps;
    ++c.stats.rows;
    if (c.on_row != nullptr) {
        c.on_row(c.on_row_user, cells, channel_count, ps.order_pos, c.frames > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(c.frames));
    }
    // Граница позиции: обслужить цикл Core1.
    if (ps.order_pos != c.prev_order_pos) util::serve_long_work();
    // Повтор - строка, пройденная при том же состоянии счётчиков петель (как
    // у OpenMPT RowVisitor): при нулевых счётчиках - отметки, при идущих
    // петлях - отпечатки; от бесконечного хода - предел строк внутри петель.
    if (const uint32_t state = loop_state_hash(ps); state != 0) {
        if (loop_state_test_and_set(c.loop_states, c.loop_states_used, ps.order_pos, ps.row, state)) {
            c.stats.stop = DurationStop::Repeat;
        } else if (++c.rows_in_loops > kRowsInLoopsLimit) {
            c.stats.stop = DurationStop::RowLimit;
        }
    } else if (visited_test_and_set(c.visited_bits, ps.order_pos, ps.row)) {
        c.stats.stop = DurationStop::Repeat;
    }
    if (c.stats.stop == DurationStop::None && c.prev_order_pos != kNoOrderPos && ps.order_pos < c.prev_order_pos) c.stats.position_goes_back = true;
    c.stats.stop_order_pos = ps.order_pos;
    c.stats.stop_row       = ps.row;
    c.prev_order_pos       = ps.order_pos;
}

struct WalkResult {
    uint64_t frames    = 0;
    uint16_t positions = 0; // сколько позиций order вошло, стартовая - первая
    DurationStats stats;
};

// Один проход секвенсора: до повтора пройденной (order_pos, row) - цикл
// замкнулся, дальше повтор, - до конца песни или до frame_limit отсчётов.
// Буфер не годится или воспроизводимых позиций нет - {0, 0}.
WalkResult walk(const soundsinth::model::Song& song, memory::PsramStore& psram, uint8_t* scratch, uint32_t scratch_bytes, uint64_t frame_limit,
                RowObserver on_row = nullptr, void* on_row_user = nullptr) {
    WalkCtx c;
    c.on_row       = on_row;
    c.on_row_user  = on_row_user;
    PlayState* psp = nullptr;
    if (!split_scratch(scratch, scratch_bytes, c.visited_bits, c.loop_states, psp)) return {};
    c.ps          = psp;
    PlayState& ps = *psp;
    if (!sequencer_init(song, psram, ps, &walk_row, &c)) return {};
    c.stats.stop = DurationStop::None;

    WalkResult r;
    // Тик 0 строки 0 длительность получил в sequencer_init, движок его играет.
    r.frames          = ps.last_tick_samples;
    r.positions       = 1;
    uint16_t last_pos = ps.order_pos;
    uint64_t guard    = 0;
    for (; guard < kTickGuard && r.frames < frame_limit; ++guard) {
        ++c.stats.ticks;
        c.frames = r.frames;
        if (!sequencer_tick(song, psram, ps, &walk_row, &c)) {
            c.stats.stop = DurationStop::SongEnd;
            break;
        }
        // Тик, на котором прочитана строка повтора, - уже второй проход:
        // посещённая строка не прибавляется.
        if (c.stats.stop != DurationStop::None) break;
        r.frames += ps.last_tick_samples;
        if (ps.order_pos != last_pos) {
            last_pos = ps.order_pos;
            ++r.positions;
        }
    }
    if (c.stats.stop == DurationStop::None) {
        c.stats.stop = guard >= kTickGuard ? DurationStop::TickGuard : DurationStop::FrameLimit;
    }
    r.stats = c.stats;
    return r;
}

} // namespace

uint32_t compute_song_total_frames(const soundsinth::model::Song& song, memory::PsramStore& psram, uint8_t* scratch, uint32_t scratch_bytes,
                                   DurationStats* stats, RowObserver on_row, void* on_row_user) {
    const WalkResult r = walk(song, psram, scratch, scratch_bytes, UINT64_MAX, on_row, on_row_user);
    if (stats != nullptr) *stats = r.stats;
    return r.frames > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(r.frames);
}

const char* duration_stop_name(DurationStop stop) {
    switch (stop) {
        case DurationStop::Repeat:
            return "repeat";
        case DurationStop::SongEnd:
            return "song end";
        case DurationStop::RowLimit:
            return "row limit";
        case DurationStop::TickGuard:
            return "tick limit";
        case DurationStop::FrameLimit:
            return "frame limit";
        default:
            return "no pass";
    }
}

uint16_t compute_order_positions_in_frames(const soundsinth::model::Song& song, memory::PsramStore& psram, uint8_t* scratch, uint32_t scratch_bytes,
                                           uint32_t frames) {
    return walk(song, psram, scratch, scratch_bytes, frames).positions;
}

} // namespace soundsinth::engine
