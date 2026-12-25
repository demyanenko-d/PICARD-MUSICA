// SPDX-License-Identifier: MIT
#include "testing.h"

#include <cstdint>

#include "core/memory/psram_store.h"

// Выравнивание выдачи зоны паттернов PSRAM.
//
// Найденный отказ - HardFault на плате при загрузке .mid: cfsr=0x01000000,
// то есть UFSR.UNALIGNED. Аллокатор был побайтовым, и это сходило с рук,
// пока его единственным потребителем был упаковщик паттернов: тот
// работает байтами, выравнивание ему безразлично. Загрузчик MIDI первым
// положил в эту зону массив структур с uint32_t; копирование такой
// структуры компилятор делает через LDRD, а для LDRD невыровненный адрес
// на Cortex-M33 запрещён всегда, в отличие от обычного LDR.
//
// Почему отдельный тест: на x86 невыровненный доступ проходит молча и
// правильно, поэтому весь набор тестов на ПК был зелёным, пока плата
// падала. Здесь проверяется само свойство выравнивания, а не следствие,
// иначе оно снова окажется незаметным.

namespace {

using namespace soundsinth;

constexpr uint32_t kStorePages = memory::kPsramStoreBytes / memory::kPsramPageBytes;

void run_alignment_tests() {
    std::printf("test_psram_pattern_alloc_is_4_aligned\n");

    memory::PsramStore psram{};
    memory::psram_create(psram);

    // База зоны должна быть выровнена сама: смещения считаются от неё.
    CHECK((reinterpret_cast<uintptr_t>(memory::psram_track_ptr(psram, 0)) & 7u) == 0u);

    // Нечётные размеры - то, что даёт загрузчик MIDI: число слоёв банка,
    // число дорожек, длина файла .mid.
    const uint32_t sizes[] = {1, 2, 3, 5, 7, 13, 49382, 6708, 1, 1, 255};
    uint32_t prev_end      = 0;
    for (uint32_t s : sizes) {
        const uint32_t off = memory::psram_track_alloc(psram, s);
        CHECK(off != memory::kPsramAllocFailed);
        CHECK((off & 7u) == 0u);
        CHECK((reinterpret_cast<uintptr_t>(memory::psram_track_ptr(psram, off)) & 7u) == 0u);
        // Выравнивание не должно приводить к наложению выдач: следующая всегда
        // не раньше конца предыдущей.
        CHECK(off >= prev_end);
        prev_end = off + s;
    }

    std::printf("  handouts checked %u, all on an 8 boundary\n", (unsigned)(sizeof(sizes) / sizeof(sizes[0])));

    // Переполнение блока по-прежнему отказ, а не молчаливая выдача за его
    // пределами; выравнивание не должно это сломать.
    const uint32_t huge = psram.track.bytes();
    CHECK(memory::psram_track_alloc(psram, huge) == memory::kPsramAllocFailed);

    memory::psram_destroy(psram);
}

// Малое хранилище: блок трека занимает его целиком, поэтому до заморозки
// страниц сэмплам нет вовсе - ни на плате, ни за концом page_next.
void test_small_store_has_no_free_pages() {
    std::printf("test_psram_small_store_has_no_free_pages\n");
    static memory::PsramStore store;
    memory::psram_create(store);
    memory::psram_set_track_bytes(store, 4u * memory::kPsramPageBytes);
    CHECK_EQ(store.track.pages, 4u);
    CHECK_EQ(memory::psram_free_page_count(store), 0u);
    // Временного нет - первая же просьба о странице усекает блок сама.
    CHECK(memory::psram_take_page(store) != memory::kPageChainEnd);
    CHECK_EQ(store.track.pages, 0u);
    CHECK_EQ(memory::psram_free_page_count(store), 3u);
    // Временное живо - усечения не будет, страниц нет.
    memory::psram_reset_track(store);
    CHECK(memory::psram_temp_alloc(store, 8u) != memory::kPsramAllocFailed);
    CHECK_EQ(memory::psram_take_page(store), memory::kPageChainEnd);
    // Паттернов нет - заморозка отдаёт сэмплам весь блок.
    CHECK_EQ(memory::psram_freeze_track_data(store), 4u);
    // Потолок - хранилище: хвост чипа под историей журнала.
    memory::psram_set_track_bytes(store, memory::kPsramChipBytes);
    CHECK_EQ(store.track.pages, kStorePages);
    memory::psram_destroy(store);
}

// Верхний край: всё хранилище, паттернов нет - страниц ровно kStorePages,
// все выдаются, счётчик сходится с проходом, следующая - конец цепочки.
void test_whole_chip_all_pages() {
    std::printf("test_psram_whole_chip_all_pages\n");
    static memory::PsramStore store;
    memory::psram_create(store);
    memory::psram_set_track_bytes(store, memory::kPsramChipBytes);
    CHECK_EQ(memory::psram_freeze_track_data(store), kStorePages);
    CHECK_EQ(memory::psram_free_list_length(store), kStorePages);
    uint32_t got    = 0;
    bool counter_ok = true;
    while (memory::psram_take_page(store) != memory::kPageChainEnd) {
        ++got;
        if (got % 1024u == 0 && memory::psram_free_page_count(store) != memory::psram_free_list_length(store)) {
            counter_ok = false;
        }
    }
    CHECK_EQ(got, kStorePages);
    CHECK(counter_ok);
    CHECK_EQ(memory::psram_free_page_count(store), 0u);
    memory::psram_destroy(store);
}

// Двойное освобождение цепочки: флаг взведён и держится, пока список не
// пересобран.
void test_double_free_is_flagged() {
    std::printf("test_psram_double_free_is_flagged\n");
    static memory::PsramStore store;
    memory::psram_create(store);
    (void)memory::psram_freeze_track_data(store); // паттернов нет: блок трека - сэмплам
    uint16_t first = memory::kPageChainEnd, prev = memory::kPageChainEnd;
    for (int i = 0; i < 10; ++i) {
        const uint16_t p = memory::psram_take_page(store);
        if (prev == memory::kPageChainEnd)
            first = p;
        else
            memory::psram_set_next(store, prev, p);
        memory::psram_set_next(store, p, memory::kPageChainEnd);
        prev = p;
    }
    memory::psram_free_chain(store, first);
    CHECK(!memory::psram_free_list_broken(store));
    memory::psram_free_chain(store, first);
    CHECK(memory::psram_free_list_broken(store));
    (void)memory::psram_take_page(store); // счётчик ниже - флаг держится
    CHECK(memory::psram_free_list_broken(store));
    memory::psram_reset_track(store);
    CHECK(!memory::psram_free_list_broken(store));
    // Отмеченный блок, возвращённый дважды, - тот же отказ, хоть и мимо
    // цепочек сэмплов.
    memory::PsramBlock kept  = memory::psram_take_kept(store, 4u * memory::kPsramPageBytes);
    memory::PsramBlock twice = kept;
    CHECK(kept.valid());
    memory::psram_drop_kept(store, kept);
    CHECK(!memory::psram_free_list_broken(store));
    memory::psram_drop_kept(store, twice);
    CHECK(memory::psram_free_list_broken(store));
    memory::psram_destroy(store);
}

// Данные трека растут снизу блока вверх, временное загрузчика - сверху
// вниз: на тесном блоке они встречаются, и это отказ, а не наложение. До
// заморозки страниц сэмплам нет вовсе - блок занимает хранилище целиком;
// заморозка отдаёт им и временное, и остаток.
void test_temp_allocator_meets_patterns() {
    std::printf("test_psram_temp_allocator_meets_patterns\n");
    static memory::PsramStore store;
    memory::psram_create(store);
    const uint32_t track = 8u * memory::kPsramPageBytes;
    memory::psram_set_track_bytes(store, track);
    CHECK_EQ(store.track.pages, 8u);

    // Временное на 3 страницы: сверху блока, выровнено на 8.
    const uint32_t t = memory::psram_temp_alloc(store, 3u * memory::kPsramPageBytes - 5u);
    CHECK(t != memory::kPsramAllocFailed);
    CHECK_EQ(t % 8u, 0u);
    CHECK(t >= track - 3u * memory::kPsramPageBytes);
    CHECK_EQ(memory::psram_take_page(store), memory::kPageChainEnd);

    // Навстречу до встречи: лишний байт у любой стороны - отказ.
    memory::psram_reset_track(store);
    const uint32_t big = memory::psram_temp_alloc(store, track - 4096u);
    CHECK(big != memory::kPsramAllocFailed);
    CHECK(memory::psram_track_alloc(store, big) != memory::kPsramAllocFailed); // ровно до границы
    CHECK_EQ(memory::psram_track_alloc(store, 4u), memory::kPsramAllocFailed);
    CHECK_EQ(memory::psram_temp_alloc(store, 8u), memory::kPsramAllocFailed);

    // Заморозка: занятое данными остаётся за блоком, остальное - сэмплам.
    memory::psram_reset_track(store);
    const uint32_t pat = memory::psram_track_alloc(store, 1000u);
    CHECK_EQ(pat, 0u);
    CHECK(memory::psram_temp_alloc(store, 2u * memory::kPsramPageBytes) != memory::kPsramAllocFailed);
    const uint32_t pages = memory::psram_freeze_track_data(store);
    CHECK_EQ(store.track.pages, 1u);
    CHECK_EQ(pages, track / memory::kPsramPageBytes - 1u);
    uint32_t got = 0;
    while (memory::psram_take_page(store) != memory::kPageChainEnd)
        ++got;
    CHECK_EQ(got, pages);
    // Смещения внутри блока пережили усечение: данные на месте.
    CHECK_EQ(memory::psram_track_ptr(store, pat), store.base + memory::psram_track_byte_base(store));
    memory::psram_destroy(store);
}

} // namespace

void run_psram_pattern_alloc_tests() {
    test_temp_allocator_meets_patterns();
    test_double_free_is_flagged();
    run_alignment_tests();
    test_small_store_has_no_free_pages();
    test_whole_chip_all_pages();
}
