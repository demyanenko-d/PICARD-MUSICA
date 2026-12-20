// SPDX-License-Identifier: MIT
#include "platform/os.h"

#include <iterator>

#include "FreeRTOS.h"
#include "queue.h"
#include "semphr.h"
#include "task.h"

#include "platform/hot_path.h"

// Реализация platform/os.h, единственная: собирают её оба порта (плата -
// GCC_ARM_CM33_NTZ_NONSECURE, ПК - симулятор Windows). Различие между ними
// одно, макрос SOUNDSINTH_OS_YIELD_FROM_ISR из FreeRTOSConfig.h.

namespace platform {

// Тиков на миллисекунды, с округлением вверх: срок не должен выйти раньше
// названного. Счёт 32-битный, потолок - 4294 секунды: паузы задач и сроки
// ожидания здесь измеряются десятками миллисекунд.
namespace {
constexpr uint32_t kTickUs = 1000000u / configTICK_RATE_HZ;

TickType_t ticks_for_ms(uint32_t ms) {
    const uint32_t us = ms * 1000u;
    return static_cast<TickType_t>((us + kTickUs - 1u) / kTickUs);
}
} // namespace

// Semaphore и Queue из os.h - сам хэндл FreeRTOS под другим именем: хэндл
// уже указатель на непрозрачную структуру, обёртка в куче не нужна.
namespace {
SemaphoreHandle_t handle(Semaphore* sem) {
    return reinterpret_cast<SemaphoreHandle_t>(sem);
}
QueueHandle_t handle(Queue* q) {
    return reinterpret_cast<QueueHandle_t>(q);
}
// Обратно - разными именами: SemaphoreHandle_t и QueueHandle_t - один тип.
Semaphore* as_semaphore(SemaphoreHandle_t h) {
    return reinterpret_cast<Semaphore*>(h);
}
Queue* as_queue(QueueHandle_t h) {
    return reinterpret_cast<Queue*>(h);
}
} // namespace

// Место служебной записи - у владельца: на плате кучи нет, а общий пул
// ломался бы на первом треке, когда потребителей станет больше его.
static_assert(sizeof(StaticSemaphore_t) <= kOsObjectBytes && sizeof(StaticQueue_t) <= kOsObjectBytes, "a FreeRTOS object fits OsObjectPlace");
static_assert(alignof(StaticSemaphore_t) <= alignof(OsObjectPlace) && alignof(StaticQueue_t) <= alignof(OsObjectPlace), "OsObjectPlace is aligned enough");

Semaphore* os_sem_create(OsObjectPlace& place, uint32_t initial_count, uint32_t max_count) {
    const SemaphoreHandle_t h = xSemaphoreCreateCountingStatic(max_count, initial_count, reinterpret_cast<StaticSemaphore_t*>(place.bytes));
    configASSERT(h != nullptr);
    return as_semaphore(h);
}

void os_sem_destroy(Semaphore* sem) {
    vSemaphoreDelete(handle(sem));
}

void os_sem_wait(Semaphore* sem) {
    xSemaphoreTake(handle(sem), portMAX_DELAY);
}

bool os_sem_wait_ms(Semaphore* sem, uint32_t ms) {
    return xSemaphoreTake(handle(sem), ticks_for_ms(ms)) == pdTRUE;
}

void os_sem_post(Semaphore* sem) {
    xSemaphoreGive(handle(sem));
}

void SOUNDSINTH_HOT_PATH(os_sem_post_from_isr)(Semaphore* sem) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    xSemaphoreGiveFromISR(handle(sem), &higher_priority_task_woken);
    SOUNDSINTH_OS_YIELD_FROM_ISR(higher_priority_task_woken);
}

bool os_sem_try_wait(Semaphore* sem) {
    return xSemaphoreTake(handle(sem), 0) == pdTRUE;
}

#if configSUPPORT_DYNAMIC_ALLOCATION == 1
// Только там, где куча есть: на плате её нет, и обращение сюда должно быть
// ошибкой компоновки, а не отказом выделения посреди работы.
void os_task_create(TaskFn fn, void* arg, const char* name, uint32_t stack_words, uint32_t priority) {
    const BaseType_t ok =
        xTaskCreate(fn, name, static_cast<configSTACK_DEPTH_TYPE>(stack_words), arg, static_cast<UBaseType_t>(tskIDLE_PRIORITY + priority), nullptr);
    configASSERT(ok == pdPASS);
}
#endif

// Место постоянных задач здесь: тип слова стека StackType_t задаёт порт
// FreeRTOS.
namespace {

constexpr uint32_t role_index(TaskRole r) {
    return static_cast<uint32_t>(r);
}
constexpr uint32_t kRoleCount = role_index(TaskRole::Count);
StackType_t s_stack_render[kOsTaskStackWords[role_index(TaskRole::Render)]];
StackType_t s_stack_seq[kOsTaskStackWords[role_index(TaskRole::Sequencer)]];
StackType_t s_stack_live[kOsTaskStackWords[role_index(TaskRole::Live)]];
StackType_t* const s_stacks[] = {s_stack_render, s_stack_seq, s_stack_live};
static_assert(std::size(s_stacks) == kRoleCount, "a stack per task role");
StaticTask_t s_tcbs[kRoleCount];
// Хэндлы держатся ради запаса стека: задача-логгер меряет чужие, а не свой.
TaskHandle_t s_role_handles[kRoleCount] = {};

} // namespace

void os_task_create_static(TaskRole role, TaskFn fn, void* arg, const char* name, uint32_t priority) {
    const uint32_t i = role_index(role);
    configASSERT(i < kRoleCount);
    const TaskHandle_t h = xTaskCreateStatic(fn, name, static_cast<configSTACK_DEPTH_TYPE>(kOsTaskStackWords[i]), arg,
                                             static_cast<UBaseType_t>(tskIDLE_PRIORITY + priority), s_stacks[i], &s_tcbs[i]);
    configASSERT(h != nullptr);
    s_role_handles[i] = h;
}

uint32_t os_task_stack_unused_bytes(TaskRole role) {
    const uint32_t i = role_index(role);
    if (i >= kRoleCount || s_role_handles[i] == nullptr) return 0;
    return static_cast<uint32_t>(uxTaskGetStackHighWaterMark(s_role_handles[i])) * sizeof(StackType_t);
}

void os_task_delay_ms(uint32_t ms) {
    vTaskDelay(ticks_for_ms(ms));
}

void os_task_delete_self() {
    vTaskDelete(nullptr);
}

Queue* os_queue_create(OsObjectPlace& place, void** items, uint32_t capacity) {
    const QueueHandle_t h = xQueueCreateStatic(capacity, sizeof(void*), reinterpret_cast<uint8_t*>(items), reinterpret_cast<StaticQueue_t*>(place.bytes));
    configASSERT(h != nullptr);
    return as_queue(h);
}

void os_queue_destroy(Queue* q) {
    vQueueDelete(handle(q));
}

void os_queue_send(Queue* q, void* item) {
    xQueueSend(handle(q), &item, portMAX_DELAY);
}

void* os_queue_receive(Queue* q) {
    void* item = nullptr;
    xQueueReceive(handle(q), &item, portMAX_DELAY);
    return item;
}

bool os_queue_try_receive(Queue* q, void** item_out) {
    return xQueueReceive(handle(q), item_out, 0) == pdTRUE;
}

bool SOUNDSINTH_HOT_PATH(os_queue_try_receive_from_isr)(Queue* q, void** item_out) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    const bool ok                         = xQueueReceiveFromISR(handle(q), item_out, &higher_priority_task_woken) == pdTRUE;
    SOUNDSINTH_OS_YIELD_FROM_ISR(higher_priority_task_woken);
    return ok;
}

bool SOUNDSINTH_HOT_PATH(os_queue_send_from_isr)(Queue* q, void* item) {
    BaseType_t higher_priority_task_woken = pdFALSE;
    const bool ok                         = xQueueSendFromISR(handle(q), &item, &higher_priority_task_woken) == pdTRUE;
    SOUNDSINTH_OS_YIELD_FROM_ISR(higher_priority_task_woken);
    return ok;
}

uint32_t SOUNDSINTH_HOT_PATH(os_queue_count_from_isr)(Queue* q) {
    return static_cast<uint32_t>(uxQueueMessagesWaitingFromISR(handle(q)));
}

} // namespace platform
