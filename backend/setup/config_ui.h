// SPDX-License-Identifier: MIT
#pragma once

// Меню конфигуратора на плате: дерево экранов, окна выбора, правка полей.
// Рисует в сетку терминала, нажатия берёт кодами клавиш ПЗУ.
//
// Живёт только в режиме конфигуратора: память - начало арены, код - во
// флеше.

#include <cstdint>

#include "machine/config/config.h"
#include "machine/config/config_page.h"
#include "setup/pages/menu.h"
#include "setup/ui/config_term.h"
#include "setup/ui/file_dialog.h"
#include "setup/ui/tool_screen.h"
#include "setup/ui/ui_dialogs.h"

namespace setup {

// Чего меню хочет от платы: клавишу USB для привязки.
struct ConfigUiHost {
    void (*capture_arm)();
    void (*capture_cancel)();
    bool (*capture_take)(uint8_t& code);
};

enum class ConfigUiExit : uint8_t { None, Discard, Save };

class ConfigUi {
public:
    // saved - настройки из флеша (по ним помечаются изменённые), tools -
    // экран инструментов в странице (его пишет служба инструментов),
    // nullptr - инструментов нет.
    void start(const machine::config::Settings& saved, const ConfigUiHost& host, ui::ToolArea* tools);
    // Код клавиши ПЗУ: 8..11 стрелки, 12 забой, 13 ввод, 27 ESC, знаки.
    void key(uint8_t k);
    // Без нажатий: захват клавиши USB, закрытие экрана инструмента платой,
    // просьба инструмента о диалоге файла.
    void poll();
    // Меняется, когда меняется экран: кадр стоит рисовать заново.
    uint32_t stamp() const;
    void render(ui::TermGrid& g) const;
    ConfigUiExit exit() const { return exit_; }
    // Черновик приведённым settings_clamp: его показывает меню и пишет SAVE.
    const machine::config::Settings& draft() const { return shown_; }

private:
    // Окна правят поля через set_value и set_text и читают черновик.
    friend class ui::ListDialog;
    friend class ui::NumberDialog;
    friend class ui::TextDialog;
    friend class ui::KeyDialog;

    static constexpr uint32_t kDepthMax = 4;
    bool divmmc_rom_                    = false; // ПЗУ DivMMC во флеше годно, считается в start
    uint64_t active_mask_               = 0;     // settings_active_mask(shown_), при каждой смене shown_
    uint8_t fields_[pages::kMenuItemsMax];       // номера полей пунктов menu_, ставит open_menu

    void open_menu(uint8_t m);
    void first_sel();
    void move_cursor(int step, int from);
    // Список не влез - окно за курсором (top_).
    void follow();
    uint32_t list_rows() const;
    void activate();
    void go_back();
    void edit_field(uint8_t f);
    void set_value(uint8_t f, uint8_t v);
    // shown_ - draft_ после settings_clamp.
    void reclamp();
    void set_text(uint8_t f, const char* s);

    bool active(uint8_t f) const;
    bool changed(uint8_t f) const;

    void render_title(ui::Pen& p) const;
    void render_item(ui::Pen& p, uint32_t i, uint32_t y) const;

    machine::config::Settings saved_;
    machine::config::Settings draft_; // выбор человека
    machine::config::Settings shown_; // draft_ после settings_clamp
    ConfigUiHost host_{};
    ConfigUiExit exit_   = ConfigUiExit::None;
    ui::ToolArea* tools_ = nullptr;
    uint32_t changes_    = 0;

    uint8_t depth_ = 0;
    uint8_t st_menu_[kDepthMax]{};
    uint8_t st_cursor_[kDepthMax]{};
    uint8_t menu_   = 0;
    uint8_t cursor_ = 0;
    uint8_t col_    = 0;
    uint8_t top_    = 0; // первый показанный пункт, когда список не влез

    // Окна по одному каждого вида; открытое - dlg_, nullptr - нет.
    ui::UiDialog* dlg_ = nullptr;
    ui::ListDialog list_;
    ui::NumberDialog number_;
    ui::TextDialog text_;
    ui::KeyDialog key_;
    ui::ToolDialog tool_;
    ui::FileDialog file_;
    bool file_for_tool_ = false; // file_ открыт по просьбе инструмента
};

} // namespace setup
