// SPDX-License-Identifier: MIT
#pragma once

// Банк инструментов с карты: больше 14 МБ флеша (Timbres of Heaven - 113 МБ).
// Таблицы читаются при старте в PSRAM, PCM прогонами с карты.
// Только основной поток Core1, поэтому без блокировок; открытие - до сеанса.
// Открытый midi.ssb снаружи (клиентом) не трогать: цепочки кластеров FatFs станут
// неверными.

#include "util/service.h"

#include "core/midi/bank_reader.h"

namespace player::bank {

// Взять банк с карты. false - банка нет или он не открылся; звать после
// storage_init() и до сеанса. Причина пишется в лог, кода ошибки нет: при
// любом отказе играет банк из флеша.
//
// Между кусками чтения таблиц (сотни миллисекунд на полный банк) зовёт
// usb_host_task: без него перечисление не двигается, и клавиатура ждёт
// банк.
bool bank_sd_open(soundsinth::midi::bank::Bank& out);

// Обслуживание остальных между кусками чтения; nullptr - нечего обслуживать.
void bank_sd_set_service(util::ServiceFn service, void* user);

} // namespace player::bank
