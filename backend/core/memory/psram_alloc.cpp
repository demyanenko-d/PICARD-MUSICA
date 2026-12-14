// SPDX-License-Identifier: MIT
#include "core/memory/psram_alloc.h"

#include <cstring>

namespace soundsinth::memory {

namespace {

// Слово и разряд страницы в карте занятости.
uint32_t word_of(uint32_t page) {
    return page >> 5;
}
uint32_t bit_of(uint32_t page) {
    return 1u << (page & 31u);
}

// Занять pages страниц с first: карта, счёт свободных, верхняя граница.
void occupy(PsramAlloc& a, uint16_t first, uint16_t pages) {
    for (uint16_t i = 0; i < pages; ++i) {
        const uint16_t p    = static_cast<uint16_t>(first + i);
        a.busy[word_of(p)] |= bit_of(p);
    }
    a.free_pages       = static_cast<uint16_t>(a.free_pages - pages);
    const uint16_t top = static_cast<uint16_t>(first + pages);
    if (top > a.high_water) a.high_water = top;
}

// Освободить pages страниц с first: карта и счёт свободных.
void vacate(PsramAlloc& a, uint16_t first, uint16_t pages) {
    for (uint16_t i = 0; i < pages; ++i) {
        const uint16_t p    = static_cast<uint16_t>(first + i);
        a.busy[word_of(p)] &= ~bit_of(p);
    }
    a.free_pages = static_cast<uint16_t>(a.free_pages + pages);
}

// Пустая карта на page_count страниц (не больше kMaxSamplePageCount);
// отметки keep и kept_lost не трогает.
void clear_pages(PsramAlloc& a, uint16_t page_count) {
    a.page_count  = page_count > kMaxSamplePageCount ? static_cast<uint16_t>(kMaxSamplePageCount) : page_count;
    a.free_pages  = a.page_count;
    a.double_free = 0;
    a.high_water  = 0;
    std::memset(a.busy, 0, sizeof(a.busy));
}

// Свободны ли pages страниц подряд с first. За page_count - заняты.
bool run_free(const PsramAlloc& a, uint16_t first, uint16_t pages) {
    if (static_cast<uint32_t>(first) + pages > a.page_count) return false;
    for (uint16_t i = 0; i < pages; ++i) {
        if (psram_alloc_page_busy(a, static_cast<uint16_t>(first + i))) return false;
    }
    return true;
}

// Отметка "пережить смену трека" держит копию блока, а не ссылку: без
// правки копии на смене трека прирост от расширения уходит новому треку,
// пока владелец продолжает в него писать.
void keep_resize(PsramAlloc& a, uint16_t first, uint16_t pages) {
    for (PsramBlock& k : a.keep) {
        if (k.valid() && k.first == first) {
            k.pages = pages;
            return;
        }
    }
}

} // namespace

void psram_alloc_reset(PsramAlloc& a, uint16_t page_count) {
    clear_pages(a, page_count);
    for (PsramBlock& k : a.keep) {
        k = PsramBlock{};
    }
}

PsramBlock psram_alloc(PsramAlloc& a, uint16_t pages) {
    PsramBlock block;
    if (pages == 0 || pages > a.free_pages) return block;
    // Первый подходящий: прогоны берутся с начала, поэтому долгоживущие
    // блоки, взятые при загрузке, ложатся с краю и не режут середину.
    //
    // Полностью занятое слово карты пропускается целиком: сэмплы просят по
    // странице, и обход по разрядам стоит N(N+1)/2 проверок на N страниц.
    // Ответ тот же, проверок в 32 раза меньше.
    uint16_t run = 0;
    for (uint16_t p = 0; p < a.page_count;) {
        if ((p & 31u) == 0 && static_cast<uint16_t>(p + 32u) <= a.page_count && a.busy[word_of(p)] == 0xffffffffu) {
            run = 0;
            p   = static_cast<uint16_t>(p + 32u);
            continue;
        }
        if (psram_alloc_page_busy(a, p)) {
            run = 0;
            ++p;
            continue;
        }
        ++p;
        if (++run < pages) continue;
        // p уже за последней страницей прогона.
        const uint16_t first = static_cast<uint16_t>(p - pages);
        occupy(a, first, pages);
        block.first = first;
        block.pages = pages;
        return block;
    }
    return block;
}

bool psram_alloc_extend(PsramAlloc& a, PsramBlock& block, uint16_t more) {
    if (!block.valid() || more == 0) return false;
    const uint16_t next = static_cast<uint16_t>(block.first + block.pages);
    if (!run_free(a, next, more)) return false;
    occupy(a, next, more);
    block.pages = static_cast<uint16_t>(block.pages + more);
    keep_resize(a, block.first, block.pages);
    return true;
}

bool psram_alloc_keep(PsramAlloc& a, const PsramBlock& block) {
    if (!block.valid()) return false;
    for (PsramBlock& k : a.keep) {
        if (!k.valid()) {
            k = block;
            return true;
        }
    }
    return false;
}

void psram_alloc_release_track(PsramAlloc& a, uint16_t page_count) {
    clear_pages(a, page_count);
    for (PsramBlock& k : a.keep) {
        if (!k.valid()) continue;
        // Выше новой границы - страницы уже не наши, держать отметку
        // нельзя: иначе учёт говорит "занято" о том, чего нет.
        if (static_cast<uint32_t>(k.first) + k.pages > a.page_count) {
            ++a.kept_lost;
            k = PsramBlock{};
            continue;
        }
        occupy(a, k.first, k.pages);
    }
}

void psram_alloc_drop_kept(PsramAlloc& a, PsramBlock& block) {
    for (PsramBlock& k : a.keep) {
        if (k.valid() && k.first == block.first && k.pages == block.pages) {
            k = PsramBlock{};
            break;
        }
    }
    psram_alloc_free(a, block);
}

void psram_alloc_shrink(PsramAlloc& a, PsramBlock& block, uint16_t pages) {
    if (!block.valid() || pages >= block.pages) return;
    if (pages == 0) {
        psram_alloc_free(a, block);
        return;
    }
    const uint16_t first_freed = static_cast<uint16_t>(block.first + pages);
    const uint16_t freed       = static_cast<uint16_t>(block.pages - pages);
    vacate(a, first_freed, freed);
    block.pages = pages;
    keep_resize(a, block.first, block.pages);
}

void psram_alloc_free(PsramAlloc& a, PsramBlock& block) {
    if (!block.valid()) return;
    // Свободная страница внутри возвращаемого блока значит, что блок
    // возвращают второй раз или он налез на чужой: биты и счёт свободных
    // остаются как были, чужие страницы не освобождаются.
    for (uint16_t i = 0; i < block.pages; ++i) {
        if (!psram_alloc_page_busy(a, static_cast<uint16_t>(block.first + i))) {
            ++a.double_free;
            block = PsramBlock{};
            return;
        }
    }
    vacate(a, block.first, block.pages);
    block = PsramBlock{};
}

uint16_t psram_alloc_largest_run(const PsramAlloc& a) {
    uint16_t best = 0;
    uint16_t run  = 0;
    for (uint16_t p = 0; p < a.page_count; ++p) {
        if (psram_alloc_page_busy(a, p)) {
            run = 0;
            continue;
        }
        if (++run > best) best = run;
    }
    return best;
}

} // namespace soundsinth::memory
