// SPDX-License-Identifier: MIT
#pragma once

// Настройки плеера. Ставит клиент до первого трека (на плате - из файла
// настроек); плеер читает их при сборке трека. Умолчания - как в файле
// настроек без этих ключей.

#include <cstdint>

namespace player {

// Разведение каналов MOD, проценты от аппаратной разводки Amiga.
inline constexpr uint8_t kModPanningMax = 100;

struct PlayerSettings {
    // Авторегулировка громкости треков из файла, пока клиент её не задал.
    uint8_t auto_volume = 0;
    // Разведение каналов MOD: 100 - как железо, 0 - всё по центру.
    uint8_t mod_panning = kModPanningMax;
    // Интерполяция сэмплов MOD: 1 - линейная, 0 - лесенка Paula.
    uint8_t mod_interpolation = 1;
    // Модули чипа (PT3, STC, SNDH...): раскладка каналов AY (0 - ACB, 1 -
    // ABC, 2 - моно) и звучание YM2149 вместо AY-3-8910.
    uint8_t ay_stereo = 0;
    bool chiptune_ym  = false;
    // Образ ПЗУ ударных YM2608 (8 КБ) для VGM; nullptr - ударные молчат.
    const uint8_t* rhythm_rom = nullptr;
};

namespace detail {
extern PlayerSettings g_settings;
}

inline const PlayerSettings& settings() {
    return detail::g_settings;
}
inline void set_settings(const PlayerSettings& s) {
    detail::g_settings = s;
}

} // namespace player
