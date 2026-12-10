// SPDX-License-Identifier: MIT
#include <cstdint>
#include <cstdlib>

#include "platform/memory.h"
#include "platform/psram_tune.h"

#include "core/memory/psram_alloc.h" // kPsramChipBytes

namespace platform {

// malloc выравнивает на alignof(std::max_align_t) = memory::kArenaBaseAlign.
uint8_t* resident_storage_acquire(size_t bytes) {
    return static_cast<uint8_t*>(std::malloc(bytes));
}

void resident_storage_release(uint8_t* storage) {
    std::free(storage);
}

void hot_code_load(HotCode) {}

uint8_t* psram_base_acquire(size_t total_bytes) {
    return static_cast<uint8_t*>(std::malloc(total_bytes));
}

void psram_base_release(uint8_t* base) {
    std::free(base);
}

uint8_t* psram_write_alias(uint8_t* p, size_t /*bytes*/) {
    return p;
}

namespace {
PsramTiming s_timing{2, 4};
} // namespace

PsramTiming psram_timing() {
    return s_timing;
}

void psram_timing_set(PsramTiming t) {
    s_timing = t;
}

// Окно - свой блок на всё время работы: на ПК чипа нет, тест гоняет его.
PsramTestWindow psram_test_window() {
    static uint8_t* const chip = static_cast<uint8_t*>(std::malloc(soundsinth::memory::kPsramChipBytes));
    return {chip, chip, chip != nullptr ? soundsinth::memory::kPsramChipBytes : 0u};
}

void psram_test_sync() {}

} // namespace platform
