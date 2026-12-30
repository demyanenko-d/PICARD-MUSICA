// SPDX-License-Identifier: MIT
#pragma once

// Экран BLUETOOTH: сопряжённые устройства и пункт поиска; экран поиска;
// окно устройства - сведения и "подключить", "отключить", "забыть"; окно хода
// подключения с кодом для клавиатуры; окно SETUP F1-F12 - верхний ряд.

#include <cstdint>

#include "platform/bluetooth.h"

#include "setup/tools/tool.h"

namespace setup::tools {

// Строка списка: вид, имя (без имени - адрес), связь, уровень или "ON".
inline constexpr uint32_t kBtListLine = 3;
inline constexpr uint32_t kBtListRows = ui::kToolBodyLines - kBtListLine;
void bt_device_line(char* out, uint32_t cap, const platform::BtDevice& d, bool connected = false);
void bt_adapter_lines(ui::ToolScreen& scr, const platform::BtAdapter& a);
// Окно устройства: имя, сведения и пункты; saved - сопряжённое.
enum class BtItem : uint8_t { Connect, Disconnect, FKeys, Forget, Back };
struct BtItems {
    BtItem item[4];
    uint8_t count;
};
BtItems bt_dialog_items(platform::BtKind kind, bool saved, bool connected);
void bt_dialog(ui::ToolScreen& scr, const platform::BtDevice& d, bool saved, bool connected, uint8_t sel);
void bt_fkeys_window(ui::ToolScreen& scr, const platform::BtDevice& d, const platform::BtFKeys& f);
void bt_progress(ui::ToolScreen& scr, const platform::BtDevice& d, const platform::BtAttempt& a);

class BtTool final : public Tool {
public:
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;
    void stop() override;
    // Забой - шаг назад из окна и поиска.
    bool all_keys() const override { return true; }

private:
    enum class View : uint8_t { Saved, Search };
    enum class Window : uint8_t { None, Device, Progress, FKeys };

    bool saved_at(uint32_t row, uint8_t& slot, platform::BtSaved& s) const;
    uint32_t saved_count() const;
    bool shown(uint32_t i, platform::BtDevice& d) const;
    void list_key(uint8_t k);
    void window_key(uint8_t k);
    void fkeys_key(uint8_t k);
    void act(BtItem item);
    void changed();
    void start_search();
    void draw(ui::ToolScreen& scr);
    void draw_saved(ui::ToolScreen& scr, const platform::BtAdapter& a);
    void draw_search(ui::ToolScreen& scr, const platform::BtAdapter& a);

    platform::BtDevice device_{}; // устройство окна
    uint32_t drawn_ms_ = 0;
    uint32_t found_ms_ = 0; // начало поиска
    View view_         = View::Saved;
    Window window_     = Window::None;
    uint8_t slot_      = 0; // окно: место сопряжённого или номер найденного
    uint8_t item_      = 0; // пункт окна
    uint8_t row_       = 0; // строка сопряжённых, последняя - поиск
    uint8_t sel_       = 0; // номер найденного, не строки: появление новых курсор не сдвигает
    uint8_t top_       = 0;
    bool all_          = false; // показывать и то, что не для ввода
    bool dirty_        = false; // список сопряжённых не во флеше
    uint32_t seen_     = 0;     // отметка показанного: состояние и соединения
};

} // namespace setup::tools
