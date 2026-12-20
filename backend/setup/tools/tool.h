// SPDX-License-Identifier: MIT
#pragma once

// Утилита раздела TOOLS на Core1: экран, нажатия, работа шагами.
//
// tools_serve ведёт открытый экран: open - на открытии, key - на нажатии
// (Del - общее "назад", если утилита не берёт все клавиши), step - на
// каждом проходе цикла, stop - на закрытии. Частоту перерисовки утилита
// держит сама через tool_due.

#include <cstdint>

#include "platform/mono_time.h"

#include "devices/hal/media.h"
#include "devices/storage/fatfs.h"

#include "setup/ui/tool_screen.h"

namespace setup::tools {

// Ход долгой работы на экран - не чаще.
inline constexpr uint32_t kToolRedrawMs = 200;

// Срок перерисовки: true, если с прошлой (at) прошло ms или force; тогда at
// - нынешнее время.
inline bool tool_due(uint32_t& at, uint32_t ms, bool force = false) {
    const uint32_t now = platform::mono_ms();
    if (!force && now - at < ms) return false;
    at = now;
    return true;
}
// Секторов в пачке чтения теста частоты; тест карты читает в тот же буфер.
inline constexpr uint32_t kToolRunSectors = 8;
// Устройств USB на экране и в файле: по две строки на устройство.
inline constexpr uint32_t kUsbShownMax = 7;

// Буферы, общие для утилит: открыта одна.
struct ToolBufs {
    uint8_t buf[2u * devices::hal::kSectorBytes]; // две копии сектора FAT
    uint8_t sector[devices::hal::kSectorBytes];
    uint8_t run[kToolRunSectors * devices::hal::kSectorBytes]; // и две копии пачки FAT CHECK DISK
    FATFS fs;                                                  // том карты, если его ещё никто не держит
    FATFS usb_fs;                                              // том флешки - так же
    FIL file;
};

class Tool {
public:
    // Экран открыт: нарисовать с нуля.
    virtual void open(ui::ToolScreen& scr) = 0;
    virtual void key(ui::ToolScreen&, uint8_t) {}
    virtual void step(ui::ToolScreen&) {}
    // Закрытие или уход экрана на другое ядро: остановить без отрисовки.
    virtual void stop() {}
    virtual bool all_keys() const { return false; }

protected:
    ~Tool() = default;
};

} // namespace setup::tools