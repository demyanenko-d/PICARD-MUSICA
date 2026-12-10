// SPDX-License-Identifier: MIT
#pragma once

// Утилита раздела TOOLS на Core1: экран, нажатия, работа шагами.
//
// tools_serve ведёт открытый экран: open - на открытии, key - на нажатии
// (Del - общее "назад", если утилита не берёт все клавиши), step - на
// каждом проходе цикла, redraw - раз в redraw_ms, stop - на закрытии.

#include <cstdint>

#include "devices/hal/media.h"
#include "devices/storage/fatfs.h"

#include "setup/ui/tool_screen.h"

namespace setup::tools {

// Ход долгой работы на экран - не чаще.
inline constexpr uint32_t kToolRedrawMs = 200;
// Секторов в пачке чтения теста частоты; тест карты читает в тот же буфер.
inline constexpr uint32_t kToolRunSectors = 8;
// Устройств USB на экране и в файле: по две строки на устройство.
inline constexpr uint32_t kUsbShownMax = 7;

// Буферы, общие для утилит: открыта одна.
struct ToolBufs {
    uint8_t buf[1024]; // две копии сектора FAT
    uint8_t sector[devices::hal::kSectorBytes];
    uint8_t run[kToolRunSectors * devices::hal::kSectorBytes];
    FATFS fs;     // том карты, если его ещё никто не держит
    FATFS usb_fs; // том флешки - так же
    FIL file;
};

class Tool {
public:
    // Экран открыт: нарисовать с нуля.
    virtual void open(ui::ToolScreen& scr) = 0;
    virtual void key(ui::ToolScreen&, uint8_t) {}
    virtual void step(ui::ToolScreen&) {}
    // true - экран изменился.
    virtual bool redraw(ui::ToolScreen&) { return false; }
    // Закрытие или уход экрана на другое ядро: остановить без отрисовки.
    virtual void stop() {}
    virtual uint32_t redraw_ms() const { return 0; }
    virtual bool all_keys() const { return false; }

protected:
    ~Tool() = default;
};

} // namespace setup::tools