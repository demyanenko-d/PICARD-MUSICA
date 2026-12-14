// SPDX-License-Identifier: MIT
#pragma once

// Телеметрия Core0 для Core1 и хоста: позиция, каналы, измерители,
// нагрузка рендера и полифония.

#include <atomic>
#include <cstdint>

namespace player::state {

// --- Позиция и каналы: пишет Core0 раз в тик (наблюдатель тика движка),
// читает Core1.

// Текущая позиция в order-листе: по ней вытеснение решает, когда сэмпл
// понадобится.
extern std::atomic<uint16_t> g_order_pos;

// Текущая строка паттерна, для команд #61/#62 эмуляции General Sound.
// Гонка безобидна: опоздание на тик софт не различит.
extern std::atomic<uint16_t> g_row_pos;

// Поканальная телеметрия: нота и громкость первых четырёх каналов плюс
// тиков на строку - то, что показывают экраны плееров. Источник один на
// всех потребителей. Гонка безобидна по той же причине, что и у строки.
inline constexpr uint8_t kTelemetryChannels = 4;
extern std::atomic<uint8_t> g_channel_note[kTelemetryChannels];
extern std::atomic<uint8_t> g_channel_volume[kTelemetryChannels];
extern std::atomic<uint8_t> g_speed;

// Измерители выхода для телеметрии. Просит Core1: хост в начале сеанса
// заказал VU или спектр. Считает и пишет Core0. Шкала уровня - байт;
// g_vu - левый канал в младшем байте, правый в следующем;
// g_spectrum - 16 полос по байту, младшая полоса в младшем байте слова 0.
extern std::atomic<bool> g_meter_wanted;
inline void set_meter_wanted(bool on) {
    g_meter_wanted.store(on, std::memory_order_relaxed);
}
extern std::atomic<uint32_t> g_vu;
inline constexpr uint32_t kSpectrumWords = 4; // по 4 полосы в слове
extern std::atomic<uint32_t> g_spectrum[kSpectrumWords];
// Растёт после каждой записи g_vu и g_spectrum: по его смене Core1 шлёт их хосту.
extern std::atomic<uint32_t> g_meter_seq;

// --- Нагрузка Core0, для телеметрии на экране плагина ---
//
// Пишет Core0, читает Core1. Счётчики, кроме g_voice_count_peak,
// монотонные: разницу и период считает читатель. g_render_busy_us -
// микросекунды render() без ожидания буфера.
extern std::atomic<uint32_t> g_render_busy_us;
extern std::atomic<uint32_t> g_voice_count_ticks;

// Сумма квадратов числа голосов по тикам, из неё квадратичное среднее:
// лежит между средним и максимумом и тяжелее весит всплески. Монотонная.
extern std::atomic<uint32_t> g_voice_count_sq_sum;

// Пик за период. Единственный сбрасываемый счётчик: сбрасывает читатель
// (Core1) через exchange(0). Если Core0 поднимет значение между чтением
// и обнулением, потеряется пик одного тика - для цифры на экране
// допустимо.
extern std::atomic<uint32_t> g_voice_count_peak;
// Пик за период с обнулением: зовёт читатель.
inline uint32_t take_voice_count_peak() {
    return g_voice_count_peak.exchange(0, std::memory_order_relaxed);
}

// Насколько движок режет голоса из-за перегрузки: 0 - не режет, 1..3 -
// режет, насколько просела полифония. Хост показывает столько же
// восклицательных знаков после числа голосов.
//
// Считает Core0 (видит бюджет и число сброшенных), читает Core1 при
// отправке телеметрии. Уровень держится пару секунд после последнего
// сброса, иначе индикатор мигал бы на каждой паузе.
inline constexpr uint32_t kVoiceCullLevelMax = 3;
extern std::atomic<uint32_t> g_voice_cull_level;

// Для строки застоя на Core1. Пишет только app_task: обороты цикла (пауза
// до 25 мс) и поколение, из которого собран движок. Стоят обороты - стоит
// Core0 (или задачу не пускает RenderTask); поколение собранного отстаёт
// от g_song_generation - движок не собран.
extern std::atomic<uint32_t> g_app_task_loops;
extern std::atomic<uint32_t> g_engine_generation;

} // namespace player::state
