// SPDX-License-Identifier: MIT
#include "machine/host.h"

#include "platform/boot_mode.h"
#include "platform/log.h"

#include "devices/bdi/bdi.h"
#include "devices/divmmc_card/divmmc_card.h"
#include "devices/zcontroller/zcontroller.h"

#include "player/audio/sound_provider.h"
#include "player/live/live_session.h"

#include "machine/config/config_service.h"
#include "machine/config/config_apply.h"
#include "machine/gs/gs_bridge.h"
#include "machine/hal/host_link.h"
#include "machine/live/ay_midi_tap.h"
#include "machine/live/machine_sound.h"
#include "machine/nav/nav_board.h"

namespace machine {
namespace {

protocol::HostProtocol s_protocol;
// Глобальный объект, а не static внутри функции: локальный static с
// нетривиальным конструктором даёт guard-код на атомиках и WFE, и вместе с
// работающим FreeRTOS вешает загрузку молча. Порядок инициализации в одной
// единице трансляции задан порядком объявления: s_protocol раньше s_orch.
SessionOrchestrator s_orch(s_protocol);
ConfigModeServe s_config_mode = nullptr;

} // namespace

protocol::HostProtocol& host_protocol() {
    return s_protocol;
}

protocol::HostProtocol::Callbacks host_session_callbacks() {
    return session_orchestrator_callbacks(s_orch);
}

void host_apply_settings() {
    config::config_apply(machine::config::settings());
}

bool host_reserve_bdi(uint8_t* (*take)(uint32_t bytes)) {
    return devices::bdi::bdi_reserve(take) && nav::nav_reserve(take);
}

void host_set_bdi_ext(bool on) {
    devices::bdi::bdi_set_ext(on);
}

void host_init(const HostDeps& d) {
    s_config_mode = d.config_mode;
    // Автомат карты свой у каждой стороны, общий только носитель.
    //
    // Выключенные настройками карты DivMMC и Z-Controller портов не
    // занимают: на машине со своим интерфейсом карты два устройства на
    // одном чтении дали бы столкновение на шине. При DISKSYS=DIVMMC
    // одна из карт включена всегда.
    const machine::config::Settings& cfg = machine::config::settings();
    const bool card1                     = machine::config::device_on(cfg.divmmc_card1);
    const bool card2                     = machine::config::device_on(cfg.divmmc_card2);
    if (card1 || card2) {
        devices::divmmc_card::divmmc_card_init(card1, card2);
        debug_logf("core1: divmmc cards %u %u on 0xE7/0xEB\n", static_cast<unsigned>(card1), static_cast<unsigned>(card2));
    }
    if (machine::config::device_on(cfg.zcontroller)) {
        devices::zcontroller::zcontroller_init();
        debug_log("core1: z-controller on 0x57/0x77\n");
    } else {
        debug_log("core1: z-controller disabled by settings\n");
    }
    // Beta Disk: код автомата ВГ93 и обработчиков порт уже скопировал в
    // банки 8-15 ОЗУ DivMMC, за ним BdiHost.
    if (d.bdi_mem != nullptr) {
        const bool ok = devices::bdi::bdi_start(d.bdi_mem, d.bdi_bytes);
        debug_logf("core1: beta disk %s, code %u B in banks\n", ok ? "on" : "FAILED", static_cast<unsigned>(d.bdi_code_size));
    }
    // Живой AY/YM: включается до первой записи в порт, на шину не
    // отвечает - только слушает. В конфигураторе не заводится.
    live::live_chips_configure(true);
    // General Sound на портах 0xBB/0xB3; выключенный настройкой портов не
    // занимает. В конфигураторе не нужен: машина в нашем ПЗУ.
    if (platform::config_rom_active()) {
        debug_log("gs: not in the configurator\n");
    } else if (cfg.gs != 0) {
        gs::bridge_init(&serve_without_wait);
    } else {
        debug_log("gs: disabled by settings\n");
    }
}

void host_bank_service(void*) {
    devices::zcontroller::zcontroller_tick();
}

void host_sound_attach() {
    // Звук машины на шине - рядом с треком: эффекты GS и живые чипы.
    if (!player::audio::add_sound_provider(live::bus_machine_sound())) debug_log("host: no slot for the bus sound provider (kSoundProvidersMax)\n");
#if SOUNDSINTH_WITH_MIDI
    // Живой MIDI - с порта A AY, отводом записей шины.
    player::live::set_input(live::ay_tap_input());
#endif
}

void host_run() {
    // Будильник холостого витка - до сеанса: его захват гасит прерывания,
    // а дальше шина уже живая.
    hal::idle_wait_init();
    debug_log("core1: bus PIO/DMA/IRQ ready, entering session_orchestrator_run\n");
    session_set_config_mode(s_config_mode);
    session_orchestrator_run(s_orch);
}

} // namespace machine
