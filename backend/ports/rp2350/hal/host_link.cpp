// SPDX-License-Identifier: MIT
// Связь сеанса с хостом и платой.
//
// Переходник: сам сеанс про PIO, DMA и мост GS не знает, а они про сеанс -
// только через колбэки протокола.

#include "machine/hal/host_link.h"

#include "hardware/irq.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico.h"

#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "hostlink/bus.h"
#include "hostlink/divmmc.h"
#include "hostlink/hostlink.h"
#include "hw_config.h"

namespace {

// Сон ожидания данных от хоста (host_service_and_wait), мкс.
constexpr uint32_t kServeSleepMaxUs = 100;

// Будильник холостого витка. Прерывание разрешается в NVIC того ядра,
// которое крутит цикл сеанса, поэтому init зовётся оттуда же.
int s_sleep_alarm = -1;

void __not_in_flash_func(sleep_alarm_isr)() {
    timer_hw->intr = 1u << static_cast<uint>(s_sleep_alarm);
    __sev();
}

} // namespace

// Захват будильника идёт через hw_claim_lock, а тот - через спинлок с
// гашением прерываний. Поэтому не лениво из idle_wait: та лежит на горячем
// пути и зовётся, когда машина уже вышла из сброса, а окно с погашенными
// прерываниями на живой шине - это пропущенный ответ на IN.
void machine::hal::idle_wait_init() {
    if (s_sleep_alarm >= 0) return;
    s_sleep_alarm    = hardware_alarm_claim_unused(true);
    const auto alarm = static_cast<uint>(s_sleep_alarm);
    const uint irq   = hardware_alarm_get_irq_num(alarm);
    irq_set_exclusive_handler(irq, sleep_alarm_isr);
    irq_set_priority(irq, rp2350::hostlink::kIrqPrioRelaxed);
    hw_set_bits(&timer_hw->inte, 1u << alarm);
    irq_set_enabled(irq, true);
}

SOUNDSINTH_HOT_PATH_ATTR("host_service")
void machine::hal::host_service() {
    rp2350::hostlink::service();
}

SOUNDSINTH_HOT_PATH_ATTR("host_service_and_wait")
void machine::hal::host_service_and_wait() {
    rp2350::hostlink::service();
    // Сон не дольше 100 мкс: чтение статуса хостом прерывания не даёт, и без
    // предела ядро после разобранной команды спит до чужого прерывания, а
    // хост, не видя запроса, уходит в HALT на кадр.
    idle_wait(kServeSleepMaxUs);
}

void machine::hal::host_set_file_info(uint8_t minutes, uint8_t seconds, uint16_t samples, uint16_t patterns, uint16_t instruments) {
    rp2350::hostlink::set_file_info(minutes, seconds, samples, patterns, instruments);
}

void machine::hal::host_hold_for_reboot() {
    rp2350::hostlink::assert_host_reset();
}

void machine::hal::host_release_reset() {
    rp2350::hostlink::release_host_reset();
}

SOUNDSINTH_HOT_PATH_ATTR("host_last_seen_us")
uint32_t machine::hal::host_last_seen_us() {
    return rp2350::hostlink::host_status_read_us();
}

uint32_t machine::hal::bus_lost_port_writes() {
    return rp2350::hostlink::bus_stats().wr_fifo_overruns;
}

// Ждёт прерывания или будильника. wfe, а не wfi: будильник между взводом и
// ожиданием wfi пропускает и спит до чужого прерывания (на тихой шине -
// секунды); событие защёлкивается.
void __not_in_flash_func(machine::hal::idle_wait)(uint32_t max_us) {
    // Старое событие снимается до взвода, иначе ожидание вернётся сразу.
    __sev();
    __wfe();
    timer_hw->alarm[s_sleep_alarm] = timer_hw->timerawl + max_us;
    __wfe();
}
