// SPDX-License-Identifier: MIT
#pragma once

// S98: запись регистров звуковых чипов PC-88, PC-98 и родни (YM2608,
// YM2203, YM2151, OPL, PSG). Переводится в журнал VGM с петлёй, разбор -
// один проход.

#include <cstdint>

#include "util/service.h"

#include "core/chiptune/chiptune_log.h"

namespace soundsinth::chiptune {

bool s98_sniff(const uint8_t* data, uint32_t size);

struct S98Info {
    const char* error = nullptr; // причина отказа
    uint32_t frames   = 0;       // тактов записи
    uint32_t rate     = 0;       // тактов в секунду
    bool opm          = false;   // есть YM2151: нужна его обвязка в окне сменного кода
};
// Файл целиком в журнал w (cap не меньше kLogHeader * 2): место под заголовок, команды, тег GD3, заголовок.
// Переполнение журнала видно по w.at > w.cap (заголовок тогда не пишется).
S98Info s98_log(const uint8_t* file, uint32_t size, detail::Writer& w, util::ServiceFn service, void* user);

} // namespace soundsinth::chiptune
