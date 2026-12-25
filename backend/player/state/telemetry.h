// SPDX-License-Identifier: MIT
#pragma once

// Телеметрия Core0 для клиента: позиция, каналы, измерители,
// нагрузка рендера и полифония.

#include <atomic>
#include <cstdint>

#include "player/status.h"

namespace player::state {

// Поля - в player::Telemetry (player/status.h); здесь имена для кода плеера.
using player::kSpectrumWords;
using player::kTelemetryChannels;
using player::kVoiceCullLevelMax;

// --- Позиция и каналы: пишет Core0 раз в тик (наблюдатель тика движка),
// читает Core1.

// Текущая позиция в order-листе: по ней вытеснение решает, когда сэмпл
// понадобится.
inline constexpr auto& g_order_pos = detail::g_telemetry.order_pos;

// Текущая строка паттерна, для команд #61/#62 эмуляции General Sound.
// Гонка безобидна: опоздание на тик софт не различит.
inline constexpr auto& g_row_pos = detail::g_telemetry.row_pos;

// Поканальная телеметрия: нота и громкость первых четырёх каналов плюс
// тиков на строку - то, что показывают экраны плееров. Источник один на
// всех потребителей. Гонка безобидна по той же причине, что и у строки.
inline constexpr auto& g_channel_note   = detail::g_telemetry.channel_note;
inline constexpr auto& g_channel_volume = detail::g_telemetry.channel_volume;
inline constexpr auto& g_speed          = detail::g_telemetry.speed;

// Измерители выхода для телеметрии. Просит клиент (set_meter_wanted):
// заказал VU или спектр. Считает и пишет Core0. Шкала уровня - байт;
// g_vu - левый канал в младшем байте, правый в следующем;
// g_spectrum - 16 полос по байту, младшая полоса в младшем байте слова 0.
inline constexpr auto& g_meter_wanted = detail::g_telemetry.meter_wanted;
inline constexpr auto& g_vu           = detail::g_telemetry.vu;
inline constexpr auto& g_spectrum     = detail::g_telemetry.spectrum;
// Растёт после каждой записи g_vu и g_spectrum: по его смене клиент их забирает.
inline constexpr auto& g_meter_seq = detail::g_telemetry.meter_seq;

// --- Нагрузка Core0, для телеметрии на экране плагина ---
//
// Пишет Core0, читает Core1. Счётчики, кроме g_voice_count_peak,
// монотонные: разницу и период считает читатель. g_render_busy_us -
// микросекунды render() без ожидания буфера.
inline constexpr auto& g_render_busy_us    = detail::g_telemetry.render_busy_us;
inline constexpr auto& g_live_busy_us      = detail::g_telemetry.live_busy_us; // задача живых источников
inline constexpr auto& g_voice_count_ticks = detail::g_telemetry.voice_count_ticks;

// Сумма квадратов числа голосов по тикам, из неё квадратичное среднее:
// лежит между средним и максимумом и тяжелее весит всплески. Монотонная.
inline constexpr auto& g_voice_count_sq_sum = detail::g_telemetry.voice_count_sq_sum;

// Пик за период. Единственный сбрасываемый счётчик: сбрасывает читатель
// (Core1) через exchange(0). Если Core0 поднимет значение между чтением
// и обнулением, потеряется пик одного тика - для цифры на экране
// допустимо.
inline constexpr auto& g_voice_count_peak = detail::g_telemetry.voice_count_peak;

// Насколько движок режет голоса из-за перегрузки: 0 - не режет, 1..3 -
// режет, насколько просела полифония. Хост показывает столько же
// восклицательных знаков после числа голосов.
//
// Считает Core0 (видит бюджет и число сброшенных), читает Core1 при
// отправке телеметрии. Уровень держится пару секунд после последнего
// сброса, иначе индикатор мигал бы на каждой паузе.
inline constexpr auto& g_voice_cull_level = detail::g_telemetry.voice_cull_level;

// Для строки застоя на Core1. Пишет только app_task: обороты цикла (пауза
// до 25 мс) и поколение, из которого собран движок. Стоят обороты - стоит
// Core0 (или задачу не пускает RenderTask); поколение собранного отстаёт
// от g_song_generation - движок не собран.
inline constexpr auto& g_app_task_loops    = detail::g_telemetry.app_task_loops;
inline constexpr auto& g_engine_generation = detail::g_telemetry.engine_generation;

} // namespace player::state
