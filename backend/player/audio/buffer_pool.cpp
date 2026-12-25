// SPDX-License-Identifier: MIT
#include "player/audio/buffer_pool.h"

#include "platform/clock.h"
#include "platform/hot_path.h"
#include "util/single_writer.h"

#include "player/base/config.h"
#include "player/state/telemetry.h"

namespace player::audio {

BufferPool::BufferPool()
    : free_queue_(platform::os_queue_create(free_place_, free_items_, kBufferCount))
    , rendered_queue_(platform::os_queue_create(rendered_place_, rendered_items_, SOUNDSINTH_RENDERED_QUEUE_DEPTH))
    , live_slot_queue_(platform::os_queue_create(live_slot_place_, live_slot_items_, 1))
    , slot_free_(platform::os_sem_create(slot_free_place_, 1, 1)) {
    for (uint32_t i = 0; i < kBufferCount; ++i) {
        platform::os_queue_send(free_queue_, &storage_[i * kFramesPerBuffer * 2]);
    }
    // Хвост обнуляется здесь: пул строится размещающим new повторно, а на ПК
    // он локальная переменная (ports/pc/app/main.cpp) - не в обнулённой .bss.
    for (uint32_t i = kBufferCount * kFramesPerBuffer * 2; i < (kBufferCount + 1) * kFramesPerBuffer * 2; ++i) {
        storage_[i] = 0;
    }
}

BufferPool::~BufferPool() {
    platform::os_queue_destroy(free_queue_);
    platform::os_queue_destroy(rendered_queue_);
    platform::os_queue_destroy(live_slot_queue_);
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
    if (platform::os_queue_try_receive(live_slot_queue_, &item)) {
        platform::os_queue_send(free_queue_, item);
        platform::os_sem_post(slot_free_);
    }
}

void BufferPool::start_live_mix(LiveMixFn fn, void* user) {
    live_mix_user_ = user;
    live_mix_      = fn;
    platform::os_task_create_static(platform::TaskRole::Live, &live_mix_task, this, "live_task", SOUNDSINTH_RENDER_TASK_PRIORITY + 1u);
}

void BufferPool::live_mix_task(void* arg) {
    BufferPool& p = *static_cast<BufferPool*>(arg);
    uint32_t seen = 0;
    for (;;) {
        platform::os_sem_wait(p.slot_free_);
        // Метка - до приёма: прерывание между приёмом и меткой взяло бы
        // следующий буфер мимо этой задачи, и этот ушёл бы на вывод после него.
        p.holding_.store(true, std::memory_order_seq_cst);
        auto* const buf = static_cast<int16_t*>(platform::os_queue_receive(p.rendered_queue_));
        // Буфер ушёл мимо: источники отстали бы от вывода на буфер навсегда.
        // Догоняются на один, больше опоздание и не бывает.
        const uint32_t missed = p.missed_.load(std::memory_order_relaxed);
        const uint32_t t0     = platform::time_us();
        if (missed != seen) {
            seen = missed;
            p.live_mix_(p.live_mix_user_, nullptr, kFramesPerBuffer);
        }
        p.live_mix_(p.live_mix_user_, buf, kFramesPerBuffer);
        util::single_writer_add(state::g_live_busy_us, platform::time_us() - t0);
        platform::os_queue_send(p.live_slot_queue_, buf);
        p.holding_.store(false, std::memory_order_seq_cst);
    }
}

const int16_t* SOUNDSINTH_HOT_PATH(BufferPool::try_begin_read_from_isr)() {
    void* item = nullptr;
    if (platform::os_queue_try_receive_from_isr(live_slot_queue_, &item)) {
        platform::os_sem_post_from_isr(slot_free_);
        return static_cast<const int16_t*>(item);
    }
    // Слот пуст. Задача живых источников держит буфер - ждать её; не держит,
    // а готовый есть - её не пускали на ядро: буфер уходит без живых
    // источников.
    if (live_mix_ != nullptr && holding_.load(std::memory_order_seq_cst)) return nullptr;
    if (!platform::os_queue_try_receive_from_isr(rendered_queue_, &item)) {
        return nullptr;
    }
    if (live_mix_ != nullptr) util::single_writer_add(missed_, 1u);
    return static_cast<const int16_t*>(item);
}

uint32_t SOUNDSINTH_HOT_PATH(BufferPool::rendered_count_from_isr)() const {
    return platform::os_queue_count_from_isr(rendered_queue_) + platform::os_queue_count_from_isr(live_slot_queue_);
}

void SOUNDSINTH_HOT_PATH(BufferPool::end_read_from_isr)(const int16_t* buf) {
    platform::os_queue_send_from_isr(free_queue_, const_cast<int16_t*>(buf));
}

} // namespace player::audio
