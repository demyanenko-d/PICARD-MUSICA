// SPDX-License-Identifier: MIT
#pragma once

// Режим конфигуратора на Core1: утилиты, меню на плате и выход с
// перезагрузкой платы.

#include <cstdint>

#include "machine/protocol/host_protocol.h"

namespace setup {

// Проход цикла Core1 в режиме конфигуратора; page - страница обмена с ПЗУ конфигуратора.
void config_mode_serve(machine::protocol::HostProtocol& host, uint8_t* page);

} // namespace setup
