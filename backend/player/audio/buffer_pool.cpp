// SPDX-License-Identifier: MIT
#include "player/audio/buffer_pool.h"

#include "platform/hot_path.h"
#include "player/base/config.h"

namespace player::audio {

// Стек задачи живых источников - потолок роли в платформе.
static_assert(SOUNDSINTH_LIVE_TASK_STACK_WORDS == platform::kOsTaskStackWords[static_cast<uint32_t>(platform::TaskRole::Live)],
              "stack size key and the platform stack ceiling disagree");

BufferPool::BufferPool()
    : free_queue_(platform::os_queue_create(kBufferCount))
    , rendered_queue_(platform::os_queue_create(SOUNDSINTH_RENDERED_QUEUE_DEPTH))
    , final_queue_(platform::os_queue_create(1))
    , slot_free_(platform::os_sem_create(1, 1)) {
    for (uint32_t i = 0; i < kBufferCount; ++i) {
        platform::os_queue_send(free_queue_, &storage_[i * kFramesPerBuffer * 2]);
    }
    // Хвост обнуляется здесь: пул строится размещающим new повторно.
    for (uint32_t i = kBufferCount * kFramesPerBuffer * 2; i < (kBufferCount + 1) * kFramesPerBuffer * 2; ++i) {
        storage_[i] = 0;
    }
}

BufferPool::~BufferPool() {
    platform::os_queue_destroy(free_queue_);
    platform::os_queue_destroy(rendered_queue_);
    platform::os_queue_destroy(final_queue_);
    platform::os_sem_destroy(slot_free_);
}

int16_t* BufferPool::begin_write() {
    return static_cast<int16_t*>(platform::os_queue_receive(free_queue_));
}

void BufferPool::end_write(int16_t* buf) {
    platform::os_queue_send(rendered_queue_, buf);
}

void BufferPool::drain_rendered() {
    void* item = nullptr;
    while (platform::os_queue_try_receive(rendered_queue_, &item)) {
        platform::os_queue_send(free_queue_, item);
    }
    if (platform::os_queue_try_receive(final_queue_, &item)) {
        platform::os_queue_send(free_queue_, item);
        platform::os_sem_post(slot_free_);
    }
}

void BufferPool::start_finish(Finish fn, void* ctx) {
    finish_ctx_ = ctx;
    finish_     = fn;
    platform::os_task_create_static(platform::TaskRole::Live, &finish_task, this, "live_task", SOUNDSINTH_LIVE_TASK_STACK_WORDS,
                                    SOUNDSINTH_RENDER_TASK_PRIORITY + 1u);
}

void BufferPool::finish_task(void* arg) {
    BufferPool& p = *static_cast<BufferPool*>(arg);
    uint32_t seen = 0;
    for (;;) {
        platform::os_sem_wait(p.slot_free_);
        // Метка - до приёма: прерывание между приёмом и меткой взяло бы
        // следующий буфер мимо этой задачи, и этот ушёл бы на вывод после него.
        p.holding_.store(true);
        auto* const buf = static_cast<int16_t*>(platform::os_queue_receive(p.rendered_queue_));
        // Буфер ушёл мимо: источники отстали бы от вывода на буфер навсегда.
        // Догоняются на один, больше опоздание и не бывает.
        const uint32_t missed = p.missed_.load(std::memory_order_relaxed);
        if (missed != seen) {
            seen = missed;
            p.finish_(p.finish_ctx_, nullptr, kFramesPerBuffer);
        }
        p.finish_(p.finish_ctx_, buf, kFramesPerBuffer);
        platform::os_queue_send(p.final_queue_, buf);
        p.holding_.store(false);
    }
}

const int16_t* SOUNDSINTH_HOT_PATH(BufferPool::try_begin_read_from_isr)() {
    void* item = nullptr;
    if (platform::os_queue_try_receive_from_isr(final_queue_, &item)) {
        platform::os_sem_post_from_isr(slot_free_);
        return static_cast<const int16_t*>(item);
    }
    // Слот пуст. Задача живых источников держит буфер - ждать её; не держит,
    // а готовый есть - её не пускали на ядро: буфер уходит без живых
    // источников.
    if (finish_ != nullptr && holding_.load()) return nullptr;
    if (!platform::os_queue_try_receive_from_isr(rendered_queue_, &item)) {
        return nullptr;
    }
    if (finish_ != nullptr) missed_.store(missed_.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
    return static_cast<const int16_t*>(item);
}

uint32_t SOUNDSINTH_HOT_PATH(BufferPool::rendered_count_from_isr)() const {
    return platform::os_queue_count_from_isr(rendered_queue_) + platform::os_queue_count_from_isr(final_queue_);
}

void SOUNDSINTH_HOT_PATH(BufferPool::end_read_from_isr)(const int16_t* buf) {
    platform::os_queue_send_from_isr(free_queue_, const_cast<int16_t*>(buf));
}

} // namespace player::audio
