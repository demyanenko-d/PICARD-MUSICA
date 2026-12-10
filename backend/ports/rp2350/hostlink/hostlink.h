// SPDX-License-Identifier: MIT
#pragma once

// Связь платы с хостом ZX Spectrum по шине Z80: ответ хосту, приём файла, телеметрия.
// PSRAM не трогает; записи в порты AY, SAA и ЦАП bus_wr_isr отводит в
// кольца живого звука. divmmc - подстановка ПЗУ и ОЗУ DivMMC.
//
// Вся связь на Core1: ISR, протокол, фасад; HostProtocol не потокобезопасен.
// log_task на Core0 опрашивает очереди шины и сброс машины (bus_queues_poll).
// Фасад в пути байта не участвует; горячие функции - в SRAM.

#include <cstdint>

#include "machine/protocol/host_protocol.h"

namespace rp2350::hostlink {

// Кому отдавать пришедшее с хоста - колбэки протокола.
using Callbacks = machine::protocol::HostProtocol::Callbacks;

// Поднять шину. Вызывается один раз с ядра, которое будет её обслуживать:
// irq_set_exclusive_handler регистрирует обработчик на вызывающем ядре,
// вызов с другого ядра ломает связь целиком.
void init(machine::protocol::HostProtocol& protocol, const Callbacks& callbacks);

// Обслужить связь: разобрать команду хоста и выставить следующую (на
// каждом вызове), напечатать здоровье связи и события протокола (не чаще
// раза в 20 мс). Можно звать в каждом обороте цикла.
void service();

// То же, что service(), плюс wfi: для циклов ожидания данных, ядро будит ISR.
void service_and_wait();

// Общая длительность и счётчики содержимого - хост показывает их сразу
// после разбора метаданных, до первого звука. Через фасад, а не протокол:
// зовёт и эмуляция GS, у которой протокола нет.
void set_file_info(uint8_t minutes, uint8_t seconds, uint16_t num_samples, uint16_t num_patterns, uint16_t num_instruments);

} // namespace rp2350::hostlink
