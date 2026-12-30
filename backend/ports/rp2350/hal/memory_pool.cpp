// SPDX-License-Identifier: MIT
// Без кучи: арена - статический пул из скрипта компоновщика. Размер пула и
// окна сменного кода расходится с ядром (kResidentMetadataBytes,
// kHotWindowBytes) - panic в resident_storage_acquire на первом старте.
//
// PSRAM на МК - фиксированный адрес QMI XIP; QMI настраивает psram_init()
// при старте (Core0, до multicore_launch_core1), после записи флеша его
// восстанавливает config_flash; здесь только отдаётся указатель.

#include "platform/memory.h"

#include <cstdint>
#include <cstring>

#include "hardware/sync.h" // __dsb, __isb
#include "hardware/xip_cache.h"
#include "pico.h" // panic()

#include "platform/psram_tune.h"

#include "core/memory/track_memory.h" // kResidentMetadataBytes, kArenaBaseAlign

#include "psram/psram_driver.h"
#include "psram/psram_pins.h"

// Пул арены, окно сменного кода в его верхе и образы кода, загружаемого в
// окно, во флеше: символы компоновщика.
extern "C" uint8_t __arena_pool_start__[], __hot_window_start__[], __hot_window_end__[];
extern "C" const uint8_t __load_start_hot_z80[], __load_stop_hot_z80[], __load_start_hot_opm[], __load_stop_hot_opm[], __load_start_hot_m68k[],
    __load_stop_hot_m68k[], __load_start_hot_sid[], __load_stop_hot_sid[];

namespace platform {

namespace {

bool s_resident_taken = false;

size_t span(const uint8_t* from, const uint8_t* to) {
    return static_cast<size_t>(reinterpret_cast<uintptr_t>(to) - reinterpret_cast<uintptr_t>(from));
}

} // namespace

uint8_t* resident_storage_acquire(size_t bytes) {
    // Пул берётся один раз, ровно своего размера; размер окна - как в ядре.
    // Иначе panic: nullptr дал бы неработающую загрузку трека без причины, а
    // чужой размер - арену в чужой памяти.
    const size_t pool   = span(__arena_pool_start__, __hot_window_end__);
    const size_t window = span(__hot_window_start__, __hot_window_end__);
    if (s_resident_taken || bytes != pool || window != soundsinth::memory::kHotWindowBytes) {
        panic("resident_storage_acquire: pool %zu B with the window %zu B, requested %zu B, taken=%d", pool, window, bytes, static_cast<int>(s_resident_taken));
    }
    s_resident_taken = true;
    // Секция пула при старте не обнуляется.
    std::memset(__arena_pool_start__, 0, pool);
    return __arena_pool_start__;
}

void hot_code_load(HotCode which) {
    const uint8_t* from = nullptr;
    const uint8_t* to   = nullptr;
    switch (which) {
        case HotCode::Z80:
            from = __load_start_hot_z80;
            to   = __load_stop_hot_z80;
            break;
        case HotCode::Opm:
            from = __load_start_hot_opm;
            to   = __load_stop_hot_opm;
            break;
        case HotCode::M68k:
            from = __load_start_hot_m68k;
            to   = __load_stop_hot_m68k;
            break;
        case HotCode::Sid:
            from = __load_start_hot_sid;
            to   = __load_stop_hot_sid;
            break;
    }
    std::memcpy(__hot_window_start__, from, static_cast<size_t>(to - from));
}

void resident_storage_release(uint8_t* /*storage*/) {
    // Пул статический. track_memory_destroy() на плате не вызывается;
    // повторный запрос упрётся в panic выше, а не выдаст чужую память.
}

// Размер не проверяется: чип один, его объём - rp2350::psram::kSizeBytes.
uint8_t* psram_base_acquire(size_t /*total_bytes*/) {
    // QMI/XIP уже настроены psram_init() на Core0 до
    // track_memory_create() и запуска Core1; здесь отдаётся кэшируемый
    // write-back алиас.
    return reinterpret_cast<uint8_t*>(rp2350::psram::kXipBase);
}

void psram_base_release(uint8_t* /*base*/) {
    // PSRAM не освобождается: QMI настроен на всё время работы.
}

// Строки выбрасываются по адресу, не по set/way. Кэш общий у обоих ядер.
uint8_t* __not_in_flash_func(psram_write_alias)(uint8_t* p, size_t bytes) {
    constexpr uintptr_t kLineMask = XIP_CACHE_LINE_SIZE - 1u;
    const uintptr_t offset        = reinterpret_cast<uintptr_t>(p) - XIP_BASE;
    // Задетые строки целиком: невыровненный край оставил бы в кэше старые байты.
    const uintptr_t start = offset & ~kLineMask;
    const uintptr_t end   = (offset + bytes + kLineMask) & ~kLineMask;
    xip_cache_invalidate_range(start, end - start);
    return reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(p) + rp2350::psram::kXipNocacheOffset);
}

PsramTiming psram_timing() {
    uint32_t div = 0, rx = 0;
    rp2350::psram::psram_get_timing(div, rx);
    return {static_cast<uint8_t>(div), static_cast<uint8_t>(rx)};
}

void psram_timing_set(PsramTiming t) {
    rp2350::psram::psram_set_timing(t.clkdiv, t.rxdelay);
}

PsramTestWindow psram_test_window() {
    return {reinterpret_cast<uint8_t*>(rp2350::psram::kXipBase), reinterpret_cast<uint8_t*>(rp2350::psram::kXipNocacheBase),
            static_cast<uint32_t>(rp2350::psram::kSizeBytes)};
}

// Кэш общий, в нём и код флеша: в конфигураторе звука нет, лишние промахи
// не слышны.
void psram_test_sync() {
    rp2350::psram::psram_flush();
    __dsb();
    __isb();
}

} // namespace platform
