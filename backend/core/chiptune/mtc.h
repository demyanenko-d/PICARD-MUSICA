// SPDX-License-Identifier: MIT
#pragma once

// Контейнер MTC (Multitrack Container): модули, которые звучат разом. Блоки
// IFF с длиной старшим байтом вперёд: MTC1 { NAME, AUTH, TRCK { DATA, ... } }.
// Несколько DATA в одном TRCK - варианты одной партии, берётся первый.

#include <cstdint>

namespace soundsinth::chiptune {

struct Mtc {
    static constexpr uint32_t kMaxParts = 4;
    struct Part {
        const uint8_t* data = nullptr;
        uint32_t size       = 0;
    };
    Part part[kMaxParts];
    uint32_t parts = 0;
    Part name, author; // без нуля в конце; size == 0 - нет

    static bool sniff(const uint8_t* data, uint32_t size);
    // false - контейнер битый, партий нет или их больше kMaxParts.
    bool parse(const uint8_t* data, uint32_t size);
};

} // namespace soundsinth::chiptune
