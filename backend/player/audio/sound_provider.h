// SPDX-License-Identifier: MIT
#pragma once

// Звук рядом с треком: клиент добавляет в микшер свои источники (эффекты,
// живые чипы, ЦАП) и говорит, как они влияют на трек. Плеер знает только
// эту таблицу; нет поставщиков - играет один трек.

#include <cstdint>

namespace soundsinth::audio {
class MixBus;
}

namespace player::audio {

// Все поля обязательны.
struct SoundProvider {
    // Свои источники - в микшер, один раз на всю работу.
    void (*attach)(soundsinth::audio::MixBus& mix);
    // Источники по своим настройкам (true) или все выключить (false): поток
    // VGM играет своими чипами. Только при снятом рендере; под рендером -
    // только включение из выключенного.
    void (*sources_on)(bool on);
    // Частота вывода, когда он запущен: по ней идут часы источников.
    void (*set_out_rate)(uint64_t actual_millihz, uint32_t nominal_hz);
    // Сколько голосов слышно - в счётчик полифонии.
    uint32_t (*heard)();
    // Звучит: рендер нужен и без трека.
    bool (*active)();
    // Усиление трека, 4096 - 1.0 (громкость модуля GS).
    uint16_t (*track_gain)();
};

inline constexpr uint8_t kSoundProvidersMax = 1;

// Пауза холостого прохода цикла цепочки, мс. Источник со своим кольцом
// записей держит его не короче.
inline constexpr uint32_t kAudioPollIdleMs = 25;

// До старта audio_chain_task. false - таблица полна.
bool add_sound_provider(const SoundProvider& p);

} // namespace player::audio
