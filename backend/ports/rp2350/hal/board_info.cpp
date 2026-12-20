// SPDX-License-Identifier: MIT
// Сведения о плате для конфигуратора: ревизия чипа, частоты, флеш и PSRAM.

#include "platform/board_info.h"

#include <cstdint>

#include "hardware/clocks.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico.h"

#include "psram/psram_driver.h"

namespace {

constexpr uint8_t kJedecReadId = 0x9f;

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
