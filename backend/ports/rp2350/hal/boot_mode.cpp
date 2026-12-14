// SPDX-License-Identifier: MIT
// Режим загрузки и запрос на следующую: RP2350.
//
// Запрос - одно слово в регистре POWMAN, всегда запитанного домена.
// Сторожевой scratch[0] занят счётчиком загрузок, тем, что печатает строка
// "boot: reset".

#include "platform/boot_mode.h"

#include <cstring>

#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/irq.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/psm.h"
#include "hardware/structs/timer.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico.h"
#include "pico/multicore.h"

#include "platform/board_info.h"
#include "platform/config_flash.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "hostlink/bus.h" // kPinBootJumper
#include "hal/boot_save.h"
#include "hw_config.h"
#include "psram/psram_driver.h"

namespace {

// Старшие три байта метки, младший - признаки.
constexpr uint32_t kMagic                = 0x43464700u; // 'CFG' и байт под признаки
constexpr uint32_t kMagicMask            = 0xffffff00u;
constexpr uint32_t kFlagConfigurator     = 1u << 0;
constexpr uint32_t kDoorbellMask         = 1u << 0; // звонок сохранения на Core0
constexpr uint32_t kWatchdogEntryScratch = 4;       // scratch[4..7] - адрес входа watchdog_reboot
constexpr uint8_t kJedecReadId           = 0x9f;
constexpr uint32_t kFlagSaved            = 1u << 1;
constexpr uint32_t kFlagDropGui          = 1u << 2;

constexpr uint32_t kSlotFlags = 0;

uint32_t flags_of(const platform::BootRequest& req) {
    uint32_t flags = kMagic;
    if (req.configurator) flags |= kFlagConfigurator;
    if (req.saved) flags |= kFlagSaved;
    if (req.drop_open_gui) flags |= kFlagDropGui;
    return flags;
}

} // namespace

void platform::boot_reboot(const BootRequest& req) {
    powman_hw->scratch[kSlotFlags] = flags_of(req);

    // Перезагрузка сторожем без возврата.
    watchdog_reboot(0, 0, 1);
    for (;;) {
        tight_loop_contents();
    }
}

namespace {

// Запись ведёт Core0. PSM гасит домены по порядку, и выключение домена
// гасит все следующие за ним: FRCE_OFF у PROC0 сбрасывает и PROC1. PROC1 в
// порядке последний и выключается один. Поэтому Core1 передаёт задание
// через doorbell и ждёт, а Core0 выключает его.
struct SaveJob {
    platform::BootRequest req;
    uint32_t slot;
    const uint8_t* page;
    uint32_t bytes;
};
SaveJob s_job;
int s_bell = -1;

// Core1 и DMA исполняют и читают из флеша, а на время стирания окна XIP
// нет. FRCE_OFF сторожевой сброс не снимает, и Core1 осталось бы
// выключенным после загрузки. Поэтому бит снимается вручную, и сброс
// выдаётся следующей же записью.
[[noreturn]] void save_and_reset(SaveJob job) {
    (void)save_and_disable_interrupts();

    hw_set_bits(&psm_hw->frce_off, PSM_FRCE_OFF_PROC1_BITS);
    while ((psm_hw->done & PSM_DONE_PROC1_BITS) != 0u) {
        tight_loop_contents();
    }

    for (uint32_t ch = 0; ch < NUM_DMA_CHANNELS; ++ch) {
        hw_clear_bits(&dma_hw->ch[ch].al1_ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    }
    dma_hw->abort = (1u << NUM_DMA_CHANNELS) - 1u;
    while (dma_hw->abort != 0u) {
        tight_loop_contents();
    }

    const uint8_t* const dst = platform::config_flash_view(job.slot);
    if (dst != nullptr && job.page != nullptr && job.bytes == FLASH_SECTOR_SIZE) {
        const uint32_t off = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(dst) - XIP_BASE);
        flash_range_erase(off, job.bytes);
        flash_range_program(off, job.page, job.bytes);
        job.req.saved = std::memcmp(dst, job.page, job.bytes) == 0;
    }
    powman_hw->scratch[kSlotFlags] = flags_of(job.req);

    watchdog_hw->scratch[kWatchdogEntryScratch] = 0; // без адреса входа: обычная загрузка с флеша
    hw_set_bits(&psm_hw->wdsel, PSM_WDSEL_BITS & ~(PSM_WDSEL_ROSC_BITS | PSM_WDSEL_XOSC_BITS));
    hw_clear_bits(&psm_hw->frce_off, PSM_FRCE_OFF_PROC1_BITS);
    watchdog_hw->ctrl = WATCHDOG_CTRL_TRIGGER_BITS;
    for (;;) {
        tight_loop_contents();
    }
}

void bell_isr() {
    save_and_reset(s_job);
}

} // namespace

void rp2350::hal::boot_save_init() {
    s_bell = multicore_doorbell_claim_unused(kDoorbellMask, false);
    if (s_bell < 0) return;
    const uint irq = multicore_doorbell_irq_num(static_cast<uint>(s_bell));
    irq_set_exclusive_handler(irq, bell_isr);
    // Выше порога FreeRTOS: критические секции планировщика его не держат.
    irq_set_priority(irq, rp2350::hostlink::kIrqPrioDoorbell);
    irq_set_enabled(irq, true);
}

void platform::boot_reboot_saving(BootRequest req, uint32_t slot, const uint8_t* page, uint32_t bytes) {
    s_job = SaveJob{req, slot, page, bytes};
    if (get_core_num() == 0u) save_and_reset(s_job);
    if (s_bell < 0) boot_reboot(req); // без обработчика на Core0: выход без записи
    (void)save_and_disable_interrupts();
    __dmb();
    multicore_doorbell_set_other_core(static_cast<uint>(s_bell));
    // Core0, взявший задание, первым делом выключает это ядро. Не выключил за
    // секунду - он стоит в отказе: перезапуск без записи, "не сохранено".
    // Таймер читается и с погашенными прерываниями.
    constexpr uint32_t kBellWaitUs = 1000000;
    const uint32_t t0              = timer_hw->timerawl;
    while (timer_hw->timerawl - t0 < kBellWaitUs) {
        tight_loop_contents();
    }
    req.saved = false;
    boot_reboot(req);
}

bool platform::boot_request_peek(BootRequest& out) {
    const uint32_t flags = powman_hw->scratch[kSlotFlags];
    if ((flags & kMagicMask) != kMagic) return false;

    out               = BootRequest{};
    out.configurator  = (flags & kFlagConfigurator) != 0u;
    out.drop_open_gui = (flags & kFlagDropGui) != 0u;
    out.saved         = (flags & kFlagSaved) != 0u;
    return true;
}

bool platform::boot_request_take(BootRequest& out) {
    debug_logf("boot: carryover %08lx\n", static_cast<unsigned long>(powman_hw->scratch[kSlotFlags]));
    const bool have = boot_request_peek(out);
    // Гасится в любом случае: запрос одноразовый, и битый не должен
    // пережить эту загрузку.
    powman_hw->scratch[kSlotFlags] = 0;
    return have;
}

bool platform::boot_jumper_closed() {
    gpio_init(rp2350::hostlink::kPinBootJumper);
    gpio_set_dir(rp2350::hostlink::kPinBootJumper, GPIO_IN);
    gpio_pull_up(rp2350::hostlink::kPinBootJumper);
    // Подтяжке нужно время поднять вход: ёмкость провода к перемычке на
    // порядок больше ёмкости вывода.
    platform::busy_wait(100);
    const bool closed = !gpio_get(rp2350::hostlink::kPinBootJumper);
    return closed;
}

bool platform::config_rom_active() {
    return rp2350::hostlink::config_rom_enabled();
}

uint8_t* platform::config_rom_page() {
    return rp2350::hostlink::config_rom_enabled() ? rp2350::hostlink::config_rom_page() : nullptr;
}

uint32_t platform::config_rom_page_bytes() {
    return rp2350::hostlink::config_rom_page_bytes();
}

namespace {
uint32_t s_flash_id = 0;
} // namespace

void platform::board_flash_id_read() {
    const uint8_t tx[4] = {kJedecReadId, 0, 0, 0};
    uint8_t rx[4]       = {};
    const uint32_t mask = save_and_disable_interrupts();
    flash_do_cmd(tx, rx, sizeof(tx));
    restore_interrupts(mask);
    s_flash_id = (uint32_t{rx[1]} << 16) | (uint32_t{rx[2]} << 8) | rx[3];
}

platform::BoardInfo platform::board_info() {
    BoardInfo b{};
    b.chip_revision = rp2350_chip_version();
    b.sys_hz        = clock_get_hz(clk_sys);
    b.flash_bytes   = PICO_FLASH_SIZE_BYTES;
    b.flash_id      = s_flash_id;
    b.psram_bytes   = PICO_PSRAM_SIZE_BYTES;
    uint32_t div = 0, rx = 0;
    rp2350::psram::psram_get_timing(div, rx);
    b.psram_sck_hz  = div != 0 ? b.sys_hz / div : 0u;
    b.psram_rxdelay = static_cast<uint8_t>(rx);
    return b;
}
