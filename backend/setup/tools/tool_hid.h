// SPDX-License-Identifier: MIT
#pragma once

// Экран TOOLS проверки USB HID. Что прислал каждый интерфейс и как он
// разобран: роль, протокол, расшифровка последнего отчёта по той же карте,
// что у устройства. По Enter - файл на карту: дескрипторы байтами, карта
// полей, последний отчёт. Журнала с UART у пользователя может не быть, а
// файл переносится на карте.

#include "platform/usb_host.h"

#include "devices/hid/report_map.h"

#include "setup/tools/tool.h"
#include "setup/tools/tools_view.h"

namespace setup::tools {

class HidTool final : public Tool {
public:
    explicit HidTool(ToolBufs& b) : b_(b) {}
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;

private:
    // Экран заново.
    void draw(ui::ToolScreen& scr);
    // Экран заново, если с прошлого кадра пришли отчёты или сменилось число
    // интерфейсов; false - экран прежний.
    bool redraw_if_new(ui::ToolScreen& scr);
    bool save();
    void line(FIL& f, bool& ok, const char* fmt, ...);
    void hex(FIL& f, bool& ok, const char* head, const uint8_t* p, uint32_t n);
    void map_lines(FIL& f, bool& ok, const devices::hid::ReportMap& map);

    ToolBufs& b_;
    HidView view_{};
    uint32_t drawn_ms_ = 0;
    uint32_t seen_     = 0; // сумма отчётов прошлой отрисовки
    char line_[160];
    // Снимок интерфейсов для файла.
    platform::UsbHidItf itf_[kHidRows];
};

} // namespace setup::tools