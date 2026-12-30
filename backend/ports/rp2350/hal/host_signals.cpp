// SPDX-License-Identifier: MIT
// Сигналы машине: сброс и NMI.
//
// Обе линии импульсные, и держать их плата обязана сама: запрос только
// отмечает срок, отпускает виток. Занятым ожиданием тут нельзя - тот же
// виток обслуживает USB и подкачку.

#include "hal/host_signals.h"

#include "hardware/gpio.h"
#include "hardware/watchdog.h"

#include "platform/bluetooth.h"
#include "platform/boot_mode.h"
#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "devices/hal/host_signals.h"
#include "devices/bdi/bdi.h"
#include "devices/hid/host_keys.h"
#include "devices/hid/usb_map.h"
#include "devices/storage/storage_host.h"

#include "player/status.h"

#include "machine/build_config.h"
#include "machine/config/config_service.h"
#include "machine/events.h"
#include "machine/live/machine_sound.h"

#include "hostlink/bus.h"
#include "hostlink/fe_watch.h"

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
// Сверх неё - пока адаптер Bluetooth закрывает соединения.
constexpr uint32_t kBluetoothWaitUs = 3000000;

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
//
// Off - вывод не настроен; Wait - ждёт отпускания (зажата с включения или
// уже дала NMI); Up - отпущена; Low - нажата с s_button_low_at.
constexpr uint32_t kButtonUs = 20000;
enum class Button : uint8_t { Off, Wait, Up, Low };
Button s_button          = Button::Off;
uint32_t s_button_low_at = 0;

devices::hid::HostKeys s_keys;

bool expired(uint32_t deadline) {
    return platform::due(platform::mono_us(), deadline);
}

// Машину сбросили: замок записи на носители снят, Beta Disk сброшен, звук
// машины - как после смены программы.
SOUNDSINTH_NOINLINE void devices_after_machine_reset() {
    machine::note_host_gone();
    devices::storage::storage_release_writers();
    devices::bdi::bdi_machine_reset();
    machine::live::sound_after_program_change(machine::MusicStop::MachineReset);
}

// Перезапуск платы через kHardResetDelayUs. hold_machine - машина в сбросе
// с этой секунды и до перезапуска: иначе она успеет обратиться к
// эмуляторам, которых сейчас не станет.
void arm_board_restart(bool config, bool hold_machine) {
    const uint32_t now = platform::mono_us();
    s_hard_armed       = true;
    s_hard_at          = now + kHardResetDelayUs;
    s_hard_config      = config;
    platform::bt_shut_down(); // ждёт его host_signals_tick
    if (!hold_machine) return;
    s_reset_held  = true;
    s_reset_until = now + kHardResetDelayUs + kBluetoothWaitUs + kResetHoldUs;
    rp2350::hostlink::assert_host_reset();
}

// Перезапуск с нуля: загрузка приведёт эмуляторы в исходное; машину держит в
// сбросе, только если сброс разрешён. Вне SRAM: нужна только здесь.
SOUNDSINTH_NOINLINE void restart_board() {
    if (!platform::bt_shut_down() && !expired(s_hard_at + kBluetoothWaitUs)) return;
    if (s_hard_config) {
        platform::BootRequest req;
        req.configurator = true;
        platform::boot_reboot(req); // не возвращается
    }
    watchdog_reboot(0, 0, 0);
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
    rp2350::hostlink::dos_state_after_reset();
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
    machine::music_stop_request(machine::MusicStop::F10);
}

void devices::hal::host_drive_swap_request() {
    devices::bdi::bdi_swap_ab();
}

void devices::hal::host_hard_reset_request() {
    if (s_hard_armed) return;
    // Запрещён сброс (RESET_SIGNAL=0) - перезапускается только плата: линию
    // сброса не трогает ни этот запрос, ни загрузка платы.
    arm_board_restart(false, s_reset_allowed);
    debug_log("signal: hard reset, the board is restarting\n");
}

void devices::hal::host_configurator_request() {
    if (s_hard_armed) return;
    // Сброс - и при RESET_SIGNAL=0: без него в конфигуратор не войти.
    arm_board_restart(true, true);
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
    if (s_button == Button::Off) {
        s_button = Button::Wait;
        gpio_init(kPin);
        gpio_set_dir(kPin, GPIO_IN);
        gpio_pull_up(kPin);
        return;
    }
    if (gpio_get(kPin)) {
        s_button = Button::Up;
        return;
    }
    const uint32_t now = platform::mono_us();
    if (s_button == Button::Up) {
        s_button        = Button::Low;
        s_button_low_at = now;
    } else if (s_button == Button::Low && now - s_button_low_at >= kButtonUs) {
        s_button = Button::Wait;
        // Как F11: после NMI машина ждёт обычную клавиатуру.
        devices::hid::usb_map_set_key_mode(devices::hid::KeyMode::Normal);
        devices::hal::host_nmi_request();
    }
}

namespace {

// Сочетания на клавиатуре машины, раз в kKeysPeriodUs. Во флеше.
SOUNDSINTH_NOINLINE void machine_keys_tick(uint32_t now) {
    using Action    = devices::hid::HostKeys::Action;
    const auto rows = rp2350::hostlink::fe_watch_rows(now);
    const Action a  = s_keys.poll(rows, now);
    // Чтения двух рядов при ZXC: по ним видно, есть ли в матрице диоды.
    static uint8_t s_shown = 0;
    const uint8_t digits   = (rows.pressed[0] & 0x0eu) == 0x0eu ? rows.pressed[4] : uint8_t{0};
    if (digits != 0 && digits != s_shown) debug_logf("keys: ZXC, rows %02x %02x\n", rows.pressed[0], digits);
    if (digits == 0 && s_shown != 0) debug_logf("keys: ZXC and a digit over, rows %02x %02x, fresh %02x\n", rows.pressed[0], rows.pressed[4], rows.fresh);
    s_shown = digits;
    if (a == Action::None) return;
    static constexpr const char* kNames[] = {"", "reset", "NMI", "sound reset", "setup"};
    debug_logf("keys: machine keyboard, %s\n", kNames[static_cast<uint32_t>(a)]);
    // Как те же клавиши USB: машина ждёт обычную клавиатуру.
    if (a != Action::SoundReset) devices::hid::usb_map_set_key_mode(devices::hid::KeyMode::Normal);
    if (a == Action::Reset) devices::hal::host_reset_request();
    if (a == Action::Nmi) devices::hal::host_nmi_request();
    if (a == Action::Setup) devices::hal::host_configurator_request();
    if (a == Action::SoundReset) machine::live::sound_reset();
}

} // namespace

void SOUNDSINTH_HOT_PATH(host_signals_tick)() {
    constexpr uint32_t kKeysPeriodUs = 10000;
    static uint32_t s_keys_at        = 0;
    if (const uint32_t now = platform::mono_us(); platform::period_elapsed(s_keys_at, now, kKeysPeriodUs)) machine_keys_tick(now);
    if (s_hard_armed && expired(s_hard_at)) {
        restart_board();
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
    player::mute(rp2350::hostlink::nav_open());
    if (s_nmi_held && expired(s_nmi_until)) {
        gpio_set_dir(rp2350::hostlink::kPinNmiN, GPIO_IN);
        s_nmi_held = false;
    }
}

} // namespace rp2350::hal
