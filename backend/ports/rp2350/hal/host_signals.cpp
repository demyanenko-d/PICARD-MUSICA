// SPDX-License-Identifier: MIT
// Сигналы машине: сброс и NMI.
//
// Обе линии импульсные, и держать их плата обязана сама: запрос только
// отмечает срок, отпускает виток. Занятым ожиданием тут нельзя - тот же
// виток обслуживает USB и подкачку.

#include "hal/host_signals.h"

#include "hardware/gpio.h"
#include "hardware/watchdog.h"

#include "platform/boot_mode.h"
#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "devices/hal/host_signals.h"
#include "devices/bdi/bdi.h"
#include "devices/hid/usb_map.h"
#include "devices/storage/storage_host.h"

#include "player/base/config.h"
#include "player/config/config_service.h"
#include "player/state/playback.h"

#include "machine/events.h"
#include "machine/gs/gs_bridge.h"
#include "machine/live/ay_live.h"
#include "machine/live/saa_live.h"

#include "hostlink/bus.h"

namespace {

// Сброс держится заметно дольше, чем нужно процессору: за линией инвертор
// с диодом, и машина отпускает её со своей постоянной времени.
constexpr uint32_t kResetHoldUs = 50000;

// 5 мс, а не сотни мкс по такту: линия монтажная, с подтяжкой и ёмкостью;
// с 200 мкс машина ловит нажатие не всегда.
constexpr uint32_t kNmiHoldUs = 5000;

// Отсрочка перед перезапуском: строка журнала уходит задачей логгера и
// без паузы наружу не выходит.
constexpr uint32_t kHardResetDelayUs = 200000;

uint32_t s_reset_until = 0;
uint32_t s_nmi_until   = 0;
uint32_t s_hard_at     = 0;
bool s_reset_held      = false;
bool s_nmi_held        = false;
bool s_hard_armed      = false;
// Перезапуск затеян ради конфигуратора: запрос отличает его от обычного.
bool s_hard_config = false;
// До разбора настроек - разрешён.
bool s_reset_allowed = true;

// Кнопка NMI (NMI_BUTTON) на выводе перемычки: нажатие засчитывается после
// kButtonUs низкого уровня, следующее - только после отпускания. Зажатая с
// включения (вход в конфигуратор) NMI не даёт, пока её не отпустят.
constexpr uint32_t kButtonUs = 20000;
uint32_t s_button_low_at     = 0;
bool s_button_ready          = false;
bool s_button_init           = false;

// Разность беззнаковых переживает заворот счётчика.
bool expired(uint32_t deadline) {
    return static_cast<int32_t>(platform::mono_us() - deadline) >= 0;
}

// Машину сбросили: замок записи на носители снят, Beta Disk, AY и SAA
// сброшены, как линией RESET; музыка без хоста и карта GS - по настройке.
SOUNDSINTH_NOINLINE void devices_after_machine_reset() {
    machine::note_machine_reset();
    devices::storage::storage_release_writers();
    devices::bdi::bdi_machine_reset();
    machine::live::ay_live_machine_reset();
    machine::live::saa_live_machine_reset();
    if (player::config::settings().stop_music_on_reset != 0) {
        machine::music_stop_request(true);
    } else {
        machine::gs::bridge_machine_reset_light();
    }
}

} // namespace

bool devices::hal::host_reset_allowed() {
    return s_reset_allowed;
}

void devices::hal::host_reset_request() {
    if (!s_reset_allowed) {
        debug_log("signal: machine reset disabled by settings\n");
        return;
    }
    // Повторное нажатие при удерживаемой линии только продлевает импульс.
    s_reset_until = platform::mono_us() + kResetHoldUs;
    if (s_reset_held) return;
    s_reset_held = true;
    rp2350::hostlink::assert_host_reset();
    // Интерфейс Beta после сброса стоит в исходном, ПЗУ TR-DOS не
    // страничено: признак обязан совпасть, иначе машина стартует с чужим
    // окном памяти.
    rp2350::hostlink::trdos_release();
    devices_after_machine_reset();
    // Уровень читается после снятия: в режиме DISKSYS=TRDOS вывод отдан
    // автомату dos_drive, и запись в регистр SIO до вывода не доходит -
    // единица здесь означает, что признак действительно снят.
    debug_logf("signal: machine reset, DOS_N=%u\n", gpio_get(rp2350::hostlink::kPinDosN) ? 1u : 0u);
}

void devices::hal::host_nmi_request() {
    s_nmi_until = platform::mono_us() + kNmiHoldUs;
    if (s_nmi_held) return;
    s_nmi_held = true;
    // Линия монтажная: её тянет вниз кнопка, а мы - переводом вывода в
    // выход. Защёлка выхода стоит в нуле с загрузки, поэтому вверх линия
    // не идёт никогда и встречно кнопке не работает.
    gpio_set_dir(rp2350::hostlink::kPinNmiN, GPIO_OUT);
    debug_log("signal: NMI\n");
}

void devices::hal::host_music_stop_request() {
    machine::music_stop_request(false);
}

void devices::hal::host_drive_swap_request() {
    devices::bdi::bdi_swap_ab();
}

void devices::hal::host_hard_reset_request() {
    if (s_hard_armed) return;
    s_hard_armed = true;
    s_hard_at    = platform::mono_us() + kHardResetDelayUs;
    // Машину держим с этой секунды: до перезапуска платы она иначе успеет
    // обратиться к эмуляторам, которых сейчас не станет. Запрещён сброс
    // (RESET_SIGNAL=0) - перезапускается только плата: линию сброса не
    // трогает ни этот запрос, ни загрузка платы.
    if (s_reset_allowed) {
        s_reset_held  = true;
        s_reset_until = platform::mono_us() + kHardResetDelayUs + kResetHoldUs;
        rp2350::hostlink::assert_host_reset();
    }
    debug_log("signal: hard reset, the board is restarting\n");
}

void devices::hal::host_configurator_request() {
    if (s_hard_armed) return;
    s_hard_armed  = true;
    s_hard_at     = platform::mono_us() + kHardResetDelayUs;
    s_hard_config = true;
    // Машину держим сразу. Сброс - и при RESET_SIGNAL=0: без него в
    // конфигуратор не войти.
    s_reset_held  = true;
    s_reset_until = platform::mono_us() + kHardResetDelayUs + kResetHoldUs;
    rp2350::hostlink::assert_host_reset();
    debug_log("signal: configurator requested, the board is restarting\n");
}

namespace rp2350::hal {

void host_signals_allow_reset(bool allow) {
    s_reset_allowed = allow;
}

// Кнопка NMI (SOUNDSINTH_NMI_BUTTON). Зовётся по сроку задач витка USB, а не каждым витком:
// настройка и опрос лежат во флеше.
void host_button_tick() {
    if (SOUNDSINTH_NMI_BUTTON == 0) return;
    constexpr uint kPin = rp2350::hostlink::kPinBootJumper;
    if (!s_button_init) {
        s_button_init = true;
        gpio_init(kPin);
        gpio_set_dir(kPin, GPIO_IN);
        gpio_pull_up(kPin);
        return;
    }
    if (gpio_get(kPin)) {
        s_button_low_at = 0;
        s_button_ready  = true;
        return;
    }
    const uint32_t now = platform::mono_us();
    if (s_button_low_at == 0) {
        s_button_low_at = now | 1u;
    } else if (s_button_ready && now - s_button_low_at >= kButtonUs) {
        s_button_ready = false;
        // Как F11: после NMI машина ждёт обычную клавиатуру.
        devices::hid::usb_map_set_key_mode(devices::hid::KeyMode::Normal);
        devices::hal::host_nmi_request();
    }
}

void SOUNDSINTH_HOT_PATH(host_signals_tick)() {
    if (s_hard_armed && expired(s_hard_at)) {
        // Перезапуск с нуля: загрузка приведёт эмуляторы в исходное; машину
        // держит в сбросе, только если сброс разрешён.
        if (s_hard_config) {
            platform::BootRequest req;
            req.configurator = true;
            platform::boot_reboot(req); // не возвращается
        }
        watchdog_reboot(0, 0, 0);
        return;
    }
    if (s_reset_held && expired(s_reset_until)) {
        rp2350::hostlink::release_host_reset();
        s_reset_held = false;
    }
    // Сброс машины по тишине на M1 (кнопка машины или свой): режим
    // клавиатуры - обычный, как после сброса с клавиатуры; ПЗУ TR-DOS уже
    // снято.
    static uint32_t s_resets_handled = 0;
    if (const uint32_t seen = rp2350::hostlink::machine_resets_seen(); seen != s_resets_handled) {
        s_resets_handled = seen;
        devices::hid::usb_map_set_key_mode(devices::hid::KeyMode::Normal);
        devices_after_machine_reset();
    }
    // Меню навигатора: музыка ждёт выхода из него.
    player::state::set_nmi_mute(rp2350::hostlink::nav_open());
    if (s_nmi_held && expired(s_nmi_until)) {
        gpio_set_dir(rp2350::hostlink::kPinNmiN, GPIO_IN);
        s_nmi_held = false;
    }
}

} // namespace rp2350::hal
