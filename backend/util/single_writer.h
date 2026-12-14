// SPDX-License-Identifier: MIT
#pragma once

// Счётчик с одним писателем: прибавка чтением и записью, без fetch_add.
// fetch_add на RP2350 - цикл LDREX/STREX, а в PSRAM эти команды не
// завершаются; при одном писателе он и не нужен. Читатель видит старое или
// новое значение целиком.

#include <atomic>
#include <cstdint>

namespace util {

template <class T>
inline void single_writer_add(std::atomic<T>& a, uint32_t n, std::memory_order order = std::memory_order_relaxed) {
    a.store(static_cast<T>(a.load(std::memory_order_relaxed) + n), order);
}

} // namespace util
