// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>

#include "platform/os.h"

#include "core/audio/mixbus.h"

#include "player/audio/buffer_pool.h"
#include "player/audio/parked_task.h"

namespace player::audio {

// Задача, которая рендерит bus в pool до stop().
class RenderTask {
public:
    // busy_us_counter - необязательный счётчик микросекунд, когда ядро считало
    // звук. Копится только время render(), без ожидания свободного буфера:
    // делённое на прошедшее время - доля ядра на аудио.
    //
    // Указателем, а не полем: RenderTask пересоздаётся на каждый трек, а
    // счётчик должен пережить смену и быть виден другому ядру.
    RenderTask(soundsinth::audio::MixBus& bus, BufferPool& pool, std::atomic<uint32_t>* busy_us_counter = nullptr);
    ~RenderTask();

    RenderTask(const RenderTask&)            = delete;
    RenderTask& operator=(const RenderTask&) = delete;

    // Ждёт остановки задачи; до возврата вывод обязан забирать буферы, иначе
    // задача висит в end_write(). on_slow (может быть nullptr) зовётся раз в
    // ParkedTask::kStopWaitPortionMs с прошедшим временем.
    void stop(void (*on_slow)(uint32_t waited_ms) = nullptr);

    // Сколько байт стека задачи не тронуто за её жизнь; верно после stop().
    uint32_t stack_unused_bytes() const { return stack_unused_bytes_; }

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
    std::atomic<uint32_t>* busy_us_counter_ = nullptr;
    // Пишет задача рендера, читает app_task для строк diag - отсюда atomic.
    std::atomic<uint32_t> worst_render_us_{0};
    std::atomic<uint32_t> worst_gap_us_{0};
    std::atomic<uint32_t> worst_gap_render_us_{0};
    std::atomic<uint32_t> worst_gap_wait_us_{0};
    std::atomic<uint32_t> worst_gap_push_us_{0};
    // Пишет задача перед сигналом finished_ (ParkedTask), читает остановивший после stop().
    uint32_t stack_unused_bytes_ = 0;
    bool stopped_                = false;
};

} // namespace player::audio
