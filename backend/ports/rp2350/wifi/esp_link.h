// SPDX-License-Identifier: MIT
#pragma once

// Модуль Wi-Fi с прошивкой AT (ESP-AT или AT ESP8266) на UART1: GPIO38 -
// передача, GPIO39 - приём, функция UART AUX. При WIFI=1 подключается к
// сети из настроек и выполняет запросы GET к zxart.ee для виртуального
// диска.

#include <cstdint>

#include "machine/config/config.h"

namespace rp2350::wifi {

// Блок модуля: кольцо тела ответа и за ним состояние модуля. В активном
// приёме модуль не ждёт, и данные, которые Core1 ещё не забрал, копятся в
// кольце. Без блока модуль не поднимается.
//
// В конфигураторе к сети модуль не ходит: в кольце только терминал AT, и
// блок малый, из арены.
inline constexpr uint32_t kLinkStateBytes  = 1152u;
inline constexpr uint32_t kBodyRingBytes   = 64u * 1024u; // степень двойки
inline constexpr uint32_t kLinkBlockBytes  = kBodyRingBytes + kLinkStateBytes;
inline constexpr uint32_t kToolsRingBytes  = 1024u; // степень двойки
inline constexpr uint32_t kToolsBlockBytes = kToolsRingBytes + kLinkStateBytes;
static_assert(kToolsRingBytes <= kBodyRingBytes, "the tools ring is the smallest ring the module gets");
void esp_link_attach(uint8_t* block, uint32_t ring_bytes);

// Зовётся на Core0 до запуска планировщика: заводит приём и задачу.
void esp_link_start(const machine::config::Settings& s);

// В режиме конфигуратора вместо esp_link_start: та же задача ведёт
// терминал AT из раздела TOOLS, к сети не подключается.
void esp_link_start_tools();

// Нетронутый запас стека задачи модуля, байт; 0 - задача не запущена.
uint32_t esp_link_stack_free();

} // namespace rp2350::wifi
