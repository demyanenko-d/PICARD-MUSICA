// SPDX-License-Identifier: MIT
#pragma once

// Задача рендера трека: шина микшера в пул буферов вывода.

#include <atomic>
#include <cstdint>

#include "platform/os.h"

#include "core/audio/mixbus.h"

#include "player/audio/buffer_pool.h"
#include "player/audio/parked_task.h"

namespace player::audio {

// Задача, которая рендерит bus в pool до stop(). Время render() копится в
// state::g_render_busy_us: без ожидания свободного буфера, делённое на
// прошедшее время - доля ядра на аудио. Разрушать - только после stop().
class RenderTask {
public:
    RenderTask(soundsinth::audio::MixBus& bus, BufferPool& pool);

    RenderTask(const RenderTask&)            = delete;
    RenderTask& operator=(const RenderTask&) = delete;

    // Ждёт остановки задачи; до возврата вывод обязан забирать буферы, иначе
    // задача висит в end_write(). on_slow (может быть nullptr) зовётся раз в
    // ParkedTask::kStopWaitPortionMs с прошедшим временем.
    void stop(StopWaitFn on_slow = nullptr);

    // Заминка вывода видна только как "рендер не успел". Разделяют причины:
    // самая долгая отрисовка буфера и самый большой промежуток между
    // готовыми буферами.
    uint32_t worst_render_us() const { return worst_render_us_.load(std::memory_order_relaxed); }
    uint32_t worst_gap_us() const { return worst_gap_us_.load(std::memory_order_relaxed); }
    // Отрисовка, что шла в самом большом промежутке: по ней видно, сколько из
    // него ядро считало, а сколько задача ждала.
    uint32_t worst_gap_render_us() const { return worst_gap_render_us_.load(std::memory_order_relaxed); }
    // Сколько из промежутка ушло на ожидание свободного буфера и сколько - на
    // ожидание места в очереди готовых. Второе значит, что рендер убежал
    // вперёд и ждёт вывод: передышка, а не заминка. Что осталось сверх них и
    // отрисовки - время, когда задачу не пускали на ядро.
    uint32_t worst_gap_wait_us() const { return worst_gap_wait_us_.load(std::memory_order_relaxed); }
    uint32_t worst_gap_push_us() const { return worst_gap_push_us_.load(std::memory_order_relaxed); }

private:
    friend class ParkedTask;
    void run();

    soundsinth::audio::MixBus& bus_;
    BufferPool& pool_;
    // Пишет задача рендера, читает app_task для строк diag - отсюда atomic.
    std::atomic<uint32_t> worst_render_us_{0};
    std::atomic<uint32_t> worst_gap_us_{0};
    std::atomic<uint32_t> worst_gap_render_us_{0};
    std::atomic<uint32_t> worst_gap_wait_us_{0};
    std::atomic<uint32_t> worst_gap_push_us_{0};
};

} // namespace player::audio
