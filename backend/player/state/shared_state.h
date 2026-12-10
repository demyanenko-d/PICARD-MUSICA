// SPDX-License-Identifier: MIT
#pragma once

// Общее состояние звука и загрузки между ядрами: Core1 - шина и загрузка
// без ОС, Core0 - звук под FreeRTOS. Обмен атомиками, без очередей и
// мьютексов. Сборный заголовок: новому коду включать нужную часть.

#include "player/state/playback.h"
#include "player/state/telemetry.h"
#include "player/state/track.h"
