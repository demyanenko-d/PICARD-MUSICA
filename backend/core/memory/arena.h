// SPDX-License-Identifier: MIT
#pragma once

// Линейный распределитель без освобождения отдельных объектов,
// сбрасывается целиком. Память под него даёт платформа.

#include <cstddef>
#include <cstdint>
#include <new>
#include <type_traits>

#include "util/align.h"

namespace soundsinth::memory {

// Смещение выравнивается от базы, поэтому база выровнена не хуже любого
// типа, который кладут в арену.
inline constexpr size_t kArenaBaseAlign = alignof(std::max_align_t);

using util::align_up;

struct Arena {
    uint8_t* base   = nullptr;
    size_t capacity = 0;
    size_t offset   = 0;
    // Сверху того же пула вниз растут временные буферы трека (TrackScratch).
    // Встреча с ареной - отказ, а не порча. capacity - пока буфера нет.
    size_t floor = 0;
    // Пик занятого пула за трек (метаданные плюс временный буфер в тот
    // момент): сумма максимумов завышена.
    size_t peak = 0;
    // Начало пула, которое сброс не трогает: память того, что живёт дольше
    // трека (живые чипы). Берётся через arena_keep.
    size_t keep = 0;
    // Верх пула, отданный на время трека окну сменного кода
    // (arena_hold_top): capacity на это время меньше, сброс возвращает.
    size_t held = 0;
};

// Отметить занятое: зовут после каждой выдачи, и арены, и временного буфера.
inline void arena_note_peak(Arena& arena) {
    const size_t busy = arena.offset + (arena.capacity - arena.floor);
    if (busy > arena.peak) arena.peak = busy;
}

void arena_init(Arena& arena, uint8_t* base, size_t capacity);
// nullptr, если арена исчерпана; align - степень двойки, не больше
// kArenaBaseAlign.
void* arena_alloc(Arena& arena, size_t size, size_t align);
// Взять память в неприкосновенном начале пула: её не трогает сброс на
// новый трек. Только пока в арене нет метаданных трека; nullptr - они уже
// есть или места нет.
void* arena_keep(Arena& arena, size_t size, size_t align);
// Сброс на новый трек: метаданные выше keep, граница временного буфера и
// окно сменного кода. Движок прошлого трека к этому моменту снесён.
inline void arena_reset(Arena& arena) {
    arena.capacity += arena.held;
    arena.held      = 0;
    arena.offset    = arena.keep;
    arena.floor     = arena.capacity;
    arena.peak      = 0;
}
// Отдать верх пула до сброса на новый трек. false - там уже лежат метаданные
// или временный буфер.
inline bool arena_hold_top(Arena& arena, size_t bytes) {
    if (arena.held != 0) return true;
    if (arena.floor != arena.capacity || arena.offset + bytes > arena.capacity) return false;
    arena.capacity -= bytes;
    arena.floor     = arena.capacity;
    arena.held      = bytes;
    return true;
}
// Сколько осталось между ареной и занятым временным буфером.
inline size_t arena_free(const Arena& arena) {
    return arena.floor > arena.offset ? arena.floor - arena.offset : 0;
}
inline size_t arena_used(const Arena& arena) {
    return arena.offset;
}

// count объектов по size байт: count * size считается в 64 битах. nullptr -
// арена исчерпана; count == 0 - указатель на текущий конец, как arena_alloc(0).
void* arena_alloc_array(Arena& arena, uint32_t count, size_t size, size_t align);

// count объектов T с value-init, как T arr[N]{}.
template <typename T>
T* arena_new(Arena& arena, uint32_t count = 1) {
    static_assert(alignof(T) <= kArenaBaseAlign, "the alignment is no larger than the arena base");
    // Арена сбрасывается без деструкторов.
    static_assert(std::is_trivially_destructible_v<T>, "arena objects are trivially destructible");
    T* p = static_cast<T*>(arena_alloc_array(arena, count, sizeof(T), alignof(T)));
    if (p == nullptr) return nullptr;
    for (uint32_t i = 0; i < count; ++i) {
        new (&p[i]) T();
    }
    return p;
}

} // namespace soundsinth::memory
