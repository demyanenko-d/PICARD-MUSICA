// SPDX-License-Identifier: MIT
#pragma once

// Разложить настройки по устройствам.
// Роли модификаторов, мышь, разрешение геймпада и мыши, ожидание USB-хоста,
// носители эмуляторов карты и частота карты; один раз при старте.

#include "player/config/config.h"

namespace machine::config {

void config_apply(const player::config::Settings& s);

} // namespace machine::config
