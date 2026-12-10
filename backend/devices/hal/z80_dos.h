// SPDX-License-Identifier: MIT
#pragma once

// Порты шины Z80 под ПЗУ TR-DOS и навигатор образов по NMI: ответы только
// при DOS, удержание /WAIT, состояние DOS и 7FFD. Определяет порт.

#include <cstdint>

#include "devices/hal/z80_ports.h"

namespace devices::hal {

// Порты, которые отвечают только при включённом ПЗУ TR-DOS (Beta Disk):
// при DOS порт отвечает байтом ячейки устройства, вне DOS - как прежде;
// nullptr снимает. false - платформа так не умеет (режим DivMMC).
bool z80_port_dos_cell(uint8_t port, const uint8_t* cell);
// То же на ходу, с пути шины: nullptr - при DOS порт молчит, отвечает
// машина. Только после принятого z80_port_dos_cell.
void z80_port_dos_route(uint8_t port, const uint8_t* cell);
// Чтение такого порта при DOS: один обработчик на все порты.
void z80_port_dos_on_read_done(PortReadDoneFn fn);
// Чтение такого порта при DOS держит /WAIT: fn(порт) зовётся из
// обработчика шины, пока Z80 стоит; ответ - z80_port_hold_answer, из
// обработчика или позже. Хук один на все порты. false - платформа не умеет.
bool z80_port_dos_hold(uint8_t port, PortReadDoneFn fn);
// Где порт не держит чтение до ответа: /WAIT сразу после чтения, Z80 встаёт
// на следующем цикле шины. false - и так нельзя.
bool z80_wait_late_ready();
void z80_wait_late(bool on);
// ПЗУ TR-DOS включено сейчас: запись в порт Beta Disk вне DOS не его.
bool z80_dos_active();

// Страница обмена навигатора (у Z80 - 0x2000) или nullptr, если навигатора нет.
uint8_t* z80_nav_page();
// Банк N1 навигатора (у Z80 тоже 0x2000, через порт банка) или nullptr.
uint8_t* z80_nav_data();
// Машина стоит в навигаторе: от выборки 0x0066 до RETN выхода.
bool z80_nav_open();
// Последняя запись машины в 7FFD целиком.
uint8_t z80_port_7ffd();

} // namespace devices::hal
