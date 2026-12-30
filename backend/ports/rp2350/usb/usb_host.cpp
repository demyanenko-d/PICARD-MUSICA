// SPDX-License-Identifier: MIT
// USB-хост: подъём стека, виток, повтор подъёма, подключения устройств.
//
// Классы - отдельными файлами: HID, геймпад, Xbox, флешка, Bluetooth. Ядру от класса нужна только строка таблицы kUsbModules.

#include "usb/usb_host.h"

#include <cinttypes>
#include <cstddef>
#include <iterator>

#include "hardware/irq.h"
#include "hardware/sync.h"
#include "hardware/structs/powman.h"
#include "hardware/structs/usb.h"
#include "hardware/structs/watchdog.h"
#include "pico.h"
#include "tusb.h"
// После tusb.h: сам он конфигурацию стека не подключает.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#include "host/hcd.h"
#pragma GCC diagnostic pop
#include "host/hub.h"
#include "host/usbh_pvt.h"
#include "host/soundsinth_diag.h"

#include "platform/compiler.h"
#include "platform/hot_path.h"
#include "platform/bluetooth.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/usb_host.h"
#include "util/hex.h"

#include "hw_config.h" // kIrqPrioUsb
#include "hal/host_signals.h"
#include "remote.h"
#include "usb/bt_host.h"
#include "usb/usb_internal.h"
#include "usb/usb_msc.h"
#include "usb/xbox_host.h"

// Отказы TU_ASSERT в стеке (CFG_TUSB_DEBUG_BREAKPOINT) и адрес возврата
// последнего - в функцию с проверкой, addr2line по .elf. Пишет только Core1.
extern "C" {
volatile uint32_t soundsinth_tu_asserts;
volatile uint32_t soundsinth_tu_assert_pc;
void soundsinth_tu_assert(void) {
    soundsinth_tu_asserts   = soundsinth_tu_asserts + 1;
    soundsinth_tu_assert_pc = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
}
}

namespace rp2350::usb {

uint32_t g_rearms = 0;

namespace {

// Самый долгий виток host_task(). Виток крутит ядро шины: число говорит,
// насколько стек способен задержать кооперативную часть цикла; прерывания
// он не гасит.
uint32_t s_task_max_us = 0;

// Чем занять ожидание внутри стека. Ставит цикл того ядра, которое ведёт
// шину; до установки ожидания просто крутятся.
util::ServiceFn s_wait_service = nullptr;
void* s_wait_user              = nullptr;

// Классы хоста. Новый класс - строка.
const UsbModule* const kUsbModules[] = {&kHidModule, &kPadModule, &kXboxModule, &kMscModule, &kBtModule};

// Тёплый перезапуск. Перезапуск сторожем (вход в конфигуратор, выход из
// него) CHIP_RESET не обновляет, и HAD_POR от включения держится через все
// такие перезапуски; их видно по причине в регистре сторожа.
bool warm_restart() {
    return (powman_hw->chip_reset & POWMAN_CHIP_RESET_HAD_POR_BITS) == 0u || watchdog_hw->reason != 0u;
}

} // namespace

uint16_t hex_bytes(char* out, size_t cap, const uint8_t* p, uint16_t n) {
    const size_t fit = cap == 0 ? 0 : (cap - 1u) / 3u;
    if (n > fit) n = static_cast<uint16_t>(fit);
    for (uint16_t i = 0; i < n; ++i) {
        out[i * 3u]      = util::hex_digit(p[i] >> 4u);
        out[i * 3u + 1u] = util::hex_digit(p[i]);
        out[i * 3u + 2u] = ' ';
    }
    if (cap != 0) out[n * 3u] = '\0';
    return n;
}

// Буфер строки журнала 192 Б, отсюда 24 байта в строку.
void dump_descriptor(const uint8_t* desc, uint16_t len) {
    char line[80];
    for (uint16_t off = 0; off < len; off += 24u) {
        const uint16_t left = static_cast<uint16_t>(len - off);
        const uint16_t n    = left < 24u ? left : 24u;
        hex_bytes(line, sizeof(line), desc + off, n);
        debug_logf("usb:   dsc %03u: %s\n", off, line);
    }
}

namespace {

// Сброс шины USB: SE0 дольше 10 мс возвращает устройство в Default с адресом 0.
// Питание на разъёме не снимается, и после перезапуска платы устройство
// остаётся с прежним адресом. hcd_port_reset порта RP2350 пуст, а
// SIE_CTRL.RESET_BUS держит SE0 1 мкс, поэтому SE0 ставится прямым управлением PHY.
constexpr uint32_t kBusResetHoldUs     = 15000; // больше 10 мс по спецификации
constexpr uint32_t kBusResetRecoveryUs = 20000; // TRSTRCY, с запасом

void bus_reset() {
    // Одиночный режим обязателен: при TX_DIFFMODE=1 линия TX_DM
    // игнорируется, и нуля на обеих не выйдет.
    constexpr uint32_t kDrive    = USB_USBPHY_DIRECT_TX_DP_OE_BITS | USB_USBPHY_DIRECT_TX_DM_OE_BITS;
    constexpr uint32_t kLow      = USB_USBPHY_DIRECT_TX_DP_BITS | USB_USBPHY_DIRECT_TX_DM_BITS | USB_USBPHY_DIRECT_TX_DIFFMODE_BITS;
    constexpr uint32_t kOverride = USB_USBPHY_DIRECT_OVERRIDE_TX_DP_OE_OVERRIDE_EN_BITS | USB_USBPHY_DIRECT_OVERRIDE_TX_DM_OE_OVERRIDE_EN_BITS |
                                   USB_USBPHY_DIRECT_OVERRIDE_TX_DP_OVERRIDE_EN_BITS | USB_USBPHY_DIRECT_OVERRIDE_TX_DM_OVERRIDE_EN_BITS |
                                   USB_USBPHY_DIRECT_OVERRIDE_TX_DIFFMODE_OVERRIDE_EN_BITS;

    const uint32_t direct_was   = usb_hw->phy_direct;
    const uint32_t override_was = usb_hw->phy_direct_override;

    // Выходы включены, уровни и режим - нули. Значения выставляются до
    // того, как override отдаёт линии нам: иначе PHY на миг получит чужое.
    hw_write_masked(&usb_hw->phy_direct, kDrive, kDrive | kLow);
    hw_set_bits(&usb_hw->phy_direct_override, kOverride);

    // При RESET_SIGNAL=0 машина уже работает: 35 мс шину ведут PIO, DMA и
    // прерывания, цикл Core1 стоит.
    //
    // Из витка - только после tuh_deinit: иначе сброс выдёргивает шину из-под
    // начатого обмена, и HCD падает (buf_ctrl already available).
    const uint32_t start = platform::mono_us();
    while (platform::mono_us() - start < kBusResetHoldUs) {
        tight_loop_contents();
    }
    const uint32_t held = platform::mono_us() - start;

    // Отпускаем в обратном порядке: сперва вернуть линии SIE, потом
    // прежние значения полей.
    usb_hw->phy_direct_override = override_was;
    usb_hw->phy_direct          = direct_was;

    const uint32_t settle = platform::mono_us();
    while (platform::mono_us() - settle < kBusResetRecoveryUs) {
        tight_loop_contents();
    }
    debug_logf("usb: bus reset, SE0 held %" PRIu32 " us\n", held);
}

// Состояние сторожа перечисления; сам сторож - ниже, рядом с витком.
constexpr uint32_t kRetryAfterUs = 2500000;
constexpr uint8_t kRetryLimit    = 2;

uint32_t s_up_us     = 0;
uint8_t s_retries    = 0;
bool s_retry_armed   = false;
bool s_host_up       = false; // host_init звали: без него tuh_task не крутится
uint32_t s_attach_us = 0;     // последнее подключение устройства
// Окно ожидания идёт. Снимается по истечении: метки 32-разрядные, и без
// признака разность снова попала бы в окно через 71.6 мин.
bool s_settle_open = false;
bool s_ports_asked = false; // состояние портов концентратора спрошено
// Чего ждут настройки (usb_host_expect): клавиатура на шине и флешка-носитель.
bool s_expect_keyboard = false;
bool s_expect_medium   = false;

} // namespace

bool host_settling() {
    if (!s_settle_open) return false;
    const uint32_t now = platform::mono_us();
    if (now - s_up_us < kRetryAfterUs || now - s_attach_us < kRetryAfterUs) return true;
    s_settle_open = false;
    return false;
}

void host_init() {
    for (const UsbModule* m : kUsbModules) {
        if (m->stack_up != nullptr && !m->stack_up()) return;
    }
    g_rearms      = 0;
    s_task_max_us = 0;
    s_host_up     = true;

    // Роль корневого порта задаётся явно: tuh_init(0) устарел. Одним вызовом
    // поднимается любая сторона стека.
    const tusb_rhport_init_t rh = {
        .role  = TUSB_ROLE_HOST,
        .speed = TUSB_SPEED_AUTO,
    };
    if (!tusb_init(0, &rh)) {
        debug_log("usb: host did not come up\n");
        return;
    }
    // Приоритет - после подъёма: обработчик регистрирует он.
    irq_set_priority(USBCTRL_IRQ, hostlink::kIrqPrioUsb);
    // После подъёма: до него контроллер не в режиме хоста и шину не ведёт.
    // До первого витка стека: событие подключения лежит в очереди и
    // разбирается позже, так что перечисление начнётся уже по сброшенной
    // шине.
    bus_reset();
    s_up_us       = platform::mono_us();
    s_settle_open = true;
    s_ports_asked = false;
    // Повтор сторожим только после тёплого перезапуска.
    s_retry_armed = warm_restart();
    // Метка времени: от сброса до готовности хоста - это наша загрузка, а
    // дальше идёт перечисление, которым правит устройство.
    debug_logf("usb: host up on the built-in controller, t=%" PRIu32 " ms\n", s_up_us / 1000u);
}

bool keyboard_expected() {
    return s_expect_keyboard;
}

bool medium_expected() {
    return s_expect_medium;
}

namespace {

// Перечисление, стоящее на одном шаге дольше 2 с: адрес, шаг, сколько
// стоит. Раз в секунду, пишет только Core1.
struct EnumStuck {
    uint32_t seq;
    uint8_t daddr;
    uint8_t stage;
    uint32_t ms;
};
EnumStuck s_enum_stuck;

// Раз в kWatchPeriodUs - снимок перечисления, застрявшего дольше kEnumStuckMs.
constexpr uint32_t kWatchPeriodUs = 1000000;
constexpr uint32_t kEnumStuckMs   = 2000;

void enum_watch(uint32_t now) {
    static uint32_t s_last_us = 0;
    if (!platform::period_elapsed(s_last_us, now, kWatchPeriodUs)) return;
    uint8_t daddr = 0;
    uint8_t stage = 0;
    uint32_t ms   = 0;
    soundsinth_enum_state(&daddr, &stage, &ms);
    if (daddr == 0xffu || ms <= kEnumStuckMs) return;
    EnumStuck& e = s_enum_stuck;
    e.daddr      = daddr;
    e.stage      = stage;
    e.ms         = ms;
    __dmb();
    e.seq = e.seq + 1;
}

// Устройство на порту концентратора включено, но не опознано. Так зависает
// адаптер Bluetooth, которого перезапуск платы застал с соединениями: до снятия
// питания он не отвечает. Проверка одна, после подъёма.
constexpr uint32_t kPortsAfterUs = 15000000; // дольше повторов опознания
constexpr uint8_t kHubAddr       = CFG_TUH_DEVICE_MAX + 1;
constexpr uint8_t kHubPorts      = 4;

bool port_known(uint8_t port) {
    for (uint8_t a = 1; a <= CFG_TUH_DEVICE_MAX; ++a) {
        tuh_bus_info_t bus{};
        if (tuh_mounted(a) && tuh_bus_info_get(a, &bus) && bus.hub_addr == kHubAddr && bus.hub_port == port) return true;
    }
    return false;
}

void ask_port(uint8_t port);

void port_answer(tuh_xfer_t* x) {
    if (x->result != XFER_RESULT_SUCCESS || x->actual_len < 4u) return;
    const uint8_t port   = static_cast<uint8_t>(x->setup->wIndex);
    const bool connected = (x->buffer[0] & 1u) != 0;
    if (connected && !port_known(port)) {
        debug_logf("usb: device on hub port %u does not answer, status %02X%02X - unplug it and plug it back\n", port, x->buffer[1], x->buffer[0]);
    }
    ask_port(static_cast<uint8_t>(port + 1u));
}

void ask_port(uint8_t port) {
    if (port <= kHubPorts) hub_port_get_status(kHubAddr, port, nullptr, port_answer, 0);
}

void ports_tick(uint32_t now) {
    if (s_ports_asked || now - s_up_us < kPortsAfterUs) return;
    s_ports_asked = true;
    if (tuh_mounted(kHubAddr)) ask_port(1);
}

} // namespace

// Стек сам отключает прежнее устройство порта и сбрасывает порт.
void usb_reattach(uint8_t addr) {
    tuh_bus_info_t bus{};
    if (!tuh_bus_info_get(addr, &bus)) return;
    hcd_event_t e{};
    e.rhport              = bus.rhport;
    e.event_id            = HCD_EVENT_DEVICE_ATTACH;
    e.connection.hub_addr = bus.hub_addr;
    e.connection.hub_port = bus.hub_port;
    hcd_event_handler(&e, false);
}

namespace {

// Задачи классов - по сроку, а не каждым витком: виток при работающем
// плагине просыпается на каждом прерывании шины, а задачам классов (сторож
// заказов, смена признака флешки) задержка в миллисекунды не мешает.
constexpr uint32_t kTickPeriodUs = 2000;
uint32_t s_tick_us               = 0;

// Во флеше: в SRAM-витке остаются проверка срока и один вызов.
SOUNDSINTH_NOINLINE void modules_tick(uint32_t now) {
    // Low Speed прямо в разъёме: SOF нет, опрос прерывающих точек - отсюда.
    soundsinth_hcd_no_sof_tick();
    enum_watch(now);
    ports_tick(now);
    for (const UsbModule* m : kUsbModules) {
        if (m->tick != nullptr) m->tick(now);
    }
    // Кнопка платы - тем же сроком.
    rp2350::hal::host_button_tick();
}

// --- Повтор подъёма стека после тёплого перезапуска ---
//
// Устройства за концентратором после тёплого перезапуска сброса не получают,
// и пропустившее перечисление не возвращается. Поэтому стек поднимается заново:
// tuh_deinit останавливает все обмены; один сброс шины без него роняет HCD
// в панику. Попытка стоит 35 мс (SE0 15 мс и восстановление 20 мс), на это
// время цикл Core1 стоит; снятие и регистрация обработчика USB гасят
// прерывания Core1 (PRIMASK).

// Во флеше: нужна первые секунды после подъёма; в цикле опроса остаётся
// проверка флага. Чего ждут настройки - решает класс (expected_missing);
// перезапуск отключает все устройства, и исправные тоже, поэтому класс в
// работе (in_use) его запрещает.
SOUNDSINTH_NOINLINE void retry_host_check() {
    if (s_retries >= kRetryLimit) return;
    if (platform::mono_us() - s_up_us < kRetryAfterUs) return;
    const char* missing = nullptr;
    for (const UsbModule* m : kUsbModules) {
        if (m->expected_missing != nullptr && m->expected_missing()) missing = m->name;
    }
    if (missing == nullptr) {
        s_retry_armed = false; // всё пришло: больше не смотрим
        return;
    }
    for (const UsbModule* m : kUsbModules) {
        if (m->in_use != nullptr && m->in_use()) {
            s_retry_armed = false;
            debug_logf("usb: expected %s device missing, but %s is in use - the host stack stays up\n", missing, m->name);
            return;
        }
    }
    ++s_retries;
    debug_logf("usb: expected %s device missing, restarting the host stack, attempt %u\n", missing, s_retries);
    tuh_deinit(0);
    host_init();
}

SOUNDSINTH_ALWAYS_INLINE void retry_host_if_armed() {
    if (s_retry_armed) retry_host_check();
}

// Флешка не ожила после Reset Recovery: после застрявшего перечисления
// соседнего устройства управляющие обмены хоста больше не идут, и сам стек
// из этого не выходит. Перезапуск отключает и исправные устройства, поэтому
// не больше kDiskRestartLimit раз за работу.
constexpr uint8_t kDiskRestartLimit = 2;
constexpr uint32_t kBluetoothWaitUs = 3000000;
SOUNDSINTH_NOINLINE void restart_host_for_disk() {
    static uint8_t s_disk_restarts = 0;
    static uint32_t s_bt_us        = 0; // с какого времени закрывается Bluetooth, 0 - ещё нет
    if (s_disk_restarts >= kDiskRestartLimit) {
        g_msc_restart_wanted = false;
        return;
    }
    // Адаптер с живыми соединениями после сброса шины зависает: сначала их
    // закрыть.
    const uint32_t now = platform::mono_us();
    if (s_bt_us == 0) s_bt_us = now | 1u;
    if (!platform::bt_shut_down() && now - s_bt_us < kBluetoothWaitUs) return;
    s_bt_us              = 0;
    g_msc_restart_wanted = false;
    ++s_disk_restarts;
    debug_logf("usb: disk does not answer after reset recovery, restarting the host stack, attempt %u\n", s_disk_restarts);
    tuh_deinit(0);
    host_init();
}

bool s_in_task = false; // виток идёт: ожидания внутри стека могут позвать ожидание загрузки

SOUNDSINTH_ALWAYS_INLINE void host_task_body() {
    if (!s_host_up) {
        // Стек не поднят: остаётся тик платы - сроки сброса и NMI машины,
        // перезапуск по F12 и Win+F12. Идёт витком USB и только им; долгие
        // ожидания загрузки крутят его через usb_host_task_in_wait.
        rp2350::hal::host_signals_tick();
        rp2350::remote_poll();
        return;
    }
    const uint32_t start = platform::mono_us();
    tuh_task();
    // Время после стека: отчёт, принятый внутри tuh_task, моложе start.
    if (const uint32_t now = platform::mono_us(); platform::period_elapsed(s_tick_us, now, kTickPeriodUs)) {
        modules_tick(now);
    }
    // После витка, а не до: внутри стека обмен может идти, а повтор
    // разбирает контроллер целиком.
    retry_host_if_armed();
    if (g_msc_restart_wanted) restart_host_for_disk();
    // После стека: сброс и NMI подаёт клавиатура этим же витком.
    rp2350::hal::host_signals_tick();
    // Команды порта журнала (авторежим): клавиши - тот же слой, что у USB.
    rp2350::remote_poll();
    // Виток крутит ядро шины: сколько он занял, столько шина не получала
    // кооперативного обслуживания. Прерывания при этом идут - стек собран без
    // операционной системы и ничего не маскирует.
    const uint32_t spent = platform::mono_us() - start;
    if (spent > s_task_max_us) s_task_max_us = spent;
}
} // namespace

// Отдельной функцией в SRAM: встроенный в platform::usb_host_task (во
// флеше) виток шёл бы из XIP.
SOUNDSINTH_NOINLINE void SOUNDSINTH_HOT_PATH(host_task)() {
    if (s_in_task) return;
    s_in_task = true;
    host_task_body();
    s_in_task = false;
}

// Отдать время шине. tuh_task отсюда не зовётся: его крутит сам ожидающий.
void host_yield_to_bus() {
    if (s_wait_service != nullptr) s_wait_service(s_wait_user);
}

void host_log_health() {
    debug_logf("usb: host task max %" PRIu32 " us\n", s_task_max_us);
    // Подключения корневого порта по скорости и отключения с загрузки: много
    // отключений при одном опознании - устройство пропадает с шины, иначе
    // оно на шине и молчит.
    debug_logf("usb: port connects low %" PRIu32 ", full %" PRIu32 ", disconnects %" PRIu32 " | data seq errors %" PRIu32 " | rx timeouts %" PRIu32
               " (kept %" PRIu32 ") | enum failed %" PRIu32 " (step 0x%02X), retried %" PRIu32 ", bad answers resent %" PRIu32 "\n",
               soundsinth_hcd_conn_low, soundsinth_hcd_conn_full, soundsinth_hcd_disconn, soundsinth_hcd_data_seq, soundsinth_hcd_rx_timeouts,
               soundsinth_hcd_rx_timeouts_kept, soundsinth_enum_failed, static_cast<unsigned>(soundsinth_enum_fail_stage), soundsinth_enum_retried,
               soundsinth_enum_bad);
    // Чей обмен ловит RX timeout (тип 0 control, 3 interrupt) и перечисление,
    // вставшее на одном шаге: только когда такое было за период. Раскладка
    // слов soundsinth_hcd_* - в host/soundsinth_diag.h.
    {
        static uint32_t s_rx_seen    = 0;
        static uint32_t s_stuck_seen = 0;
        if (const uint32_t rx = soundsinth_hcd_rx_timeouts; rx != s_rx_seen) {
            s_rx_seen           = rx;
            const uint32_t last = soundsinth_hcd_rx_last;
            debug_logf("usb: last rx timeout: device %u, ep %02X, type %u, state %u\n", static_cast<unsigned>(last & 0xffu),
                       static_cast<unsigned>((last >> 8) & 0xffu), static_cast<unsigned>((last >> 16) & 0xffu), static_cast<unsigned>(last >> 24));
        }
        if (const EnumStuck& e = s_enum_stuck; e.seq != s_stuck_seen) {
            s_stuck_seen = e.seq;
            debug_logf("usb: enumeration of device %u stands at step 0x%02X for %" PRIu32 " ms\n", e.daddr, e.stage, e.ms);
        }
    }
    // Управляющие обмены, оборванные сроком драйвера хоста: устройство
    // отвечало NAK дольше срока. Строка - только когда такие были; последний
    // оборванный - устройство, запрос и этап.
    if (const uint32_t cut = soundsinth_hcd_ctrl_timeouts; cut != 0) {
        const uint32_t req = soundsinth_hcd_ctrl_cut_req;
        const uint32_t val = soundsinth_hcd_ctrl_cut_value;
        debug_logf("usb: control transfers cut by deadline %" PRIu32 ", last: device %u, request %02X/%02X, wValue %04X, wIndex %04X, stage ep %02X\n", cut,
                   static_cast<unsigned>(req >> 24), static_cast<unsigned>((req >> 16) & 0xffu), static_cast<unsigned>((req >> 8) & 0xffu),
                   static_cast<unsigned>(val & 0xffffu), static_cast<unsigned>(val >> 16), static_cast<unsigned>(req & 0xffu));
    }
    if (const uint32_t n = soundsinth_tu_asserts; n != 0) {
        debug_logf("usb: stack asserts %" PRIu32 ", last returns to %08" PRIX32 "\n", n, soundsinth_tu_assert_pc);
    }
    {
        static uint32_t s_seq_printed = 0;
        const uint32_t n              = soundsinth_hcd_data_seq;
        for (; s_seq_printed < n && s_seq_printed < SOUNDSINTH_DATA_SEQ_KEEP; ++s_seq_printed) {
            const soundsinth_data_seq_t& e = soundsinth_data_seq_log[s_seq_printed];
            debug_logf("usb: data seq %" PRIu32 ": ints %08" PRIX32 ", buf status %08" PRIX32 ", epx buf %08" PRIX32 ", addr %08" PRIX32 ", epx %08" PRIX32
                       ", len %08" PRIX32 "\n",
                       s_seq_printed + 1, e.ints, e.buf_status, e.epx_buf_ctrl, e.addr_ctrl, e.epx, e.len);
        }
    }
    for (const UsbModule* m : kUsbModules) {
        if (m->log_health != nullptr) m->log_health();
    }
    // Печатается только когда есть что печатать: в норме сторож молчит.
    if (g_rearms != 0) {
        debug_logf("usb: watchdog re-armed transfers %" PRIu32 "\n", g_rearms);
    }
}

} // namespace rp2350::usb

// Часы стека: TinyUSB просит их у приложения, когда собран без своего
// слоя платы. По ним идут сроки управляющих обменов, отложенные вызовы и
// готовность флешки.
extern "C" uint32_t tusb_time_millis_api(void) {
    return platform::mono_ms();
}

// Пауза стека (TinyUSB её сейчас не зовёт): ожидание обслуживает шину. Счёт
// по микросекундам: по миллисекундному пауза 1 мс выходила бы от 0 до 2.
extern "C" void tusb_time_delay_ms_api(uint32_t ms) {
    const uint32_t start = platform::mono_us();
    const uint32_t need  = ms * 1000u;
    while (platform::mono_us() - start < need) {
        rp2350::usb::host_yield_to_bus();
    }
}

// Свои драйверы класса: TinyUSB пробует их раньше встроенных. Новый
// драйвер - строка массива.
namespace {
const usbh_class_driver_t kAppDrivers[] = {
    {"XBOX", rp2350::usb::xbox_init, rp2350::usb::xbox_deinit, rp2350::usb::xbox_open, rp2350::usb::xbox_set_config, rp2350::usb::xbox_xfer_cb,
     rp2350::usb::xbox_close},
    {"BT", rp2350::usb::bt_init, rp2350::usb::bt_deinit, rp2350::usb::bt_open, rp2350::usb::bt_set_config, rp2350::usb::bt_xfer_cb, rp2350::usb::bt_close},
};
} // namespace

extern "C" usbh_class_driver_t const* usbh_app_driver_get_cb(uint8_t* driver_count) {
    *driver_count = static_cast<uint8_t>(std::size(kAppDrivers));
    return kAppDrivers;
}

SOUNDSINTH_HOT_PATH_ATTR("usb_host_task")
void platform::usb_host_task() {
    rp2350::usb::host_task();
}

SOUNDSINTH_HOT_PATH_ATTR("usb_host_task_in_wait")
void platform::usb_host_task_in_wait() {
    static uint32_t s_last_us = 0;
    if (!platform::period_elapsed(s_last_us, platform::mono_us(), 1000u)) return; // виток не чаще раза в мс
    rp2350::usb::host_task();
}

void platform::usb_host_set_wait_service(util::ServiceFn fn, void* user) {
    rp2350::usb::s_wait_service = fn;
    rp2350::usb::s_wait_user    = user;
}

void platform::usb_host_expect(bool keyboard, bool medium) {
    rp2350::usb::s_expect_keyboard = keyboard;
    rp2350::usb::s_expect_medium   = medium;
}

// Концентраторы получают адреса после устройств.
uint32_t platform::usb_host_devices(UsbDevice* out, uint32_t max) {
    uint32_t n = 0;
    for (uint8_t addr = 1; addr <= CFG_TUH_DEVICE_MAX + CFG_TUH_HUB && n < max; ++addr) {
        if (!tuh_mounted(addr)) continue;
        UsbDevice d{};
        d.addr = addr;
        tuh_vid_pid_get(addr, &d.vid, &d.pid);
        const tusb_speed_t speed = tuh_speed_get(addr);
        d.speed                  = speed == TUSB_SPEED_LOW ? UsbSpeed::Low : speed == TUSB_SPEED_HIGH ? UsbSpeed::High : UsbSpeed::Full;
        for (const rp2350::usb::UsbModule* m : rp2350::usb::kUsbModules) {
            if (m->roles != nullptr) d.roles |= m->roles(addr);
        }
        if (addr > CFG_TUH_DEVICE_MAX) d.roles |= kUsbRoleHub;
        out[n++] = d;
    }
    return n;
}

// --- Обратные вызовы TinyUSB ---
//
// Зовутся из tuh_task, то есть из цикла Core1, а не из прерывания.
// Обратные вызовы - в глобальной области: TinyUSB объявляет их там, а
// определение внутри пространства стало бы другой функцией.
using namespace rp2350::usb;

extern "C" {

void tuh_mount_cb(uint8_t dev_addr) {
    s_attach_us   = platform::mono_us();
    s_settle_open = s_host_up;
    uint16_t vid  = 0;
    uint16_t pid  = 0;
    tuh_vid_pid_get(dev_addr, &vid, &pid);
    tuh_bus_info_t bus{};
    tuh_bus_info_get(dev_addr, &bus);
    debug_logf("usb: device %u attached, %04x:%04x, %s speed, hub %u port %u, t=%" PRIu32 " ms\n", dev_addr, vid, pid,
               bus.speed == TUSB_SPEED_LOW ? "low" : "full", bus.hub_addr, bus.hub_port, platform::mono_ms());
    if (soundsinth_unbound_t& u = soundsinth_unbound; u.addr == dev_addr) {
        // Интерфейс без драйвера. Шаг отказа hidh_open - только у класса 03,
        // 255 - класс не HID; байты конфигурации с этого интерфейса: по ним
        // видно, пришла ли она со сдвигом.
        // itf 255 - в конфигурации не нашлось ни одного интерфейса, байты с её начала.
        debug_logf("usb: interface %u of device %u not bound, class %02x/%02x/%02x, HID open step %u | config %u of %u B, interfaces %u, at %u\n", u.itf,
                   dev_addr, u.cls, u.sub, u.proto, u.hid_step, u.got_len, u.total_len, u.num_itf, u.offset);
        dump_descriptor(u.bytes, u.copy_len);
        u.addr = 0;
    }
}

void tuh_umount_cb(uint8_t dev_addr) {
    debug_logf("usb: device %u detached\n", dev_addr);
}

} // extern "C"
