// SPDX-License-Identifier: MIT
#include "core/memory/arena.h"

namespace soundsinth::memory {

void arena_init(Arena& arena, uint8_t* base, size_t capacity) {
    arena          = Arena{};
    arena.base     = base;
    arena.capacity = capacity;
    arena.floor    = capacity;
}

void* arena_keep(Arena& arena, size_t size, size_t align) {
    if (arena.offset != arena.keep) return nullptr;
    void* const p = arena_alloc(arena, size, align);
    if (p != nullptr) arena.keep = arena.offset;
    return p;
}

void* arena_alloc(Arena& arena, size_t size, size_t align) {
    const size_t aligned_offset = (arena.offset + (align - 1)) & ~(align - 1);
    // Граница - не потолок пула, а низ занятого временного буфера: они растут
    // навстречу.
    // Сравнение без сложения: огромный size не переполнит сумму.
    if (aligned_offset > arena.floor || size > arena.floor - aligned_offset) {
        return nullptr; // исчерпана, вызывающий проверяет nullptr
    }
    arena.offset = aligned_offset + size;
    arena_note_peak(arena);
    return arena.base + aligned_offset;
}

void* arena_alloc_array(Arena& arena, uint32_t count, size_t size, size_t align) {
    const uint64_t bytes = static_cast<uint64_t>(count) * size;
    if (bytes > arena.capacity) return nullptr;
    return arena_alloc(arena, static_cast<size_t>(bytes), align);
}

} // namespace soundsinth::memory
