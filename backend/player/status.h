// SPDX-License-Identifier: MIT
#pragma once

// Состояние плеера для клиентов: телеметрия и воспроизведение - вид только
// для чтения на те же атомики, которые пишет плеер (без копий и вызовов:
// цикл клиента читает их на каждом витке), и просьбы клиента к плееру.
//
// Пишут звук (Core0) и сеанс трека, читает клиент. Порядок памяти - у
// каждого поля в комментарии; где не сказано - relaxed.

#include <atomic>
#include <cstdint>

#include "util/service.h"

namespace player {

// Поканальная телеметрия: первые четыре канала.
inline constexpr uint8_t kTelemetryChannels = 4;
inline constexpr uint32_t kSpectrumWords    = 4; // по 4 полосы в слове
// Насколько движок режет голоса из-за перегрузки: 0..kVoiceCullLevelMax.
inline constexpr uint32_t kVoiceCullLevelMax = 3;
// Байт громкости: шаг 1..7 на весь звук платы и авторегулировка треков из
// файла. При старте - из настроек, дальше меняет клиент.
inline constexpr uint8_t kUserVolumeStepMask = 0x07;
inline constexpr uint8_t kUserVolumeAutoBit  = 0x08;

struct Telemetry {
    // Позиция в order-листе и строка паттерна: пишет Core0 раз в тик
    // (order_pos - release, по нему решает вытеснение сэмплов).
    std::atomic<uint16_t> order_pos{0};
    std::atomic<uint16_t> row_pos{0};
    // Нота и громкость первых каналов и тиков на строку - то, что
    // показывают экраны плееров. Гонка безобидна: опоздание на тик.
    std::atomic<uint8_t> channel_note[kTelemetryChannels]{};
    std::atomic<uint8_t> channel_volume[kTelemetryChannels]{};
    std::atomic<uint8_t> speed{0};
    // Измерители заказаны клиентом (set_meter_wanted): Core0 их считает.
    std::atomic<bool> meter_wanted{false};
    // VU: левый канал в младшем байте, правый в следующем. Спектр: 16
    // полос по байту, младшая полоса в младшем байте слова 0.
    std::atomic<uint32_t> vu{0};
    std::atomic<uint32_t> spectrum[kSpectrumWords]{};
    // Растёт после каждой записи vu и spectrum (release): по его смене
    // клиент их забирает.
    std::atomic<uint32_t> meter_seq{0};
    // Нагрузка Core0, монотонные счётчики: разницу и период считает
    // читатель. render_busy_us - микросекунды render() без ожидания буфера;
    // voice_count_sq_sum - сумма квадратов числа голосов по тикам.
    std::atomic<uint32_t> render_busy_us{0};
    std::atomic<uint32_t> live_busy_us{0}; // то же у задачи живых источников
    std::atomic<uint32_t> voice_count_ticks{0};
    std::atomic<uint32_t> voice_count_sq_sum{0};
    // Пик голосов за период: забирает клиент take_voice_count_peak().
    std::atomic<uint32_t> voice_count_peak{0};
    // Уровень сброса голосов, держится пару секунд после последнего.
    std::atomic<uint32_t> voice_cull_level{0};
    // Для строки застоя: обороты цикла звука и поколение, из которого
    // собран движок.
    std::atomic<uint32_t> app_task_loops{0};
    std::atomic<uint32_t> engine_generation{0};
};

struct PlaybackStatus {
    // Поколение трека, 0 - ничего не загружено (release после записи песни).
    std::atomic<uint32_t> song_generation{0};
    // Отыграно выходных отсчётов: пишет Core0.
    std::atomic<uint32_t> playback_frames{0};
    // Движок объявил конец песни (Core0).
    std::atomic<bool> song_ended{false};
    // Трек доиграл: выход погашен.
    std::atomic<bool> playback_finished{false};
    // Пауза по просьбе клиента (set_paused); сбрасывается сменой трека.
    std::atomic<bool> playback_paused{false};
    // Авторегулировка громкости сейчас включена; потоку трека нечего играть.
    std::atomic<bool> auto_volume_on{false};
    std::atomic<bool> stream_starved{false};
    // Байт громкости (set_user_volume); исполняет цепочка звука.
    std::atomic<uint8_t> user_volume{kUserVolumeStepMask};
    // Перемотка вперёд: сколько отсчётов ещё проехать (seek_forward).
    std::atomic<uint32_t> seek_frames{0};
    // Выход приглушён по просьбе клиента (mute; меню поверх музыки).
    std::atomic<bool> muted{false};
    // Рукопожатие загрузки с движком: движок жив; идёт загрузка.
    std::atomic<bool> engine_alive{false};
    std::atomic<bool> load_in_progress{false};
    // Клиент догружает данные трека фоном: заминки вывода в этом окне -
    // конкуренция за PSRAM, а не битые сэмплы (диагностика).
    std::atomic<bool> background_loading{false};
};

namespace detail {
extern Telemetry g_telemetry;
extern PlaybackStatus g_playback_status;
} // namespace detail

inline const Telemetry& telemetry() {
    return detail::g_telemetry;
}
inline const PlaybackStatus& playback() {
    return detail::g_playback_status;
}

// --- Просьбы клиента ---
// Встроенные - прямая запись, зовутся из цикла клиента.

inline void set_paused(bool on) {
    detail::g_playback_status.playback_paused.store(on, std::memory_order_relaxed);
}
// Копится: две просьбы - вдвое дальше.
inline void seek_forward(uint32_t frames) {
    detail::g_playback_status.seek_frames.fetch_add(frames, std::memory_order_relaxed);
}
// Байт громкости: шаг (kUserVolumeStepMask) и авторегулировка.
inline void set_user_volume(uint8_t v) {
    detail::g_playback_status.user_volume.store(v, std::memory_order_relaxed);
}
inline void set_meter_wanted(bool on) {
    detail::g_telemetry.meter_wanted.store(on, std::memory_order_relaxed);
}
// Пик голосов за период с обнулением.
inline uint32_t take_voice_count_peak() {
    return detail::g_telemetry.voice_count_peak.exchange(0, std::memory_order_relaxed);
}
// Приглушить выход: позиция идёт дальше, в отличие от паузы.
inline void mute(bool on) {
    detail::g_playback_status.muted.store(on, std::memory_order_relaxed);
}
inline void set_background_loading(bool on) {
    detail::g_playback_status.background_loading.store(on, std::memory_order_relaxed);
}
// Песня в памяти заново с позиции order, без паузы и без конца трека.
void restart_endless(uint16_t order);
// Поднятый, но не собранный трек не собирать, движок снести.
void forget_built_track();
// Обслуживание, пока банк инструментов читается долго (сэмпл - до 17 мс).
void set_bank_service(util::ServiceFn fn);

} // namespace player
