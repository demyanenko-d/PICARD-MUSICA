// SPDX-License-Identifier: MIT
#include "setup/config_mode.h"

#include "platform/boot_mode.h"
#include "platform/compiler.h"
#include "platform/config_flash.h"
#include "platform/log.h"

#include "player/config/config_store.h"

#include "player/config/config_service.h"
#include "player/config/rom_areas.h"
#include "player/state/track.h"

#include "machine/hal/host_link.h"

#include "setup/config_term_service.h"
#include "setup/tools/tools_service.h"

namespace setup {

using namespace tools;

namespace {

SOUNDSINTH_NOINLINE void reboot_from_configurator(machine::protocol::ConfigExit exit) {
    platform::BootRequest req;
    req.configurator = exit == machine::protocol::ConfigExit::Reenter;
    // Файл-приглашение на карте снимается при любом выходе из конфигуратора;
    // при простом сбросе он остаётся, и машина снова попадёт в конфигуратор.
    req.drop_open_gui = true;
    debug_logf("config: exit %u, reboot\n", static_cast<unsigned>(exit));
    // Выбранные образы ПЗУ запишет следующая загрузка.
    if (exit == machine::protocol::ConfigExit::Save) player::config::rom_stage_commit();
    // Машину в сброс: после перезагрузки платы шины для неё нет.
    machine::hal::host_hold_for_reboot();
    uint8_t* const page = platform::config_rom_page();
    if (exit == machine::protocol::ConfigExit::Save && page != nullptr && platform::config_rom_page_bytes() >= player::config::kPageBytes) {
        // Блок собирается в странице конфигуратора: машина в сбросе и её
        // уже не читает.
        const player::config::NextWrite next = player::config::store_next(platform::config_flash_view(0), platform::config_flash_view(1));
        uint32_t pad_bytes                   = 0;
        const uint8_t* const pads            = player::config::pads_to_save(&pad_bytes);
        player::config::page_build(page, player::config::settings(), next.counter, pads, pad_bytes);
        platform::boot_reboot_saving(req, static_cast<uint32_t>(next.slot), page, player::config::kPageBytes);
    }
    platform::boot_reboot(req);
}

} // namespace

// Код режима - во флеше: в цикле Core1 (ОЗУ) от него одна проверка и
// вызов, правки здесь цикл не сдвигают и не раздувают.
SOUNDSINTH_NOINLINE void config_mode_serve(machine::protocol::HostProtocol& host, uint8_t* page) {
    tools_serve(page, player::state::g_track_memory.scratch);
    // Меню на плате: выход выбран там же, а не командой ПЗУ.
    if (config_term_on()) {
        const ConfigUiExit term = config_term_serve(page);
        if (term == ConfigUiExit::Save) {
            player::config::settings_set(config_term_draft());
            reboot_from_configurator(machine::protocol::ConfigExit::Save);
        }
        if (term == ConfigUiExit::Discard) reboot_from_configurator(machine::protocol::ConfigExit::Discard);
    }
    const machine::protocol::ConfigExit exit = host.take_config_exit();
    if (exit != machine::protocol::ConfigExit::None) reboot_from_configurator(exit);
}

} // namespace setup
