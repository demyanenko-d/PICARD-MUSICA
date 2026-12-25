// SPDX-License-Identifier: MIT
#pragma once

// Распределитель страниц PSRAM: блок просят, расширяют и освобождают.
// Блок - непрерывный прогон страниц: паттерны читаются по смещению.
// Расширение - пока страницы за блоком свободны; у загрузчика так всегда:
// он распределяет один, и его блок последний.

#include <cstdint>

namespace soundsinth::memory {

inline constexpr uint32_t kPsramPageBytes = 1024;

// Страниц на bytes байт, вверх до целой страницы.
inline constexpr uint32_t psram_pages_for(uint32_t bytes) {
    return (bytes + kPsramPageBytes - 1u) / kPsramPageBytes;
}
// Физический размер чипа. Хранилищу трека достаётся чип без истории
// журнала и образов ПЗУ, при банке с карты - ещё без его таблиц.
inline constexpr uint32_t kPsramChipBytes = 8u * 1024u * 1024u;
// Страниц на весь чип.
inline constexpr uint32_t kMaxSamplePageCount = kPsramChipBytes / kPsramPageBytes; // 8192

// Номер страницы - 13 бит; наибольший значит "нет страницы". Старшие три бита
// ссылки на страницу заняты меткой (psram_page_tag).
inline constexpr uint32_t kPsramPageBits = 13;
inline constexpr uint16_t kPsramNoPage   = (1u << kPsramPageBits) - 1u;

// Блок страниц. Пустой (valid() == false) - ничего не занято, освобождать
// нечего.
struct PsramBlock {
    uint16_t first = kPsramNoPage;
    uint16_t pages = 0;

    bool valid() const { return first != kPsramNoPage && pages != 0; }
    uint32_t bytes() const { return static_cast<uint32_t>(pages) * kPsramPageBytes; }
};

// Занятость страниц - битом на страницу. Слов на 8192 страницы - 256,
// то есть килобайт SRAM. Поиск прогона идёт по битам и только при
// выделении, не в горячем пути.
inline constexpr uint32_t kPsramAllocWords = (kMaxSamplePageCount + 31u) / 32u;

// Блоков, переживающих смену трека: кэш носителей, приёмник модуля GS,
// дисководы Beta Disk, кольца журнала, карты USB.
inline constexpr uint32_t kPsramKeepBlocks = 16;

struct PsramAlloc {
    // Сколько страниц под распределением: хранилище, а не весь чип.
    uint16_t page_count = 0;
    uint16_t free_pages = 0;
    // Повторных возвратов (ошибка учёта у вызывающего) и высшая занятая
    // страница с последнего сброса: выше неё травить нечего.
    uint16_t double_free = 0;
    uint16_t high_water  = 0;
    // Отметок потеряно при ужатии хранилища. Не ноль - постоянный блок
    // оказался выше новой границы, и его страницы раздадут заново: кэш
    // носителей начнёт писать в данные трека.
    uint16_t kept_lost              = 0;
    uint32_t busy[kPsramAllocWords] = {};
    // Блоки, которые смена трека не отбирает. Пустая запись - свободное
    // место в списке.
    PsramBlock keep[kPsramKeepBlocks];
};

// Отдать все страницы: распределитель становится пустым на page_count
// страниц. Зовётся при создании хранилища и на смене трека.
void psram_alloc_reset(PsramAlloc& a, uint16_t page_count);

// Первый подходящий прогон. Пустой блок - столько подряд не нашлось.
PsramBlock psram_alloc(PsramAlloc& a, uint16_t pages);

// Прирастить блок на месте. false - страницы за блоком заняты или их
// нет; блок при этом не меняется, и вызывающий вправе взять новый и
// скопировать.
bool psram_alloc_extend(PsramAlloc& a, PsramBlock& block, uint16_t more);

// Отметить блок переживающим смену трека. Отмечать надо сразу после
// выделения: до отметки блок ничем не отличается от трекового. false -
// список отметок полон, и вызывающий обязан считать это отказом: иначе
// его память заберут на следующем треке.
bool psram_alloc_keep(PsramAlloc& a, const PsramBlock& block);

// Вернуть всё, кроме отмеченных блоков: их содержимое и номера страниц
// переживают вызов. page_count задаёт новый размер распределения - им
// хранилище ужимается под таблицы банка с карты.
//
// Отметка, не влезающая в новый размер, теряется и считается в
// kept_lost: это ошибка старта, потому что постоянное берут первым и
// оно лежит с краю.
void psram_alloc_release_track(PsramAlloc& a, uint16_t page_count);

// Снять отметку и освободить блок: отмеченному владельцу на разборе.
void psram_alloc_drop_kept(PsramAlloc& a, PsramBlock& block);

// Отдать хвост блока, оставив pages страниц с начала: смещения внутри
// блока остаются верны. 0 - освободить целиком, больше размера - ничего.
void psram_alloc_shrink(PsramAlloc& a, PsramBlock& block, uint16_t pages);

// Вернуть страницы. Блок становится пустым: повторное освобождение
// ничего не портит.
void psram_alloc_free(PsramAlloc& a, PsramBlock& block);

// Страниц в отмеченных блоках.
inline uint32_t psram_kept_pages(const PsramAlloc& a) {
    uint32_t pages = 0;
    for (const PsramBlock& b : a.keep) {
        pages += b.pages;
    }
    return pages;
}

// Занята ли страница. Для сверки учёта в тестах.
inline bool psram_alloc_page_busy(const PsramAlloc& a, uint16_t page) {
    return (a.busy[page >> 5] & (1u << (page & 31u))) != 0u;
}
// Самый длинный свободный прогон: его берёт блок трека.
uint16_t psram_alloc_largest_run(const PsramAlloc& a);

} // namespace soundsinth::memory
