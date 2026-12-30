// SPDX-License-Identifier: MIT
// Журнал платы: консоль (UART0 на GPIO32/33) и задача логгера на Core0.
//
// Механизм колец общий, здесь только то, чем он пишет,
// и расписание строк, которые печатают модули.
//
// Своей диагностики здесь нет - только когда и что позвать. Сами строки
// собирают те, кто владеет числами: шина, карта, эмуляция GS, протокол.

#include "log.h"

#include <cinttypes>
#include <cstdio>
#include <iterator> // std::size

#include "hardware/uart.h"
#include "pico.h"
#include "pico/stdio/driver.h"
#include "pico/time.h"
#include "FreeRTOS.h"
#include "task.h"

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/log_rings.h"
#include "platform/mono_time.h"
#include "platform/os.h"
#include "util/log_history.h"

#include "devices/sd/spi_emu.h"
#include "devices/storage/storage.h"

#include "player/hal/audio_out.h"
#include "player/live/live_session.h"
#include "player/player.h"
#include "player/state/telemetry.h"

#include "machine/config/config_service.h"
#include "machine/core1_diag.h"
#include "machine/gs/gs_bridge.h"
#include "machine/live/ay_live.h"
#include "machine/live/dac_live.h"
#include "machine/live/live_tap.h"
#include "machine/live/saa_live.h"

#include "hostlink/bus.h"
#include "hostlink/fe_watch.h"
#include "hostlink/divmmc.h"
#include "rtos/ticks.h"
#include "stack_paint.h"
#include "usb/usb_host.h"
#include "wifi/esp_link.h"

// --- Консоль ---

namespace {
bool s_uart_off; // ноль с загрузки: .bss, не .data

// printf загрузки - и в историю: строки boot: печатаются до логгера.
void history_out_chars(const char* buf, int len) {
    for (int i = 0; i < len; ++i) {
        util::log_history_put(static_cast<uint8_t>(buf[i]));
    }
}
stdio_driver_t s_history_stdio; // .bss: поле ставится при подключении
} // namespace

void rp2350::log_stdio_to_history() {
    s_history_stdio.out_chars = history_out_chars;
    stdio_set_driver_enabled(&s_history_stdio, true);
}

void rp2350::log_uart_enable(bool on) {
    s_uart_off = !on;
}

bool platform::log_put(uint8_t b) {
    if (s_uart_off) return true; // только в историю: принято сразу
    if (!uart_is_writable(uart0)) return false;
    uart_get_hw(uart0)->dr = b;
    return true;
}

void platform::log_put_blocking(const char* msg) {
    uart_puts(uart0, msg);
    // Прямая печать (загрузка, отказ) - и в историю.
    for (const char* p = msg; *p != 0; ++p) {
        util::log_history_put(static_cast<uint8_t>(*p));
    }
}

void platform::log_wait_ready() {
    while (!uart_is_writable(uart0)) {
        tight_loop_contents();
    }
}

bool platform::log_in_isr() {
    return __get_current_exception() != 0;
}

uint32_t platform::log_core_id() {
    return get_core_num();
}

// Только на Core0: FreeRTOS одноядерный и стоит там, а на Core1
// планировщика нет - там пишет один поток.
void platform::log_writer_lock() {
    if (get_core_num() == 0) vTaskSuspendAll();
}

void platform::log_writer_unlock() {
    if (get_core_num() == 0) xTaskResumeAll();
}

// --- Расписание ---

namespace {

using rp2350::stack_unpainted_bytes;

// Хэндл app_task - для запаса её стека в строке stack free:.
TaskHandle_t s_app_task = nullptr;

// Стоит ли Core1: обороты его цикла и обслуживания без ожидания не меняются
// дольше секунды - строка с фазой, где он ждёт, и строка при
// возобновлении. Обслуживание без ожидания спит до обращения хоста,
// поэтому "стоит, загрузка" - это и хост, ушедший посреди окна.
void log_core1_liveness() {
    static uint32_t s_seen    = 0;
    static uint32_t s_seen_us = 0;
    static bool s_stalled     = false;
    const uint32_t loops      = machine::g_core1_loops.load(std::memory_order_relaxed);
    const uint32_t now        = platform::mono_us();
    if (loops != s_seen) {
        if (s_stalled) {
            debug_logf("core1: alive again after %" PRIu32 " ms\n", (now - s_seen_us) / 1000u);
        }
        s_seen    = loops;
        s_seen_us = now;
        s_stalled = false;
        return;
    }
    constexpr uint32_t kCore1StallUs = 1000000;
    if (s_stalled || loops == 0 || now - s_seen_us < kCore1StallUs) return;
    const machine::Core1Phase phase = machine::g_core1_phase.load(std::memory_order_relaxed);
    const machine::Core1Step step   = machine::g_core1_step.load(std::memory_order_relaxed);
    debug_logf("core1: stalled %" PRIu32 " ms, phase %s, step %s\n", (now - s_seen_us) / 1000u, machine::core1_phase_name(phase),
               machine::core1_step_name(step));
    s_stalled = true;
}

// Запас стеков задач и обоих стеков прерываний (байт, ни разу не тронутых).
// Строка - при изменении и не реже раза в kStackPulseCalls вызовов.
void log_stack_marks() {
    constexpr uint32_t kStackPulseCalls = 4;
    struct Marks {
        uint32_t app, log, render, live, wifi, idle, msp, core1;
        bool operator==(const Marks& o) const {
            return app == o.app && log == o.log && render == o.render && live == o.live && wifi == o.wifi && idle == o.idle && msp == o.msp && core1 == o.core1;
        }
    };
    static Marks s_last     = {};
    static uint32_t s_quiet = 0;
    const Marks m           = {static_cast<uint32_t>(uxTaskGetStackHighWaterMark(s_app_task)) * sizeof(StackType_t),
                               static_cast<uint32_t>(uxTaskGetStackHighWaterMark(nullptr)) * sizeof(StackType_t),
                               platform::os_task_stack_unused_bytes(platform::TaskRole::Render),
                               platform::os_task_stack_unused_bytes(platform::TaskRole::Live),
                               rp2350::wifi::esp_link_stack_free(),
                               static_cast<uint32_t>(uxTaskGetStackHighWaterMark(xTaskGetIdleTaskHandle())) * sizeof(StackType_t),
                               stack_unpainted_bytes(&__StackBottom, &__StackTop),
                               stack_unpainted_bytes(&__StackOneBottom, &__StackOneTop)};
    if (m == s_last && ++s_quiet < kStackPulseCalls) return;
    s_quiet = 0;
    s_last  = m;
    char h[192];
    snprintf(h, sizeof(h),
             "stack free: app %" PRIu32 " log %" PRIu32 " render %" PRIu32 " live %" PRIu32 " wifi %" PRIu32 " idle %" PRIu32 " msp %" PRIu32 " core1 %" PRIu32
             "\n",
             m.app, m.log, m.render, m.live, m.wifi, m.idle, m.msp, m.core1);
    debug_log(h);
}

// Обороты цикла Core1 в секунду. Холостой виток просыпается на каждом
// прерывании шины: против числа событий видно, сколько проходов впустую.
void log_core1_loop_rate(uint32_t now_ms) {
    static uint32_t s_loops = 0;
    static uint32_t s_at_ms = 0;
    const uint32_t loops    = machine::g_core1_loops.load(std::memory_order_relaxed);
    const uint32_t span     = now_ms - s_at_ms;
    if (s_at_ms != 0 && span != 0) {
        debug_logf("core1: loops per second %" PRIu32 "\n", static_cast<uint32_t>((static_cast<uint64_t>(loops - s_loops) * 1000u) / span));
    }
    s_loops = loops;
    s_at_ms = now_ms;
}

// Периодические строки log_task - по времени: проход длится от тика до 10
// мс по потоку лога. gs: и sd: с divmmc: разнесены со stack free:, чтобы не идти
// пачкой.
constexpr uint32_t kStackPeriodMs   = 1000u * SOUNDSINTH_LOG_RARITY;
constexpr uint32_t kSlowPeriodMs    = 4u * kStackPeriodMs;
constexpr uint32_t kGsFirstMs       = 1000;
constexpr uint32_t kSdFirstMs       = 3000;
constexpr uint32_t kLiveFirstMs     = 2000; // строка живого режима: первая и дальше
constexpr uint32_t kLivePeriodMs    = 5000;
constexpr uint32_t kDrainChunkBytes = 64; // байт колец за проход, не больше места в TX FIFO

// Полный блок истории - сжать до выдачи: здесь, а не в выдаче байта, которую
// зовут и обработчики отказа.
void log_history_pack() {
    const uint32_t t0     = platform::mono_us();
    const uint32_t packed = util::log_history_service();
    if (packed == 0) return;
    static uint32_t s_pack_max = 0;
    const uint32_t us          = platform::mono_us() - t0;
    s_pack_max                 = us > s_pack_max ? us : s_pack_max;
    debug_logf("log: history block %" PRIu32 " packed %" PRIu32 " of %" PRIu32 " B in %" PRIu32 " us (max %" PRIu32 ")\n", util::log_history_info().seq - 1u,
               packed, util::kLogRawBytes, us, s_pack_max);
}

// Вывод звука: недоборы буфера слышны щелчком в любом режиме, не только при
// треке. Строка - с первого недобора.
void log_audio_underruns() {
    static uint32_t s_under = 0, s_late = 0;
    const uint32_t under = player::hal::audio_out_underruns(), late = player::hal::audio_out_late();
    if (under == s_under && late == s_late) return;
    const player::hal::ReadyStats r = player::hal::audio_out_ready_stats();
    debug_logf("audio: underruns %" PRIu32 " (bg %" PRIu32 ") late %" PRIu32 " | ready q0 %" PRIu32 " q1 %" PRIu32 "\n", under,
               player::hal::audio_out_underruns_bg(), late, r.ready[0], r.ready[1]);
    s_under = under;
    s_late  = late;
}

// Доли ядра с прошлой строки: рендер трека и живые чипы. Время живых входит
// и в рендер, когда их задача его вытеснила. Обе меньше 1% - строки нет.
void log_render_load(uint32_t now) {
    static uint32_t s_render = 0, s_live = 0, s_at = 0;
    const uint32_t render = player::state::g_render_busy_us.load(std::memory_order_relaxed);
    const uint32_t live   = player::state::g_live_busy_us.load(std::memory_order_relaxed);
    const uint32_t ms     = now - s_at;
    if (ms == 0) return;
    const uint32_t rpm = (render - s_render) / ms, lpm = (live - s_live) / ms; // мкс на мс - промилле
    s_render = render;
    s_live   = live;
    s_at     = now;
    if (rpm < 10u && lpm < 10u) return;
    debug_logf("core0: render %" PRIu32 ".%" PRIu32 "%%, live chips %" PRIu32 ".%" PRIu32 "%% over %" PRIu32 " ms\n", rpm / 10u, rpm % 10u, lpm / 10u,
               lpm % 10u, ms);
}

// Карта и её владелец, подстановка DivMMC, здоровье носителя.
void log_storage() {
    devices::sd::sd_spi_log_stats();
    rp2350::hostlink::divmmc_log_stats();
    devices::storage::storage_log_health();
    rp2350::usb::host_log_health();
    rp2350::hostlink::fe_watch_log();
    // Нет банка: строка повторяется в каждом разборе - строку загрузки
    // застаёт не всякий. Банк с карты играет .mid файлом; флеш-банк нужен
    // живому MIDI и .mid у плеера GS.
    if (const player::BankPresence b = player::bank_presence(); b.checked && !b.flash) {
        if (!b.card) {
            debug_log("WARNING: no bank - .mid does not play, flash bank.uf2\n");
        } else {
            debug_log("WARNING: no bank in flash - live MIDI and .mid via GS unavailable, flash bank.uf2\n");
        }
    }
}

// Живой режим - своим сроком и отдельно от плотного блока карты: там строки
// не влезают в кольцо лога.
void log_live(uint32_t now, uint32_t& live_at) {
    if (!platform::due(now, live_at)) return;
    if (player::live::session_active()) {
        live_at = now + kLivePeriodMs;
        player::live::session_log_stats();
    } else if (machine::live::tap_seen() != 0) {
        // Записи в порты AY идут, а живой режим не включился.
        live_at = now + kLivePeriodMs;
        player::live::ay_tap_log_stats();
    }
}

} // namespace

// Потребитель колец лога: в UART пишет только она. За проход - сколько
// влезет в TX FIFO, без ожидания (на 115200 уходит 11-12 байт в мс).
void rp2350::log_task(void* /*arg*/) {
    uint32_t stack_at   = kStackPeriodMs;
    uint32_t devices_at = kGsFirstMs;
    uint32_t sd_at      = kSdFirstMs;
    uint32_t live_at    = kLiveFirstMs;
    for (;;) {
        log_history_pack();
        // Выгрести и доложить о потерях самого журнала. Выдача - не больше
        // места в сыром блоке истории: хвост прохода за полным блоком ушёл
        // бы в потери.
        const uint32_t room = util::log_history_room();
        const bool pending  = platform::log_service(room < kDrainChunkBytes ? room : kDrainChunkBytes);
        // Очереди шины: сброс машины по M1, фронты сигналов, опоздания выдачи
        // байта (FIFO на четыре). Забирать часто, а log_task просыпается чаще всех.
        rp2350::hostlink::bus_queues_poll();
        log_core1_liveness();
        const uint32_t now = platform::mono_ms();
        // Живые устройства: печать, только когда с ними говорили.
        if (platform::due(now, devices_at)) {
            devices_at = now + kSlowPeriodMs;
            machine::gs::bridge_log_stats();
            machine::live::ay_live_log_stats();
            machine::live::saa_live_log_stats();
            machine::live::dac_live_log_stats();
            log_audio_underruns();
        }
        if (platform::due(now, sd_at)) {
            sd_at = now + kSlowPeriodMs;
            log_storage();
        }
        devices::sd::sd_spi_log_trace_if_new();
        log_live(now, live_at);
        if (platform::due(now, stack_at)) {
            stack_at = now + kStackPeriodMs;
            log_stack_marks();
            log_core1_loop_rate(now);
            log_render_load(now);
        }

        // Осталось в кольцах - через 2 тика (1 мс; FIFO на 32 байта
        // пустеет за 2.8 мс), пусто - через 10 мс.
        vTaskDelay(pending ? ticks_for_us(1000) : ticks_for_us(10000));
    }
}

namespace rp2350 {

void log_task_set_app_handle(TaskHandle_t h) {
    s_app_task = h;
}

} // namespace rp2350
