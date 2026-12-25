// SPDX-License-Identifier: MIT
#pragma once

// Семафоры, очереди и задачи FreeRTOS для кода без FreeRTOS.h (player):
// Semaphore и Queue непрозрачны, чтобы FreeRTOS.h, а на ПК и windows.h, не
// попадал в общие заголовки. Порт обращается к ядру FreeRTOS напрямую.

#include <cstdint>

namespace platform {

// Место служебной записи семафора или очереди у владельца (StaticSemaphore_t
// и StaticQueue_t - один тип FreeRTOS). Размер сверяется в os_freertos.cpp;
// кучи и общего пула нет, заводят столько, сколько владельцев.
inline constexpr uint32_t kOsObjectBytes = 72;
struct OsObjectPlace {
    alignas(void*) uint8_t bytes[kOsObjectBytes];
};

struct Semaphore;

Semaphore* os_sem_create(OsObjectPlace& place, uint32_t initial_count, uint32_t max_count);
void os_sem_destroy(Semaphore* sem);
void os_sem_wait(Semaphore* sem);
// Ждать не дольше ms; false - срок вышел.
bool os_sem_wait_ms(Semaphore* sem, uint32_t ms);
void os_sem_post(Semaphore* sem);
// Из прерывания: без ожидания, с переключением на разбуженную задачу.
void os_sem_post_from_isr(Semaphore* sem);

// Неблокирующая проверка: true и захват, если счётчик > 0; иначе false без
// ожидания. Для опроса "не пора ли остановиться" из фоновой задачи.
bool os_sem_try_wait(Semaphore* sem);

using TaskFn = void (*)(void* arg);

// priority - относительно уровня IDLE (0 == IDLE); чем больше, тем выше
// приоритет. Абсолютная шкала FreeRTOS скрыта за этим сдвигом.
//
// Куча: стек и служебная запись задачи берутся из кучи ОС и возвращаются
// только после самоудаления. Для задач, живущих до перезагрузки, есть
// os_task_create_static - на плате кучи нет вовсе.
void os_task_create(TaskFn fn, void* arg, const char* name, uint32_t stack_words, uint32_t priority);

// Постоянная задача: стек и служебная запись статические, по роли - их
// размер нужен компоновщику. Снимается только перезагрузкой: повторный
// запуск на то же место рвёт списки планировщика; между работой ждёт на
// семафоре.
enum class TaskRole : uint8_t { Render = 0, Live = 1, Count = 2 };

// Стек по ролям, в словах; задача роли получает его целиком. Значения по
// замеру платы, остаток печатается на сносе трека и в строке "stack free:".
// Render: тронуто 1064 Б на треке (глубже всего VoiceMixer::mix, 656 Б) и
// 3904 Б на VGM с YM2608 - что там съедает стек, не найдено; тик движка
// (строка, эффекты, арбитр) - около 1.2 КБ, живой MIDI - ещё 0.3 КБ. Live: AY с FM-частью TurboSound FM, SAA,
// ЦАП на каждый буфер; тронуто 3644 Б, когда звучат шесть каналов FM (без
// FM - 830 Б).
inline constexpr uint32_t kOsTaskStackWords[static_cast<uint32_t>(TaskRole::Count)] = {1152, 1152};

void os_task_create_static(TaskRole role, TaskFn fn, void* arg, const char* name, uint32_t priority);

// Сколько байт стека постоянной задачи ни разу не тронуто. Ноль - задача
// ещё не заведена. Меряется со стороны, а не изнутри задачи: смотрит на неё
// логгер. Сканирует стек - не для горячего пути.
uint32_t os_task_stack_unused_bytes(TaskRole role);
void os_task_delay_ms(uint32_t ms);
// Вызывается изнутри TaskFn для самоудаления; управление в fn после этого
// вызова больше не возвращается (задача снята с диспетчеризации).
void os_task_delete_self();

// Очередь указателей фиксированной ёмкости; items - capacity мест у
// владельца.
struct Queue;

Queue* os_queue_create(OsObjectPlace& place, void** items, uint32_t capacity);
void os_queue_destroy(Queue* q);

// Контекст задачи: блокируют вызывающего, если очередь полна или пуста.
void os_queue_send(Queue* q, void* item);
void* os_queue_receive(Queue* q);
// Контекст задачи без ожидания: false - очередь пуста.
bool os_queue_try_receive(Queue* q, void** item_out);

// Из прерывания: на плате - обработчик DMA I2S, на ПК - задача FreeRTOS в
// критической секции; поток Windows вне FreeRTOS звать не может. Не
// блокируют; false - не удалось сразу.
bool os_queue_try_receive_from_isr(Queue* q, void** item_out);
bool os_queue_send_from_isr(Queue* q, void* item);
// Сколько элементов в очереди.
uint32_t os_queue_count_from_isr(Queue* q);

} // namespace platform
