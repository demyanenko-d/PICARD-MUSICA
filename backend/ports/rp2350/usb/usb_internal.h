// SPDX-License-Identifier: MIT
#pragma once

// Общее между файлами хоста USB. Только Core1, как и весь хост.

#include <cstddef>
#include <cstdint>

#include "devices/hid/report_map.h"

#include "usb/usb_host.h"

namespace rp2350::usb {

// Устройства HID по ролям и отчёты. Пульт Xbox считается
// геймпадом: порт джойстика снимается с последним геймпадом любого рода.
struct HidStats {
    uint8_t by_role[4];   // по индексу HidRole; None не считается
    uint32_t reports;     // принятых отчётов, монотонно
    uint32_t pad_reports; // из них от геймпадов, включая Xbox
};
extern HidStats g_hid;

// Сколько интерфейсов держат роль. Порт устройства один на роль, и снимать
// его можно только с последним: вынули одну клавиатуру - геймпад или вторая
// клавиатура обязаны работать дальше.
inline uint8_t& role_count(devices::hid::HidRole r) {
    return g_hid.by_role[static_cast<uint8_t>(r)];
}

// Заказы, восстановленные сторожами классов (HID, Xbox). В норме ноль:
// ненулевой значит, что интерфейс замолчал и его вернули.
extern uint32_t g_rearms;

// Чего ждут настройки: клавиатуру на шине и флешку-носитель.
bool keyboard_expected();
bool medium_expected();

// Байты в шестнадцатеричный вид: две цифры и пробел на байт, в конце ноль.
// Не влезающие в cap байты отбрасываются. Возвращает, сколько байт выведено.
uint16_t hex_bytes(char* out, size_t cap, const uint8_t* p, uint16_t n);
// Дескриптор в журнал, 24 байта в строку.
void dump_descriptor(const uint8_t* desc, uint16_t len);

// Класс USB для ядра стека - всё, что сверх колбэков TinyUSB: их класс
// определяет сам (слабые имена стека). Поле nullptr - не нужно.
//
// stack_up зовётся и при повторном подъёме после tuh_deinit: отдельного
// "стек снят" модулю не нужно.
struct UsbModule {
    const char* name;               // для журнала
    bool (*stack_up)();             // перед подъёмом стека; false - стек не поднимать
    void (*tick)(uint32_t now_us);  // раз в 2 мс из витка, во флеше
    uint8_t (*roles)(uint8_t addr); // биты platform::kUsbRole* устройства
    bool (*expected_missing)();     // настройка ждёт устройство, а его нет
    bool (*in_use)();               // перезапуск стека порвал бы работу класса
    void (*log_health)();           // строки журнала из задачи логгера
};
extern const UsbModule kHidModule;
extern const UsbModule kPadModule;
extern const UsbModule kXboxModule;
extern const UsbModule kBtModule;
extern const UsbModule kMscModule;

// --- Устройства ввода Bluetooth: тот же путь, что у HID по USB ---

inline constexpr uint8_t kHidRemotes = 4; // соединений
// proto - вид как у интерфейса HID (HID_ITF_PROTOCOL_*). Дескриптор живёт до возврата. false - устройство не взято.
// Устройство подключается заново, со сбросом порта. Только из витка стека.
void usb_reattach(uint8_t addr);

bool hid_remote_open(uint8_t link, uint8_t proto, uint16_t vid, uint16_t pid, const uint8_t* desc, uint16_t len);
void hid_remote_report(uint8_t link, const uint8_t* report, uint16_t len);
void hid_remote_close(uint8_t link);
const devices::hid::ReportMap& hid_remote_map(uint8_t link);

// --- Пульт: общее у геймпада HID и Xbox ---

// Слот, профили и серийный номер геймпаду устройства; kPadNoSlot - третий
// геймпад, он не работает, но роль держит. xbox - геймпад драйвера Xbox, его
// вид не по VID:PID. Обе ведут счёт роли Gamepad; pad_drop снимает порт
// джойстика с последним геймпадом.
uint8_t pad_take(uint8_t dev_addr, uint16_t vid, uint16_t pid, bool xbox = false);
void pad_drop(uint8_t slot);
// Отчёт геймпада в слоте - на порт джойстика и редактору профилей; считается
// в g_hid.pad_reports.
void pad_report(uint8_t slot, const devices::hid::ReportMap& map, const uint8_t* report, uint16_t len);
// Органы карты геймпада - редактору профилей.
void pad_diag_open(uint8_t slot, uint16_t vid, uint16_t pid, const devices::hid::ReportMap& map);
// Блок редактора в начале блока копий HID.
inline constexpr uint32_t kPadDiagBytes = 64; // sizeof проверяется в usb_pad.cpp
void pad_diag_attach(void* mem);

} // namespace rp2350::usb
