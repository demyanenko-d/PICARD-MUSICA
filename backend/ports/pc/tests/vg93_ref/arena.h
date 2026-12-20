// SPDX-License-Identifier: MIT
#pragma once

// Выделение подряд из области владельца; освобождения нет, область
// сбрасывается вместе с образом.

#include <cstddef>
#include <cstdint>

#include "util/align.h"

namespace devices::bdi {

struct Arena {
    uint8_t* base = nullptr;
    size_t size   = 0;
    size_t used   = 0;
    void* take(size_t n) {
        const size_t at = util::align_up(used, 4u);
        if (base == nullptr || at + n > size) return nullptr;
        used = at + n;
        return base + at;
    }
};

} // namespace devices::bdi
