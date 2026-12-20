// SPDX-License-Identifier: MIT
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

// FreeRTOS для RP2350B (Cortex-M33, порт GCC_ARM_CM33_NTZ_NONSECURE: без
// TrustZone, RP2350 целиком в Secure state). Раскладка по ядрам: Core1 -
// шина и загрузка без FreeRTOS, Core0 - vTaskStartScheduler() и звук.
// Одноядерный FreeRTOS (configNUMBER_OF_CORES=1, не SMP):
// планировщик на ядре, где вызван vTaskStartScheduler(); у каждого ядра
// свой NVIC и SysTick, Core1 это не затрагивает.

#include <stdio.h>
#include <stdlib.h>

// --- Порт Cortex-M33 NTZ, обязательные поля ---
#define configENABLE_FPU       1 // у RP2350 есть FPU
#define configENABLE_MPU       0
#define configENABLE_TRUSTZONE 0 // NTZ = без TrustZone
// RP2350 работает в Secure state: без этого EXC_RETURN указывал бы в
// Non-Secure, и первое же исключение - SecureFault.
#define configRUN_FREERTOS_SECURE_ONLY 1

#define configNUMBER_OF_CORES 1 // одноядерный

// pico-sdk называет векторы isr_svcall/isr_pendsv/isr_systick, а не
// SVC_Handler/PendSV_Handler/SysTick_Handler, как ждёт порт: алиасы
// заданы ключами компоновщика (--defsym), проверка установки векторов
// отключена (своих имён она бы не нашла).
#define configCHECK_HANDLER_INSTALLATION 0

// --- Базовые настройки ---
#define configUSE_PREEMPTION                    1
#define configUSE_TIME_SLICING                  1
#define configUSE_PORT_OPTIMISED_TASK_SELECTION 0

// Системная частота (с kSysClockKhz сверяет static_assert). SysTick
// тактуется от ядра (portNVIC_SYSTICK_CLK_BIT), перезагрузка -
// configCPU_CLOCK_HZ / configTICK_RATE_HZ - 1 = 149999, тик 500 мкс.
#define configCPU_CLOCK_HZ            300000000UL
#define configTICK_RATE_HZ            2000
#define configTICK_TYPE_WIDTH_IN_BITS TICK_TYPE_WIDTH_32_BITS
#define configMAX_PRIORITIES          8
#define configMINIMAL_STACK_SIZE      192 // слов, idle-задача: без хуков, путь отказа около 440 Б
#define configMAX_TASK_NAME_LEN       16

// --- Размещение: только статическое, кучи у ядра нет ---
//
// Всё, что заводит ядро, размещено статически: стеки и записи задач,
// семафоры и очереди. Нехватка места - ошибка компоновки, а не паника на
// смене трека, и запаса под отказ выделения не нужно.
//
// Холостую задачу размещает само ядро (configKERNEL_PROVIDED_STATIC_MEMORY,
// FreeRTOS V11); задачи таймеров нет, configUSE_TIMERS 0.
//
// Цена решения: постоянные задачи нельзя пересоздавать - повторный запуск
// на то же место порвёт списки планировщика. Задачи звука между треками
// паркуются на семафоре.
//
// Запас каждого стека печатает строка "stack free:".
#define configSUPPORT_STATIC_ALLOCATION     1
#define configKERNEL_PROVIDED_STATIC_MEMORY 1
#define configSUPPORT_DYNAMIC_ALLOCATION    0

// --- Возможности ---
#define configUSE_MUTEXES                     1
#define configUSE_RECURSIVE_MUTEXES           0
#define configUSE_COUNTING_SEMAPHORES         1 // platform::os_sem_* (RenderTask)
#define configQUEUE_REGISTRY_SIZE             0
#define configUSE_TASK_NOTIFICATIONS          1
#define configTASK_NOTIFICATION_ARRAY_ENTRIES 1
#define configUSE_QUEUE_SETS                  0
#define configUSE_CO_ROUTINES                 0
#define configUSE_TIMERS                      0

// --- Idle-задача ---
#define configUSE_IDLE_HOOK     0
#define configUSE_TICK_HOOK     0
#define configIDLE_SHOULD_YIELD 1

// --- Защита стека ---
#define configCHECK_FOR_STACK_OVERFLOW 2
#define configUSE_MALLOC_FAILED_HOOK   0 // кучи нет

// --- Приоритеты прерываний ---
// У RP2350 значимы старшие 4 бита приоритета, configPRIO_BITS = 3 берёт
// старшие три: порог *FromISR 4 << 5 = 0x80. SysTick и PendSV порт пишет
// числом 255, на четырёх битах это 0xF0; configKERNEL_INTERRUPT_PRIORITY
// порт не читает. ISR, вызывающие *FromISR(), - с числом не меньше 0x80.
// IRQ DMA I2S - ровно 0x80: наивысший, совместимый с *FromISR.
#define configPRIO_BITS                              3
#define configLIBRARY_LOWEST_INTERRUPT_PRIORITY      7
#define configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY 4

#define configKERNEL_INTERRUPT_PRIORITY      (configLIBRARY_LOWEST_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))
#define configMAX_SYSCALL_INTERRUPT_PRIORITY (configLIBRARY_MAX_SYSCALL_INTERRUPT_PRIORITY << (8 - configPRIO_BITS))

// --- Статистика и трассировка: выключены ---
#define configGENERATE_RUN_TIME_STATS 0
#define configUSE_TRACE_FACILITY      0

// --- Отображение стандартных функций ---
// Строка с местом (номер строки и адрес), затем bkpt. Имя файла не
// передаётся: полные пути легли бы во флеш.
#ifndef __ASSEMBLER__
#ifdef __cplusplus
extern "C" {
#endif
void soundsinth_assert_failed(int line);
#ifdef __cplusplus
}
#endif
#endif
#define vAssertCalled(file, line)                                                                                                                              \
    do {                                                                                                                                                       \
        (void)(file);                                                                                                                                          \
        soundsinth_assert_failed(line);                                                                                                                        \
    } while (0)
#define configASSERT(x)                                                                                                                                        \
    do {                                                                                                                                                       \
        if ((x) == 0) vAssertCalled(__FILE__, __LINE__);                                                                                                       \
    } while (0)

#define INCLUDE_vTaskDelay                  1
#define INCLUDE_vTaskDelayUntil             0
#define INCLUDE_xTaskGetCurrentTaskHandle   1
#define INCLUDE_vTaskDelete                 1
#define INCLUDE_xTaskGetHandle              0
#define INCLUDE_xTaskGetIdleTaskHandle      1 // запас стека холостой задачи в строке stack free
#define INCLUDE_uxTaskGetStackHighWaterMark 1 // запас стеков задач в строках лога
#define INCLUDE_uxTaskPriorityGet           0
#define INCLUDE_vTaskPrioritySet            0
#define INCLUDE_vTaskSuspend                1 // и portMAX_DELAY без срока
#define INCLUDE_xTaskAbortDelay             0
#define INCLUDE_xTaskResumeFromISR          0

// platform::os_*_from_isr: разбуженная задача выше приоритетом получает ядро
// сразу по выходе из прерывания, а не на следующем тике.
#define SOUNDSINTH_OS_YIELD_FROM_ISR(woken) portYIELD_FROM_ISR(woken)

// Путь тика - в SRAM: 2000 раз в секунду он идёт поперёк рендера, и из флеша
// его строки вытесняют из кэша XIP код звука.
#ifndef __ASSEMBLER__
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void SysTick_Handler(void) __attribute__((section(".time_critical.rtos_tick")));
long xTaskIncrementTick(void) __attribute__((section(".time_critical.rtos_tick")));
uint32_t ulSetInterruptMask(void) __attribute__((section(".time_critical.rtos_tick")));
void vClearInterruptMask(uint32_t) __attribute__((section(".time_critical.rtos_tick")));
#ifdef __cplusplus
}
#endif
#endif

#endif // FREERTOS_CONFIG_H
