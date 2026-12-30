// SPDX-License-Identifier: MIT
#pragma once

// Клавиатура машины по чужим чтениям порта 0xFE: на них отвечает ULA, плата
// смотрит на данные. Сама отвечает на одно чтение через кадр, пока зажаты Z,
// X и C, а ряд цифр машина не читает (MatrixWatch). Чтения, на которые отвечает она сама (нажата
// клавиша USB), пропускаются.

#include <cstdint>

#include "devices/hid/host_keys.h"

namespace rp2350::hostlink {

// На ядре шины после её подъёма. Прерывание приходит на каждый IN машины.
void fe_watch_start();
devices::hid::HostKeys::Rows fe_watch_rows(uint32_t now);
// Строка журнала: чтений порта и сколько из них опоздали.
void fe_watch_log();

} // namespace rp2350::hostlink
