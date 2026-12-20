// SPDX-License-Identifier: MIT
// Рендер путём платы (--through-pool): RenderTask, пул буферов, круги останова.

#include <atomic>
#include <cstdio>

#include "FreeRTOS.h"
#include "task.h"
#include "core/sequencer/tracker_engine.h"
#include "player/audio/render_task.h"
#include "player/audio/sequencer_task.h"
#include "pc/wav_writer.h"

#include "app.h"

namespace pc::app {

namespace {

// --- Рендер путём платы (--through-pool) ---
//
// RenderTask пишет в пул, потребитель в роли прерывания I2S забирает буферы
// вызовами *_from_isr и сразу возвращает. WAV обязан совпасть с прямым
// рендером: потерянный, повторённый или переставленный буфер меняет md5.
// Затем круги "RenderTask создать - остановить" при живом потребителе, как
// на каждой смене трека: после каждого круга все буферы пула снова в
// обороте, куча FreeRTOS до и после одна.
//
// Потребитель - задача выше RenderTask по приоритету, как прерывание. Порт
// FreeRTOS для Windows в *_from_isr прерывания не маскирует, и тик может
// переключить задачи посреди операции над очередью; критическая секция
// заменяет маску прерываний платы.
constexpr uint32_t kPoolBuffers     = player::audio::BufferPool::kBufferCount;
constexpr uint32_t kPoolCycles      = 100;
constexpr uint32_t kPoolStopLimitMs = 3000;

struct PoolSink {
    player::audio::BufferPool* pool = nullptr;
    pc::WavWriter* wav              = nullptr; // nullptr - буферы только считаются
    std::atomic<uint32_t> frames_left{0};      // сколько кадров ещё писать в wav
    std::atomic<uint32_t> reads{0};
    const int16_t* seen[kPoolBuffers] = {};
    uint32_t distinct                 = 0;
    uint32_t foreign                  = 0; // указатель вне пула или седьмой разный
    std::atomic<bool> quit{false};
    platform::Semaphore* exited = nullptr;
    platform::OsObjectPlace exited_place;
};

void pool_sink_task(void* arg) {
    PoolSink& s           = *static_cast<PoolSink*>(arg);
    const uint32_t frames = player::audio::BufferPool::kFramesPerBuffer;
    while (!s.quit.load()) {
        taskENTER_CRITICAL();
        const int16_t* buf = s.pool->try_begin_read_from_isr();
        taskEXIT_CRITICAL();
        if (buf == nullptr) {
            platform::os_task_delay_ms(1);
            continue;
        }
        const uint32_t left = s.frames_left.load();
        if (s.wav != nullptr && left > 0) {
            const uint32_t take = left < frames ? left : frames;
            s.wav->write_frames(buf, take);
            s.frames_left.store(left - take);
        }
        uint32_t i = 0;
        while (i < s.distinct && s.seen[i] != buf)
            ++i;
        if (i == s.distinct) {
            if (s.distinct < kPoolBuffers)
                s.seen[s.distinct++] = buf;
            else
                ++s.foreign;
        }
        taskENTER_CRITICAL();
        s.pool->end_read_from_isr(buf);
        taskEXIT_CRITICAL();
        s.reads.fetch_add(1);
    }
    platform::os_sem_post(s.exited);
    platform::os_task_delete_self();
}

void pool_stop_slow(uint32_t waited_ms) {
    std::printf("pool: stopping RenderTask waits %u ms\n", (unsigned)waited_ms);
    if (waited_ms >= kPoolStopLimitMs) {
        std::printf("pool: RenderTask did not stop - FAIL\n");
        std::exit(2);
    }
}

// Один круг: потребитель и RenderTask живут, пока потребитель не прочтёт
// min_reads буферов и не допишет WAV; stop() - при живом потребителе.
// Возвращает число разных буферов, прошедших через потребителя.
uint32_t pool_cycle(soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, pc::WavWriter* wav, uint32_t frames, uint32_t min_reads, uint32_t* foreign,
                    soundsinth::engine::TrackerEngine* engine) {
    const size_t heap_at_start = xPortGetFreeHeapSize();
    PoolSink s;
    s.pool = &pool;
    s.wav  = wav;
    s.frames_left.store(frames);
    s.exited = platform::os_sem_create(s.exited_place, 0, 1);
    platform::os_task_create(&pool_sink_task, &s, "pool_sink", 256, SOUNDSINTH_RENDER_TASK_PRIORITY + 1);
    {
        // Секвенсор своей задачей, как на плате: круги проверяют и его
        // парковку между треками, а WAV обязан совпасть с прямым рендером -
        // тик через задачу порядок работы не меняет.
        alignas(player::audio::SequencerTask) static uint8_t s_seq_storage[sizeof(player::audio::SequencerTask)];
        player::audio::SequencerTask* seq = nullptr;
        if (engine != nullptr) {
            seq = new (s_seq_storage) player::audio::SequencerTask(*engine);
            engine->set_tick_runner(&player::audio::SequencerTask::run_tick, seq);
        }
        player::audio::RenderTask render_task(bus, pool);
        uint32_t idle_ms    = 0;
        uint32_t last_reads = 0;
        while (s.frames_left.load() > 0 || s.reads.load() < min_reads) {
            platform::os_task_delay_ms(1);
            const uint32_t r = s.reads.load();
            idle_ms          = r == last_reads ? idle_ms + 1 : 0;
            last_reads       = r;
            if (idle_ms >= kPoolStopLimitMs) {
                std::printf("pool: consumer %u ms without buffers - FAIL\n", (unsigned)idle_ms);
                std::exit(2);
            }
        }
        render_task.stop(&pool_stop_slow);
        // Секвенсор - после рендера: иначе рендер повис бы в ожидании тика.
        if (seq != nullptr) {
            seq->stop();
            engine->set_tick_runner(nullptr, nullptr);
            seq->~SequencerTask();
        }
    }
    s.quit.store(true);
    platform::os_sem_wait(s.exited);
    platform::os_sem_destroy(s.exited);
    pool.drain_rendered();
    *foreign += s.foreign;
    // Стеки удалённых задач освобождает задача простоя: без ожидания
    // следующий круг не находит места в куче FreeRTOS. Под нагрузкой ПК
    // простой доходит до них не сразу.
    for (uint32_t ms = 0; xPortGetFreeHeapSize() < heap_at_start && ms < 1000; ++ms)
        platform::os_task_delay_ms(1);
    return s.distinct;
}

} // namespace

void render_through_pool(soundsinth::audio::MixBus& bus, player::audio::BufferPool& pool, const char* path, uint32_t total_frames,
                         soundsinth::engine::TrackerEngine* engine) {
    pc::WavWriter wav;
    if (!wav.open(path, kSampleRate)) {
        std::fprintf(stderr, "could not open %s for writing\n", path);
        return;
    }
    uint32_t foreign = 0;
    uint32_t bad     = 0;
    if (pool_cycle(bus, pool, &wav, total_frames, 0, &foreign, engine) != kPoolBuffers &&
        total_frames >= kPoolBuffers * player::audio::BufferPool::kFramesPerBuffer)
        ++bad;
    wav.close();
    std::printf("written %s (%u frames, %.2f s) through the pool\n", path, total_frames, static_cast<double>(total_frames) / kSampleRate);

    // Удалённые задачи освобождает задача простоя - дать ей пройти.
    platform::os_task_delay_ms(10);
    const size_t heap_before = xPortGetFreeHeapSize();
    for (uint32_t c = 0; c < kPoolCycles; ++c) {
        if (pool_cycle(bus, pool, nullptr, 0, 2 * kPoolBuffers, &foreign, engine) != kPoolBuffers) ++bad;
    }
    platform::os_task_delay_ms(10);
    const size_t heap_after = xPortGetFreeHeapSize();
    std::printf("pool: rounds %u, not all %u buffers in rotation %u, foreign %u, FreeRTOS heap %s\n", (unsigned)(kPoolCycles + 1), (unsigned)kPoolBuffers,
                (unsigned)bad, (unsigned)foreign, heap_before == heap_after ? "same" : "CHANGED");
    if (heap_before != heap_after) {
        std::printf("pool: heap %zu -> %zu\n", heap_before, heap_after);
    }
}

} // namespace pc::app
