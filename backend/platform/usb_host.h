// SPDX-License-Identifier: MIT
#pragma once

// USB-хост глазами цикла Core1. Реализует порт: на плате встроенный
// контроллер RP2350, на ПК пусто.
//
// Виток стека зовётся из того же цикла, что и обслуживание шины, потому
// что другого планировщика на этом ядре нет. Долгих операций внутри нет:
// стек разбирает то, что уже пришло, и возвращается.

#include <cstdint>

#include "util/service.h"

namespace platform {

void usb_host_task();

// Виток из долгих ожиданий загрузки (окна с машины, сэмплы банка с карты):
// не чаще раза в миллисекунду и не изнутри самого витка. Без него стек
// стоит, пока грузится сэмпл (секунды): клавиатура теряет нажатия и
// отпускания, сброс и F12 с неё не работают.
void usb_host_task_in_wait();

// Чем занять ожидание обмена с флешкой. Стек асинхронный, а носитель
// читается вызовом, который возвращается с данными: ожидание крутит виток
// стека и зовёт это. Без него шина замирает на каждом секторе.
void usb_host_set_wait_service(util::ServiceFn fn, void* user);

// Чего ждут настройки: клавиатуры на шине машины и флешки как носителя.
// Ставит применение настроек до подъёма хоста. Клавиатура без флага
// берётся только ради сигнальных клавиш (Win+F12); не пришедшее ожидаемое
// устройство - повод перезапустить стек.
void usb_host_expect(bool keyboard, bool medium);

// Подключённое устройство для экрана сведений: роли - биты kUsbRole*.
inline constexpr uint8_t kUsbRoleKeyboard = 1u << 0;
inline constexpr uint8_t kUsbRoleMouse    = 1u << 1;
inline constexpr uint8_t kUsbRoleGamepad  = 1u << 2;
inline constexpr uint8_t kUsbRoleDisk     = 1u << 3;
inline constexpr uint8_t kUsbRoleHub      = 1u << 4;
enum class UsbSpeed : uint8_t { Full, Low, High, Count };

// Имена роли (один бит kUsbRole*, 0 - не взят) и скорости: одни и те же
// слова на экранах конфигуратора и в файле проверки.
inline const char* usb_role_name(uint8_t role) {
    switch (role) {
        case kUsbRoleKeyboard:
            return "KEYBOARD";
        case kUsbRoleMouse:
            return "MOUSE";
        case kUsbRoleGamepad:
            return "GAMEPAD";
        case kUsbRoleDisk:
            return "DISK";
        case kUsbRoleHub:
            return "HUB";
        default:
            return "NONE";
    }
}
inline const char* usb_speed_name(UsbSpeed speed) {
    switch (speed) {
        case UsbSpeed::Low:
            return "LOW";
        case UsbSpeed::High:
            return "HIGH";
        default:
            return "FULL";
    }
}

struct UsbDevice {
    uint8_t addr;
    UsbSpeed speed;
    uint16_t vid;
    uint16_t pid;
    uint8_t roles;
};

// Сколько устройств записано в out, не больше max. Только с Core1.
uint32_t usb_host_devices(UsbDevice* out, uint32_t max);

// Интерфейс HID для утилиты проверки: что прислало устройство и что из
// этого взяла плата. Дескриптор и отчёт хранятся началом.
inline constexpr uint16_t kUsbHidDescKeep  = 256;
inline constexpr uint8_t kUsbHidReportKeep = 16;
struct UsbHidItf {
    uint8_t addr;
    uint8_t idx;
    uint8_t role;         // kUsbRole* того, чем взят; 0 - не взят
    uint8_t itf_protocol; // протокол интерфейса: 0 нет, 1 клавиатура, 2 мышь
    bool boot;            // работает в загрузочном протоколе
    uint16_t vid;
    uint16_t pid;
    uint16_t top_page; // верхняя коллекция дескриптора
    uint16_t top_usage;
    uint16_t need;     // длина отчёта по дескриптору
    uint16_t desc_len; // полная; хранится не больше kUsbHidDescKeep
    const uint8_t* desc;
    uint16_t last_len; // полная длина последнего отчёта
    const uint8_t* last;
    uint32_t reports;
};

// Подключённые интерфейсы HID, не больше max. Только с Core1.
uint32_t usb_host_hid(UsbHidItf* out, uint32_t max);

// Геймпад HID или Xbox для редактора профилей, только в setup и с Core1.
// present и pressed - биты кнопок и осей (PadControls); serial_crc - CRC32
// серийного номера, 0 - не прочитан или нет; kind - devices::hid::PadKind.
struct UsbPad {
    uint16_t vid;
    uint16_t pid;
    uint32_t serial_crc;
    uint64_t present;
    uint64_t pressed;
    uint8_t kind;
};
uint32_t usb_host_pads(UsbPad* out, uint32_t max);

} // namespace platform
