// SPDX-License-Identifier: MIT
#include "core/memory/psram_store.h"

#include <cinttypes>
#include <cstring>

#include "platform/log.h"
#include "platform/memory.h"

#include "core/memory/arena.h"

namespace soundsinth::memory {

namespace {
// Отдать все страницы и взять блок трека заново - на весь чип, доставшийся
// треку. Данные растут снизу блока, временное загрузчика - сверху вниз.
void take_track_block(PsramStore& store) {
    const uint16_t pages = static_cast<uint16_t>(store.track_bytes / kPsramPageBytes);
    // Отмеченные блоки остаются на своих страницах и при смене трека, и при
    // ужатии хранилища под таблицы банка: кэш носителей взят при старте и
    // лежит с краю, трек его не касается.
    psram_alloc_release_track(store.alloc, pages);
    store.track            = psram_alloc(store.alloc, psram_alloc_largest_run(store.alloc));
    store.track_data_end   = 0;
    store.temp_floor       = store.track.bytes();
    store.double_free_base = store.alloc.double_free;
}
} // namespace

void psram_create(PsramStore& store) {
    // ПК: куча; RP2350: фиксированный адрес PSRAM в окне QMI XIP.
    // Берётся весь чип: указатель один, границу хранилища держит
    // track_bytes.
    store.base = platform::psram_base_acquire(kPsramChipBytes);
    take_track_block(store);
}

void psram_set_track_bytes(PsramStore& store, uint32_t bytes) {
    // Потолок - хранилище: за ним образы ПЗУ и история журнала.
    store.track_bytes = bytes > kPsramStoreBytes ? kPsramStoreBytes : bytes;
    take_track_block(store);
}

void psram_destroy(PsramStore& store) {
    platform::psram_base_release(store.base);
    store.base = nullptr;
}

void poison_words(uint8_t* base, size_t bytes) {
    constexpr uint32_t kPoison = 0xdeadbeefu;
    for (size_t i = 0; i + 4 <= bytes; i += 4) {
        std::memcpy(base + i, &kPoison, 4);
    }
}

void psram_poison_track(PsramStore& store) {
    // Данные трека - только занятая часть, остальное и так не читалось;
    // страницы сэмплов - до высшей точки, выше неё трек ничего не брал.
    poison_words(store.base + psram_track_byte_base(store), store.track_data_end);
    const uint32_t high = static_cast<uint32_t>(store.alloc.high_water) * kPsramPageBytes;
    const uint32_t from = psram_track_byte_base(store) + store.track_data_end;
    if (high > from) std::memset(store.base + from, 0xefu, high - from);
}

void psram_reset_track(PsramStore& store) {
    take_track_block(store);
}

uint32_t psram_free_list_length(const PsramStore& store) {
    uint32_t n = 0;
    for (uint16_t p = 0; p < store.alloc.page_count; ++p) {
        if (!psram_alloc_page_busy(store.alloc, p)) ++n;
    }
    return n;
}

uint32_t psram_freeze_track_data(PsramStore& store) {
    // Вверх до страницы: хвост блока раздаётся страницами.
    const uint32_t kept = psram_pages_for(store.track_data_end);
#if !PICO_ON_DEVICE
    // На ПК отдаваемое временное заливается: читатель временного после
    // заморозки (карты конвертера .mid под сэмплами) иначе ловится только
    // чужим тембром на слух.
    if (store.track.pages > kept) {
        poison_words(store.base + psram_track_byte_base(store) + kept * kPsramPageBytes, (store.track.pages - kept) * kPsramPageBytes);
    }
#endif
    psram_alloc_shrink(store.alloc, store.track, static_cast<uint16_t>(kept));
    store.temp_floor = store.track.bytes(); // временное загрузчика - сэмплам
    return store.alloc.free_pages;
}

PsramBlock psram_take_kept(PsramStore& store, uint32_t bytes) {
    if (bytes == 0) return PsramBlock{};
    // Блок трека отпускается на время просьбы: иначе он занимает всё, и
    // постоянному места нет. Взятое ляжет с краю - распределитель отдаёт
    // первый подходящий прогон, - и середину чипа не разрежет.
    psram_alloc_free(store.alloc, store.track);
    const PsramBlock b = psram_take_kept_from_free(store, bytes);
    take_track_block(store);
    return b;
}

uint8_t* psram_take_permanent(PsramStore& store, uint32_t bytes) {
    const PsramBlock b = psram_take_kept(store, bytes);
    return b.valid() ? psram_block_ptr(store, b) : nullptr;
}

PsramBlock psram_take_kept_from_free(PsramStore& store, uint32_t bytes) {
    if (bytes == 0) return PsramBlock{};
    PsramBlock b = psram_alloc(store.alloc, static_cast<uint16_t>(psram_pages_for(bytes)));
    if (b.valid() && !psram_alloc_keep(store.alloc, b)) {
        // Список отметок полон: блок не держится - и об этом строка журнала.
        debug_logf("psram: keep list full (%" PRIu32 " marks), %" PRIu32 " B not kept\n", kPsramKeepBlocks, bytes);
        psram_alloc_free(store.alloc, b);
    }
    return b;
}

void psram_shrink_kept(PsramStore& store, PsramBlock& block, uint32_t bytes) {
    // Ноль - снять и отметку: psram_alloc_shrink освободил бы страницы, а
    // отметка осталась бы на них.
    if (bytes == 0) return psram_drop_kept(store, block);
    psram_alloc_shrink(store.alloc, block, static_cast<uint16_t>(psram_pages_for(bytes)));
}

uint32_t psram_unkept_bytes(const PsramStore& store) {
    return (store.alloc.page_count - psram_kept_pages(store.alloc)) * kPsramPageBytes;
}

void psram_reserve_track_bytes(PsramStore& store, uint32_t bytes) {
    const uint32_t pages = psram_pages_for(bytes);
    if (pages >= store.track.pages) return;
    psram_alloc_shrink(store.alloc, store.track, static_cast<uint16_t>(pages));
    store.temp_floor = store.track.bytes();
}

uint32_t psram_track_alloc(PsramStore& store, uint32_t size) {
    // На 8, как обещает psram_resident_new: структуры с uint32_t компилятор
    // копирует через LDRD, а LDRD по невыровненному адресу на Cortex-M33 -
    // HardFault (на x86 проходит молча); uint64_t требует 8.
    // Граница и смещение кратны 8: size влезает - влезает и округлённый.
    const uint32_t limit = store.temp_floor;
    if (store.track_data_end > limit || size > limit - store.track_data_end) return kPsramAllocFailed;
    const uint32_t aligned  = align_up(size, 8u);
    const uint32_t offset   = store.track_data_end;
    store.track_data_end   += aligned;
    return offset;
}

uint8_t* psram_track_open(PsramStore& store, uint32_t* room_out) {
    *room_out = store.temp_floor > store.track_data_end ? store.temp_floor - store.track_data_end : 0u;
    return store.base + psram_track_byte_base(store) + store.track_data_end;
}

void psram_track_close(PsramStore& store, uint32_t used) {
    store.track_data_end += align_up(used, 8u);
}

uint32_t psram_temp_alloc(PsramStore& store, uint32_t size) {
    // На 8: в событиях и картах uint32_t, копии через LDRD.
    const uint32_t aligned = align_up(size, 8u);
    if (aligned < size || aligned > store.temp_floor) return kPsramAllocFailed;
    const uint32_t floor = store.temp_floor - aligned; // кратно 8: граница и блок кратны 8
    if (floor < store.track_data_end) return kPsramAllocFailed;
    store.temp_floor = floor;
    return floor;
}

uint16_t psram_take_page(PsramStore& store) {
    PsramBlock page = psram_alloc(store.alloc, 1);
    if (!page.valid() && psram_temp_empty(store)) {
        // Блок трека не усечён, а временного в нём нет: заморозить сейчас.
        // Загрузчик морозит сам - его временное живо до конца разбора.
        (void)psram_freeze_track_data(store);
        page = psram_alloc(store.alloc, 1);
    }
    if (!page.valid()) return kPageChainEnd;
    store.page_next[page.first] = kPageChainEnd; // метка прошлого владельца снята
    return page.first;
}

void psram_free_chain(PsramStore& store, uint16_t first_page) {
    uint16_t page = first_page;
    // По одной: страницы цепочки лежат вразнобой. Длина ограничена числом
    // страниц чипа - испорченная цепочка не зациклит.
    for (uint32_t guard = 0; page != kPageChainEnd && guard <= kMaxSamplePageCount; ++guard) {
        const uint16_t next = psram_page_next(store, page);
        PsramBlock one{page, 1};
        psram_alloc_free(store.alloc, one);
        store.page_next[page] = kPageChainEnd;
        page                  = next;
    }
}

} // namespace soundsinth::memory
