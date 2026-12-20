// SPDX-License-Identifier: MIT
// Фоновая догрузка ядра (progressive_loader): вытеснение отыгравших
// сэмплов и шаг загрузки с упреждением. Отказ здесь на плате - страницы,
// освобождённые под звучащим голосом, то есть мусор в звуке.

#include "testing.h"

#include <cstdio>
#include <memory>

#include "player/load/progressive_loader.h"
#include "player/load/sample_prefetch.h"
#include "core/memory/psram_store.h"
#include "core/memory/sample_cache_catalog.h"
#include "core/memory/track_memory.h"
#include "core/midi/bank_reader.h"

namespace {

using namespace soundsinth;

// Цепочка из n страниц зоны сэмплов.
uint16_t alloc_chain(memory::PsramStore& psram, uint32_t n) {
    uint16_t first = memory::kPageChainEnd, prev = memory::kPageChainEnd;
    for (uint32_t i = 0; i < n; ++i) {
        const uint16_t p = memory::psram_take_page(psram);
        if (p == memory::kPageChainEnd) return first;
        if (prev == memory::kPageChainEnd)
            first = p;
        else
            memory::psram_set_next(psram, prev, p);
        memory::psram_set_next(psram, p, memory::kPageChainEnd);
        prev = p;
    }
    return first;
}

struct Env {
    std::unique_ptr<memory::TrackMemory> mem            = std::make_unique<memory::TrackMemory>();
    std::unique_ptr<player::load::ProgressiveLoader> pl = std::make_unique<player::load::ProgressiveLoader>();
    std::unique_ptr<uint16_t[]> plan_mem                = std::make_unique<uint16_t[]>(3 * player::load::kProgressiveSamplesMax);
    std::atomic<uint32_t> in_use_bits[2]                = {};
    Env() {
        memory::track_memory_create(*mem);
        // Паттернов нет: блок трека отдаётся сэмплам целиком.
        (void)memory::psram_freeze_track_data(mem->psram);
        player::load::progressive_attach_plan(*pl, plan_mem.get());
    }
    ~Env() { memory::track_memory_destroy(*mem); }
    player::load::SamplesInUse in_use(uint16_t bit_count = 64) const { return player::load::SamplesInUse{in_use_bits, bit_count}; }
    // Сэмпл idx резидентен цепочкой из pages страниц, последняя позиция last.
    uint16_t resident(uint16_t idx, uint32_t pages, uint16_t last) {
        const uint16_t first = alloc_chain(mem->psram, pages);
        CHECK(memory::sample_cache_alloc_slot(mem->sample_cache, idx, first) != nullptr);
        pl->arrays.last_use[idx] = last;
        if (pl->plan_count <= idx) pl->plan_count = static_cast<uint16_t>(idx + 1);
        return first;
    }
};

void test_evict_one_branches() {
    std::printf("test_progressive_evict_one_branches\n");
    {
        Env e;
        e.resident(0, 3, 1);
        CHECK(!player::load::progressive_evict_one(*e.pl, *e.mem, 0, e.in_use())); // позиция 0 - вытеснять нечего
        e.pl->no_eviction = true;
        CHECK(!player::load::progressive_evict_one(*e.pl, *e.mem, 5, e.in_use())); // проход назад - вытеснения нет
    }
    {
        Env e;
        e.resident(0, 3, 5);                              // ещё прозвучит
        e.resident(1, 3, player::load::kSampleNeverUsed); // планировщик его не видел
        e.resident(2, 3, 1);                              // держит голос
        e.in_use_bits[0] = 1u << 2;
        CHECK(!player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use()));
        CHECK(!player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use(2))); // индекс за картой - занят
        e.in_use_bits[0]      = 0;
        const uint32_t before = memory::psram_free_page_count(e.mem->psram);
        CHECK(player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use()));
        CHECK(memory::sample_cache_find(e.mem->sample_cache, 2) == nullptr);
        CHECK_EQ(memory::psram_free_page_count(e.mem->psram), before + 3u); // цепочка вернулась
        CHECK_EQ(e.pl->evicted, 1u);
        CHECK(memory::sample_cache_find(e.mem->sample_cache, 0) != nullptr);
    }
    {
        // .mid: две записи делят цепочку - слот снимается, страницы нет.
        Env e;
        const uint16_t first = e.resident(0, 4, 1);
        CHECK(memory::sample_cache_alloc_slot(e.mem->sample_cache, 1, first) != nullptr);
        e.pl->arrays.last_use[1] = 9;
        e.pl->plan_count         = 2;
        const uint32_t before    = memory::psram_free_page_count(e.mem->psram);
        CHECK(player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use()));
        CHECK(memory::sample_cache_find(e.mem->sample_cache, 0) == nullptr);
        CHECK_EQ(memory::psram_free_page_count(e.mem->psram), before);
    }
}

// Карта позиций: расстояние вперёд, через начало песни и свёртка позиций
// в корзины, когда их больше 256.
void test_use_map() {
    std::printf("test_progressive_use_map\n");
    {
        player::load::UseMap m = player::load::use_map_layout(3, 40);
        CHECK_EQ(m.buckets, 40u);
        CHECK_EQ(m.shift, 0u);
        CHECK_EQ(m.words_per_sample, 2u);
        uint32_t words[6] = {};
        m.words           = words;
        player::load::use_map_mark(m, 0, 5);
        player::load::use_map_mark(m, 0, 35);
        CHECK_EQ(player::load::use_map_distance(m, 0, 5), 0u);
        CHECK_EQ(player::load::use_map_distance(m, 0, 6), 29u); // через границу слова
        CHECK_EQ(player::load::use_map_distance(m, 0, 36), 9u); // через начало: 40 - 36 + 5
        CHECK_EQ(player::load::use_map_distance(m, 1, 0), player::load::kUseMapNever);
        CHECK_EQ(player::load::use_map_distance(m, 7, 0), player::load::kUseMapNever); // за картой
    }
    {
        player::load::UseMap m = player::load::use_map_layout(1, 600);
        CHECK_EQ(m.shift, 2u);
        CHECK_EQ(m.buckets, 150u);
        uint32_t words[5] = {};
        m.words           = words;
        player::load::use_map_mark(m, 0, 599);
        CHECK_EQ(player::load::use_map_distance(m, 0, 596), 0u); // та же корзина
        CHECK_EQ(player::load::use_map_distance(m, 0, 0), 149u);
    }
}

// Сэмплов больше ёмкости массивов плана: сборщик не пишет за них. На плате
// за буфером загрузчика лежит PsramStore, и запись за край затирает его base.
void test_plan_collect_stays_in_capacity() {
    std::printf("test_progressive_plan_collect_stays_in_capacity\n");
    constexpr uint16_t kCap   = 10;
    constexpr uint16_t kGuard = 8;
    uint16_t buf[3 * kCap + kGuard];
    for (uint16_t& v : buf)
        v = 0xa5a5;
    soundsinth::model::Song song;
    song.sample_count = 2 * kCap;
    player::load::PlanCollector pc;
    player::load::plan_collect_begin(pc, song, buf, kCap, buf + kCap, buf + 2 * kCap);
    bool intact = true;
    for (uint16_t i = 3 * kCap; i < 3 * kCap + kGuard; ++i)
        intact = intact && buf[i] == 0xa5a5;
    CHECK(intact);
}

// Выбор жертвы по карте: самый дальний по следующему использованию, не
// занятый голосом и нужный позже загружаемого.
void test_evict_farthest() {
    std::printf("test_progressive_evict_farthest\n");
    Env e;
    uint32_t words[8]   = {};
    e.pl->use_map       = player::load::use_map_layout(8, 20);
    e.pl->use_map.words = words;
    e.resident(0, 2, 0);
    e.resident(1, 2, 0);
    e.resident(2, 2, 0);
    player::load::use_map_mark(e.pl->use_map, 0, 4);  // от позиции 3 через 1
    player::load::use_map_mark(e.pl->use_map, 1, 15); // через 12
    player::load::use_map_mark(e.pl->use_map, 2, 1);  // через начало: 20 - 3 + 1 = 18
    player::load::use_map_mark(e.pl->use_map, 5, 10); // загружаемый: через 7
    e.in_use_bits[0] = 1u << 2;
    CHECK(player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use(), 5));
    CHECK(memory::sample_cache_find(e.mem->sample_cache, 1) == nullptr); // 2 держит голос
    CHECK(memory::sample_cache_find(e.mem->sample_cache, 2) != nullptr);
    // Остался 0, нужный через 1 позицию, - раньше загружаемого: не трогать.
    e.in_use_bits[0] = 1u << 2;
    CHECK(!player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use(), 5));
    CHECK(memory::sample_cache_find(e.mem->sample_cache, 0) != nullptr);
    CHECK_EQ(e.pl->evicted, 1u);
}

// Сэмпл за шириной карты занятых читатель считает занятым навсегда: с
// картой позиций он не вытесняется, а отказ считается в evict_capped.
void test_evict_farthest_over_cap() {
    std::printf("test_progressive_evict_farthest_over_cap\n");
    Env e;
    uint32_t words[8]   = {};
    e.pl->use_map       = player::load::use_map_layout(64, 20);
    e.pl->use_map.words = words;
    e.resident(40, 2, 0);
    player::load::use_map_mark(e.pl->use_map, 40, 15); // далеко
    player::load::use_map_mark(e.pl->use_map, 5, 4);   // загружаемый рядом
    CHECK(!player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use(32), 5));
    CHECK(memory::sample_cache_find(e.mem->sample_cache, 40) != nullptr);
    CHECK_EQ(e.pl->evict_capped, 1u);
    CHECK_EQ(e.pl->evicted, 0u);
}

// evict_capped считает только тех, кого цикл вытеснения дошёл проверить
// на занятость: у каждого из трёх выборов жертвы свой порядок проверок.
// Сэмплы 40-43 за картой занятых шириной 32.
void test_evict_capped_counting() {
    std::printf("test_progressive_evict_capped_counting\n");
    {
        // Без карты: позиция ещё впереди - до занятости не доходит; после
        // первой жертвы цикл кончается.
        Env e;
        e.resident(40, 1, 1);
        e.resident(41, 1, 9);
        e.resident(5, 1, 1);
        e.resident(42, 1, 1);
        CHECK(player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use(32)));
        CHECK(memory::sample_cache_find(e.mem->sample_cache, 5) == nullptr);
        CHECK_EQ(e.pl->evict_capped, 1u);
    }
    {
        // Карта позиций: ближе текущего лучшего - до занятости не доходит;
        // цикл идёт до конца каталога.
        Env e;
        uint32_t words[128] = {};
        e.pl->use_map       = player::load::use_map_layout(64, 20);
        e.pl->use_map.words = words;
        for (const uint16_t idx : {40, 41, 6, 42, 43})
            e.resident(idx, 1, 0);
        player::load::use_map_mark(e.pl->use_map, 40, 15); // через 12
        player::load::use_map_mark(e.pl->use_map, 41, 4);  // через 1
        player::load::use_map_mark(e.pl->use_map, 6, 17);  // через 14
        player::load::use_map_mark(e.pl->use_map, 42, 19); // через 16
        player::load::use_map_mark(e.pl->use_map, 43, 13); // через 10
        player::load::use_map_mark(e.pl->use_map, 5, 10);  // загружаемый: через 7
        CHECK(player::load::progressive_evict_one(*e.pl, *e.mem, 3, e.in_use(32), 5));
        CHECK(memory::sample_cache_find(e.mem->sample_cache, 6) == nullptr);
        CHECK_EQ(e.pl->evict_capped, 2u);
    }
}

// Загрузка: страниц на сэмпл pages; отказ, пока свободных меньше. Считает вызовы.
struct Loader {
    memory::TrackMemory* mem = nullptr;
    uint32_t pages           = 1;
    uint32_t calls           = 0;
    static bool load(void* user, uint16_t idx, const char** reason_out) {
        auto* l = static_cast<Loader*>(user);
        ++l->calls;
        if (memory::psram_free_page_count(l->mem->psram) < l->pages) {
            *reason_out = "no room";
            return false;
        }
        const uint16_t first = alloc_chain(l->mem->psram, l->pages);
        return memory::sample_cache_alloc_slot(l->mem->sample_cache, idx, first) != nullptr;
    }
};

// Банк не читается с карты: отказ на любой сэмпл.
struct BankErrorLoader {
    uint32_t calls = 0;
    static bool load(void* user, uint16_t, const char** reason_out) {
        ++static_cast<BankErrorLoader*>(user)->calls;
        *reason_out = soundsinth::midi::bank::kBankReadError;
        return false;
    }
};

// Занять всё, кроме free страниц.
void leave_free(memory::PsramStore& psram, uint32_t free) {
    while (memory::psram_free_page_count(psram) > free)
        (void)memory::psram_take_page(psram);
}

// Повторный проход плана: очередь пройдена, вытесненное возвращается,
// если прозвучит в пределах упреждения.
void test_plan_rescan() {
    std::printf("test_progressive_plan_rescan\n");
    // Очередь пройдена, вытеснений и отказов не было - Done без загрузки.
    {
        Env e;
        Loader l{e.mem.get(), 1, 0};
        e.pl->arrays.indices[0] = 1;
        e.pl->plan_count        = 1;
        e.pl->plan_next         = 1;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 0, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Done);
        CHECK_EQ(l.calls, 0u);
    }
    // Вытесненный сэмпл нужен через позицию, упреждение две - вернулся.
    // Нужен через одиннадцать - ждёт.
    for (const uint16_t at : {uint16_t{5}, uint16_t{15}}) {
        Env e;
        Loader l{e.mem.get(), 1, 0};
        uint32_t words[8]   = {};
        e.pl->use_map       = player::load::use_map_layout(8, 20);
        e.pl->use_map.words = words;
        player::load::use_map_mark(e.pl->use_map, 1, at);
        e.pl->arrays.indices[0] = 1;
        e.pl->plan_count        = 1;
        e.pl->plan_next         = 1;
        e.pl->evicted           = 1;
        e.pl->lead_positions    = 2;
        uint16_t got            = 0;
        const auto st           = player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l, &got);
        if (at == 5) {
            CHECK(st == player::load::ProgressiveStep::Loaded);
            CHECK_EQ(got, 1u);
            CHECK_EQ(e.pl->reloaded, 1u);
        } else {
            CHECK(st == player::load::ProgressiveStep::Waiting);
            CHECK_EQ(l.calls, 0u);
        }
    }
    // Не влезло, вытеснять нечего - Waiting, возврата нет, отказ посчитан.
    {
        Env e;
        Loader l{e.mem.get(), 4, 0};
        leave_free(e.mem->psram, 0);
        e.pl->arrays.indices[0]  = 1;
        e.pl->arrays.last_use[1] = 9;
        e.pl->plan_count         = 1;
        e.pl->plan_next          = 1;
        e.pl->plan_failed        = 1;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK_EQ(e.pl->reloaded, 0u);
        CHECK_EQ(e.pl->rescan_failed, 1u);
    }
    // Банк не читается с карты: вытеснение не поможет, отыгравший сэмпл
    // остаётся в памяти.
    {
        Env e;
        BankErrorLoader l;
        e.resident(0, 1, 1);
        e.pl->arrays.indices[0]  = 1;
        e.pl->arrays.indices[1]  = 0;
        e.pl->arrays.last_use[1] = 9;
        e.pl->plan_count         = 2;
        e.pl->plan_next          = 2;
        e.pl->plan_failed        = 1;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &BankErrorLoader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK_EQ(e.pl->evicted, 0u);
        CHECK_EQ(l.calls, 1u);
    }
    // Все на месте: за шаг просмотрено kRescanPerStep записей, курсор идёт
    // по кругу.
    {
        Env e;
        Loader l{e.mem.get(), 1, 0};
        for (uint16_t i = 0; i < 5; ++i) {
            e.resident(i, 1, 9);
            e.pl->arrays.indices[i]  = i;
            e.pl->arrays.last_use[i] = 9;
        }
        e.pl->plan_count = 5;
        e.pl->plan_next  = 5;
        e.pl->evicted    = 1;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK_EQ(e.pl->plan_rescan, player::load::kRescanPerStep);
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK_EQ(e.pl->plan_rescan, static_cast<uint16_t>(2 * player::load::kRescanPerStep - 5));
        CHECK_EQ(l.calls, 0u);
    }
}

void test_load_next_steps() {
    std::printf("test_progressive_load_next_steps\n");
    {
        // Done, уже в каталоге - без вызова загрузки.
        Env e;
        Loader l{e.mem.get(), 2, 0};
        e.resident(3, 2, 7);
        e.pl->arrays.indices[0] = 3;
        e.pl->plan_count        = 1;
        uint16_t got            = 0;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 0, e.in_use(), &Loader::load, &l, &got) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(got, 3u);
        CHECK_EQ(l.calls, 0u);
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 0, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Done);
    }
    {
        // Не влезло - вытеснить отыгравшие по одному и повторить.
        Env e;
        Loader l{e.mem.get(), 5, 0};
        e.resident(0, 2, 1);
        e.resident(1, 2, 1);
        e.resident(2, 2, 1);
        leave_free(e.mem->psram, 0);
        e.pl->arrays.indices[0]  = 4;
        e.pl->plan_count         = 5;
        e.pl->arrays.last_use[4] = 9;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(e.pl->evicted, 3u); // 0 + 2 + 2 + 2 страниц: хватило на третьем
        CHECK_EQ(l.calls, 4u);
        CHECK(memory::sample_cache_find(e.mem->sample_cache, 4) != nullptr);
    }
    {
        // Вытеснять нечего - Failed, счётчик отказов.
        Env e;
        Loader l{e.mem.get(), 5, 0};
        leave_free(e.mem->psram, 1);
        e.pl->arrays.indices[0] = 0;
        e.pl->plan_count        = 1;
        const char* why         = nullptr;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &Loader::load, &l, nullptr, &why) == player::load::ProgressiveStep::Failed);
        CHECK_EQ(e.pl->plan_failed, 1u);
        CHECK(why != nullptr);
    }
    {
        // Упреждение при тесной памяти: несвоевременные пропускаются,
        // своевременный встаёт в голову очереди; нет своевременных - Waiting.
        Env e;
        Loader l{e.mem.get(), 1, 0};
        leave_free(e.mem->psram, memory::psram_sample_page_count(e.mem->psram) / player::load::kAmpleFreeDivisor);
        e.pl->lead_positions       = 2;
        e.pl->plan_count           = 3;
        e.pl->arrays.indices[0]    = 10;
        e.pl->arrays.indices[1]    = 11;
        e.pl->arrays.indices[2]    = 12;
        e.pl->arrays.first_use[10] = 20;
        e.pl->arrays.first_use[11] = 5;
        e.pl->arrays.first_use[12] = 30;
        uint16_t got               = 0;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l, &got) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(got, 11u);                     // первое появление 5 <= 4 + 2
        CHECK_EQ(e.pl->arrays.indices[1], 10u); // несвоевременный уехал на его место
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK_EQ(e.pl->plan_next, 1u);
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 18, e.in_use(), &Loader::load, &l, &got) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(got, 10u);
    }
    {
        // Waiting запоминает наименьшую первую позицию: пока план и голова те
        // же, а горизонт ниже неё, очередь не просматривается.
        Env e;
        Loader l{e.mem.get(), 1, 0};
        leave_free(e.mem->psram, memory::psram_sample_page_count(e.mem->psram) / player::load::kAmpleFreeDivisor);
        e.pl->lead_positions       = 2;
        e.pl->plan_count           = 2;
        e.pl->arrays.indices[0]    = 10;
        e.pl->arrays.indices[1]    = 11;
        e.pl->arrays.first_use[10] = 20;
        e.pl->arrays.first_use[11] = 9;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK_EQ(e.pl->lead_skip_min_first, 9u);
        e.pl->arrays.first_use[10] = 5; // без смены плана не видно
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 2, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        player::load::progressive_plan_changed(*e.pl);
        uint16_t got = 0;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l, &got) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(got, 10u);
        CHECK_EQ(e.pl->lead_skip_min_first, player::load::kSampleNeverUsed);
        // Горизонт дошёл до запомненного - просмотр и загрузка.
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Waiting);
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 7, e.in_use(), &Loader::load, &l, &got) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(got, 11u);
    }
}

// Загрузка, у которой может кончиться каталог: причина - общая константа.
struct CatalogLoader {
    memory::TrackMemory* mem = nullptr;
    uint32_t calls           = 0;
    static bool load(void* user, uint16_t idx, const char** reason_out) {
        auto* l = static_cast<CatalogLoader*>(user);
        ++l->calls;
        if (memory::psram_free_page_count(l->mem->psram) < 1) {
            *reason_out = "no room";
            return false;
        }
        const uint16_t first = alloc_chain(l->mem->psram, 1);
        if (memory::sample_cache_alloc_slot(l->mem->sample_cache, idx, first) != nullptr) return true;
        memory::psram_free_chain(l->mem->psram, first);
        *reason_out = memory::kSampleCatalogFull;
        return false;
    }
};

// Повтор загрузки - только после вытеснения, которое что-то дало.
void test_retry_only_after_useful_eviction() {
    std::printf("test_progressive_retry_only_after_useful_eviction\n");
    {
        // .mid: единственный отыгравший делит цепочку с живым - вытеснение
        // страниц не вернуло, загрузка второй раз не зовётся.
        Env e;
        Loader l{e.mem.get(), 5, 0};
        const uint16_t first = e.resident(0, 4, 1);
        CHECK(memory::sample_cache_alloc_slot(e.mem->sample_cache, 1, first) != nullptr);
        e.pl->arrays.last_use[1] = 9;
        leave_free(e.mem->psram, 0);
        e.pl->arrays.indices[0]  = 4;
        e.pl->plan_count         = 5;
        e.pl->arrays.last_use[4] = 9;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &Loader::load, &l) == player::load::ProgressiveStep::Failed);
        CHECK_EQ(e.pl->evicted, 1u);
        CHECK_EQ(l.calls, 1u); // было 2: повтор при тех же свободных страницах
    }
    {
        // Каталог полон записями без страниц: вытеснение освобождает слот без
        // страниц, отказ по каталогу - повод к повтору, сэмпл грузится.
        Env e;
        CatalogLoader l{e.mem.get(), 0};
        for (uint16_t i = 0; i < memory::kSampleCacheCatalogCapacity; ++i) {
            CHECK(memory::sample_cache_alloc_slot(e.mem->sample_cache, i, memory::kPageChainEnd) != nullptr);
            e.pl->arrays.last_use[i] = i < 8 ? 1 : player::load::kSampleNeverUsed;
        }
        const uint16_t idx         = memory::kSampleCacheCatalogCapacity + 10;
        e.pl->arrays.indices[0]    = idx;
        e.pl->plan_count           = static_cast<uint16_t>(idx + 1);
        e.pl->arrays.last_use[idx] = 9;
        CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 3, e.in_use(), &CatalogLoader::load, &l) == player::load::ProgressiveStep::Loaded);
        CHECK_EQ(e.pl->evicted, 1u);
        CHECK_EQ(l.calls, 2u);
        CHECK(memory::sample_cache_find(e.mem->sample_cache, idx) != nullptr);
    }
}

} // namespace

// Упреждение не ломает порядок плана. План отсортирован по смещению в
// файле, и у плагина прыжок назад - перечитывание файла с начала: взяв
// своевременный сэмпл из середины, загрузчик обязан оставить остальные в
// прежнем порядке.
void test_lead_keeps_plan_order() {
    std::printf("test_progressive_lead_keeps_plan_order\n");
    Env e;
    Loader l{e.mem.get(), 1, 0};
    leave_free(e.mem->psram, memory::psram_sample_page_count(e.mem->psram) / player::load::kAmpleFreeDivisor);
    e.pl->lead_positions = 2;
    // План по возрастанию смещения: 10, 11, 12, 13. Своевременна только 13.
    e.pl->plan_count = 4;
    for (uint16_t i = 0; i < 4; ++i)
        e.pl->arrays.indices[i] = static_cast<uint16_t>(10 + i);
    e.pl->arrays.first_use[10] = 50;
    e.pl->arrays.first_use[11] = 60;
    e.pl->arrays.first_use[12] = 70;
    e.pl->arrays.first_use[13] = 5;
    uint16_t got               = 0;
    CHECK(player::load::progressive_load_next(*e.pl, *e.mem, 4, e.in_use(), &Loader::load, &l, &got) == player::load::ProgressiveStep::Loaded);
    CHECK_EQ(got, 13u);
    // Остальные - в прежнем порядке, а не вперемешку.
    CHECK_EQ(e.pl->arrays.indices[1], 10u);
    CHECK_EQ(e.pl->arrays.indices[2], 11u);
    CHECK_EQ(e.pl->arrays.indices[3], 12u);
}

void run_progressive_loader_tests() {
    test_evict_one_branches();
    test_load_next_steps();
    test_retry_only_after_useful_eviction();
    test_lead_keeps_plan_order();
    test_use_map();
    test_evict_farthest();
    test_evict_farthest_over_cap();
    test_evict_capped_counting();
    test_plan_rescan();
    test_plan_collect_stays_in_capacity();
}
