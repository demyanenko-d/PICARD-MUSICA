// SPDX-License-Identifier: MIT
// Вывод звуковой цепочки на ПК: задача забирает готовые буферы пула и
// пишет их в WAV в темпе реального времени (пауза на длину буфера).
// Счётчиков заминок нет.
#include "FreeRTOS.h"
#include "task.h"

#include "player/hal/audio_out.h"
#include "player/hal/flash_cache.h"
#include "player/audio/buffer_pool.h"

#include "standalone.h"

namespace {

player::audio::BufferPool* s_pool = nullptr;
uint32_t s_rate_hz                = 0;
volatile bool s_silent            = false;

void audio_out_task(void*) {
    for (;;) {
        const int16_t* buf = s_pool->try_begin_read_from_isr();
        if (buf == nullptr) {
            vTaskDelay(1);
            continue;
        }
        if (!s_silent) pc::standalone::wav_put(buf, player::audio::BufferPool::kFramesPerBuffer);
        s_pool->end_read_from_isr(buf);
        vTaskDelay(pdMS_TO_TICKS(player::audio::BufferPool::kFramesPerBuffer * 1000u / s_rate_hz));
    }
}

} // namespace

namespace player::hal {

void audio_out_start(audio::BufferPool& pool, uint32_t sample_rate_hz) {
    s_pool    = &pool;
    s_rate_hz = sample_rate_hz;
    xTaskCreate(&audio_out_task, "audio_out", 1024, nullptr, tskIDLE_PRIORITY + 3, nullptr);
}

void audio_out_set_silent(bool silent) {
    s_silent = silent;
}

void audio_out_set_rate(uint32_t sample_rate_hz) {
    s_rate_hz = sample_rate_hz;
}

uint64_t audio_out_rate_millihz() {
    return static_cast<uint64_t>(s_rate_hz) * 1000u;
}

uint32_t audio_out_underruns() {
    return 0;
}

uint32_t audio_out_underruns_bg() {
    return 0;
}

uint32_t audio_out_late() {
    return 0;
}

ReadyStats audio_out_ready_stats() {
    return {};
}

void flash_cache_poll() {}

void flash_cache_take(uint64_t& accesses, uint64_t& hits) {
    accesses = 0;
    hits     = 0;
}

} // namespace player::hal
