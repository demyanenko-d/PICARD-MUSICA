// SPDX-License-Identifier: MIT
#include "setup/config_mode.h"

#include "platform/bluetooth.h"
#include "platform/boot_mode.h"
#include "platform/compiler.h"
#include "platform/config_flash.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/usb_host.h"

#include "player/player.h"

#include "machine/config/config_service.h"
#include "machine/config/config_store.h"
#include "machine/config/rom_areas.h"
#include "machine/hal/host_link.h"

#include "setup/config_term_service.h"
#include "setup/tools/tools_service.h"

namespace setup {

using tools::tools_serve;

namespace {

// Адаптеру Bluetooth - закрыть соединения и сброситься.
void shut_bluetooth() {
    constexpr uint32_t kLimitUs = 3000000;
    const uint32_t start        = platform::mono_us();
    while (!platform::bt_shut_down()) {
        if (platform::mono_us() - start >= kLimitUs) {
            debug_log("config: the bluetooth adapter did not confirm its reset\n");
            break;
        }
        platform::usb_host_task();
    }
}

SOUNDSINTH_NOINLINE void reboot_from_configurator(machine::protocol::ConfigExit exit) {
    platform::BootRequest req;
    req.configurator = exit == machine::protocol::ConfigExit::Reenter;
    // Файл-приглашение на карте снимается при любом выходе из конфигуратора;
    // при простом сбросе он остаётся, и машина снова попадёт в конфигуратор.
    req.drop_open_gui = true;
    debug_logf("config: exit %u, reboot\n", static_cast<unsigned>(exit));
    // Выбранные образы ПЗУ запишет следующая загрузка.
    if (exit == machine::protocol::ConfigExit::Save) machine::config::rom_stage_commit();
    shut_bluetooth();
    // Машину в сброс: после перезагрузки платы шины для неё нет.
    machine::hal::host_hold_for_reboot();
    uint8_t* const page = platform::config_rom_page();
    if (exit == machine::protocol::ConfigExit::Save && page != nullptr && platform::config_rom_page_bytes() >= machine::config::kStoreBlockBytes) {
        // Блок собирается в странице конфигуратора: машина в сбросе и её
        // уже не читает.
        const machine::config::NextWrite next = machine::config::store_next(platform::config_flash_view(0), platform::config_flash_view(1));
        uint32_t pad_bytes                    = 0;
        const uint8_t* const pads             = machine::config::pads_to_save(pad_bytes);
        uint32_t bt_bytes                     = 0;
        const uint8_t* const bt               = machine::config::bt_to_save(bt_bytes);
        machine::config::block_build(page, machine::config::settings(), next.counter, pads, pad_bytes, bt, bt_bytes);
        platform::boot_reboot_saving(req, next.slot, page, machine::config::kStoreBlockBytes);
    }
    platform::boot_reboot(req);
}

} // namespace

// Код режима - во флеше: в цикле Core1 (ОЗУ) от него одна проверка и
// вызов, правки здесь цикл не сдвигают и не раздувают.
SOUNDSINTH_NOINLINE void config_mode_serve(machine::protocol::HostProtocol& host, uint8_t* page) {
    tools_serve(page, player::track_memory().scratch);
    // Меню на плате: выход выбран там же, а не командой ПЗУ.
    if (config_term_on()) {
        const ConfigUiExit term = config_term_serve(page);
        if (term == ConfigUiExit::Save) {
            machine::config::settings_set(config_term_draft());
            reboot_from_configurator(machine::protocol::ConfigExit::Save);
        }
        if (term == ConfigUiExit::Discard) reboot_from_configurator(machine::protocol::ConfigExit::Discard);
    }
    const machine::protocol::ConfigExit exit = host.take_config_exit();
    if (exit != machine::protocol::ConfigExit::None) reboot_from_configurator(exit);
}

} // namespace setup
