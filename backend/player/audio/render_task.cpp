// SPDX-License-Identifier: MIT
#include "player/audio/render_task.h"

#include "platform/clock.h"

#include "player/audio/test_tone.h"
#include "player/base/config.h"
#include "player/state/telemetry.h"

namespace player::audio {

namespace {

ParkedTask s_task;

// Трек тяжелее ядра: рендер не ждёт вывод и не пускает задачи ниже, плеер не
// слышит команд. Столько работы без ожидания - и пауза; звук при такой
// нагрузке всё равно с пропусками.
constexpr uint32_t kBusyLimitUs = 100000;
constexpr uint32_t kRestMs      = 5;
constexpr uint32_t kWaitedUs    = 50; // ожидание длиннее обычного вызова очереди

} // namespace

RenderTask::RenderTask(soundsinth::audio::MixBus& bus, BufferPool& pool) : bus_(bus), pool_(pool) {
    if (!s_task.created()) {
        s_task.create<RenderTask, &RenderTask::run>(platform::TaskRole::Render, "render_task", SOUNDSINTH_RENDER_TASK_PRIORITY);
    }
    s_task.launch(this);
}

void RenderTask::stop(StopWaitFn on_slow) {
    s_task.request_stop();
    s_task.wait_stopped(on_slow);
}

void RenderTask::run() {
    uint32_t prev_done_us = 0;
    // Ожидание места в очереди готовых у прошлого буфера: оно попадает в
    // нынешний промежуток, а замеряется в конце прошлого оборота.
    uint32_t prev_push_us = 0;
    bool have_prev        = false;
    uint32_t busy_from_us = platform::time_us();
    while (!s_task.stop_requested()) {
        const uint32_t wait0   = platform::time_us();
        int16_t* w             = pool_.begin_write(); // ожидание, это не занятость ядра
        const uint32_t t0      = platform::time_us();
        const uint32_t wait_us = t0 - wait0;
        // Проверка выхода: сигнал генератора вместо шины целиком. На частоте
        // вывода выше 44100 шина не считается: буфер короче во столько же раз.
        // Слово генератора - одним чтением: иначе выключение между двумя
        // чтениями оставляет буфер без шины и без тона.
        if (test_tone_on()) {
            test_tone_fill(w, BufferPool::kFramesPerBuffer);
        } else {
            bus_.render(w, BufferPool::kFramesPerBuffer);
        }
        const uint32_t done_us   = platform::time_us();
        const uint32_t render_us = done_us - t0;
        // Писатель один - load и store, без RMW (читает другое ядро).
        state::g_render_busy_us.store(state::g_render_busy_us.load(std::memory_order_relaxed) + render_us, std::memory_order_relaxed);
        if (render_us > worst_render_us_.load(std::memory_order_relaxed)) {
            worst_render_us_.store(render_us, std::memory_order_relaxed);
        }
        // Промежуток между готовыми буферами: в него входит и ожидание
        // свободного буфера в begin_write, но пока вывод успевает, ждать там
        // нечего - буфер освобождается раньше.
        if (have_prev) {
            const uint32_t gap = done_us - prev_done_us;
            if (gap > worst_gap_us_.load(std::memory_order_relaxed)) {
                worst_gap_us_.store(gap, std::memory_order_relaxed);
                worst_gap_render_us_.store(render_us, std::memory_order_relaxed);
                worst_gap_wait_us_.store(wait_us, std::memory_order_relaxed);
                worst_gap_push_us_.store(prev_push_us, std::memory_order_relaxed);
            }
        }
        prev_done_us = done_us;
        have_prev    = true;
        pool_.end_write(w);
        prev_push_us = platform::time_us() - done_us;
        if (wait_us > kWaitedUs || prev_push_us > kWaitedUs) {
            busy_from_us = done_us;
        } else if (done_us - busy_from_us > kBusyLimitUs) {
            platform::os_task_delay_ms(kRestMs);
            busy_from_us = platform::time_us();
        }
    }
}

} // namespace player::audio
