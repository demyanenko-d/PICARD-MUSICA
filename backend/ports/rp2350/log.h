// SPDX-License-Identifier: MIT
#pragma once

// Задача логгера на Core0: расписание периодических строк.

#include "FreeRTOS.h"
#include "task.h"

namespace rp2350 {

// Тело задачи FreeRTOS. Не возвращается.
void log_task(void* arg);

// Хэндл задачи синтезатора - для её запаса стека в строке stack free:.
void log_task_set_app_handle(TaskHandle_t h);

// Журнал в UART (настройка LOG=1) или только в историю в памяти (LOG=0):
// тогда выдача не ждёт UART на 115200 и строки не теряются в кольце ядра.
void log_uart_enable(bool on);

// printf (только загрузка, до Core1) - ещё и в историю журнала.
void log_stdio_to_history();

} // namespace rp2350
