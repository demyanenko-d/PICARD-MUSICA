// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstdint>

#include "platform/os.h"
#include "player/base/config.h"

namespace player::audio {

// Буферы стерео int16 (чередование) и две очереди указателей: свободные и
// готовые. Один производитель, один потребитель. Потребитель - из
// прерывания (DMA I2S на плате, задача в роли прерывания на ПК), не блокируется: нет
// готового буфера - nullptr, что играть вместо, решает он.
//
// Буферы - член класса: на плате объект статический, 6 КБ.
class BufferPool {
public:
    static constexpr uint32_t kBufferCount     = SOUNDSINTH_AUDIO_BUFFER_COUNT;
    static constexpr uint32_t kFramesPerBuffer = SOUNDSINTH_AUDIO_BUFFER_FRAMES;

    BufferPool();
    ~BufferPool();

    BufferPool(const BufferPool&)            = delete;
    BufferPool& operator=(const BufferPool&) = delete;

    uint32_t frames_per_buffer() const { return kFramesPerBuffer; }

    // --- Производитель: задача рендера ---
    int16_t* begin_write();       // ждёт свободный буфер
    void end_write(int16_t* buf); // ждёт места в очереди готовых

    // --- Потребитель: прерывание ---
    const int16_t* try_begin_read_from_isr();
    void end_read_from_isr(const int16_t* buf);
    // Сколько готовых буферов ждёт в очередях, 0..SOUNDSINTH_RENDERED_QUEUE_DEPTH + 1.
    uint32_t rendered_count_from_isr() const;

    // --- Задача живых источников у вывода ---
    //
    // Живые источники машины дописывают готовый буфер задачей выше рендера и
    // кладут в слот у вывода: до звука два буфера, а не весь пул. Слот берёт
    // буферы из того же пула. fn(ctx, buf, n): buf == nullptr - буфер ушёл
    // на вывод без неё, источникам только шаг на n кадров.
    using Finish = void (*)(void* ctx, int16_t* buf, uint32_t n);
    void start_finish(Finish fn, void* ctx);
    // Буферов ушло на вывод без задачи живых источников.
    uint32_t finish_missed() const { return missed_.load(std::memory_order_relaxed); }

    // Из задачи, когда производитель остановлен: готовые, но не сыгранные
    // буферы - в свободные. Иначе новый трек начнётся с конца старого.
    void drain_rendered();

private:
    static void finish_task(void* arg);

    // alignas(4): стерео-кадр можно писать одним словом.
    //
    // Блок сверх выдаваемых, всегда нулевой: опоздавший обработчик I2S,
    // перезапущенный chain_to, играет память за последним буфером - без
    // хвоста это шум на полной шкале.
    alignas(4) int16_t storage_[(kBufferCount + 1) * kFramesPerBuffer * 2];
    platform::Queue* free_queue_;
    platform::Queue* rendered_queue_;
    platform::Queue* final_queue_;   // слот у вывода, один буфер
    platform::Semaphore* slot_free_; // вывод забрал из слота
    Finish finish_    = nullptr;
    void* finish_ctx_ = nullptr;
    // Задача живых источников взяла буфер очереди готовых: брать мимо неё
    // нельзя - буферы ушли бы на вывод не по порядку.
    std::atomic<bool> holding_{false};
    std::atomic<uint32_t> missed_{0};
};

} // namespace player::audio
