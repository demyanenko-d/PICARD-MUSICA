// SPDX-License-Identifier: MIT
#pragma once

// Экран GAMEPAD PROFILES: системная кнопка, модификатор, сочетания и три
// профиля каждого геймпада. Правится копия записи геймпадов (PadStore) в
// памяти инструментов; во флеш она уходит общим SAVE конфигуратора.

#include <cstdint>

#include "devices/hid/pad_file.h"
#include "devices/hid/pad_layouts.h"
#include "devices/hid/pad_profile.h"

#include "setup/ui/tool_screen.h"
#include "setup/tools/tool.h"

namespace setup::tools {

// Геймпад на шине глазами редактора.
struct PadLive {
    uint16_t vid;
    uint16_t pid;
    uint32_t serial_crc;
    devices::hid::PadControls present;
    devices::hid::PadControls pressed;
    devices::hid::PadKind kind;
};

inline constexpr uint32_t kPadLiveMax = 4;

class PadEditor {
public:
    // store - копия записи, правится на месте; saved - запись во флеше
    // длиной saved_bytes, nullptr - её там нет. file - буфер файла профиля
    // (kPadFileBytes) для диалога файла меню.
    void open(devices::hid::PadStore* store, const uint8_t* saved, uint32_t saved_bytes, uint8_t* file);
    // Нажатие экрана. true - запись изменилась.
    bool key(uint8_t k, const PadLive* live, uint32_t n);
    // Просьба о диалоге файла после нажатия: в kind вид геймпада и номер
    // профиля; None - просьбы нет. Берётся один раз.
    ui::ToolFile file_request(uint8_t& kind);
    // Диалог закрыт: ok - файл записан или прочитан в буфер. true - запись
    // изменилась (загружен профиль).
    bool file_done(bool ok, const PadLive* live, uint32_t n);
    // Опрос геймпада: курсор на нажатый орган или назначение кнопки геймпада.
    // true - перерисовать.
    bool watch(const PadLive* live, uint32_t n);
    // ESC принадлежит редактору, а не закрытию экрана.
    bool holds_esc() const { return view_ != View::Menu || wait_ != Wait::None; }
    // Выбран BACK в меню: экран закрыть.
    bool closed() const { return close_; }
    // Правка не во флеше.
    bool dirty() const;
    void render(ui::ToolScreen& scr, const PadLive* live, uint32_t n) const;

    // Строки профиля: код строки - орган, kRowGroup + группа, kRowSpeed,
    // kRowBack, kRowBlank или действие с профилем (kRowSave, kRowLoad,
    // kRowPreset). Строка группы - и шапка колонок. Ячейка - орган, с
    // kRowShift - его слой модификатора.
    static constexpr uint8_t kRowShift  = 0x80;
    static constexpr uint8_t kRowGroup  = 0xf0;
    static constexpr uint8_t kRowSave   = 0xf8;
    static constexpr uint8_t kRowLoad   = 0xf9;
    static constexpr uint8_t kRowPreset = 0xfa;
    static constexpr uint8_t kRowBlank  = 0xfd;
    static constexpr uint8_t kRowBack   = 0xfe;
    static constexpr uint8_t kRowSpeed  = 0xff;
    static constexpr uint32_t kMaxRows  = 7 + 8 + devices::hid::kPadControls;

private:
    enum class View : uint8_t { Menu, Controls, Combos };
    enum class Wait : uint8_t { None, Dialog, Button }; // диалог события, кнопка геймпада

    // Поля диалога сверху вниз.
    enum Field : uint8_t { FieldType, FieldEvent, FieldKey1, FieldKey2, FieldModifier, FieldApply, FieldCancel, kFields };
    struct Dialog {
        uint8_t code; // строка, с которой открыт
        uint8_t type;
        uint8_t event;
        uint8_t t[devices::hid::kPadTargets];
        bool shift;
        uint8_t field;
    };

    devices::hid::PadStore* store_          = nullptr;
    uint8_t* file_                          = nullptr;
    ui::ToolFile file_op_                   = ui::ToolFile::None; // просьба или ждущий диалог
    bool file_asked_                        = false;              // просьба уже взята
    uint8_t file_kind_                      = 0;                  // вид геймпада и номер профиля просьбы
    const char* note_                       = nullptr;            // итог файла или пресета профиля
    const uint8_t* saved_                   = nullptr;
    uint32_t saved_bytes_                   = 0;
    View view_                              = View::Menu;
    Wait wait_                              = Wait::None;
    uint8_t pad_                            = 0; // номер в списке живых
    uint8_t menu_                           = 1; // строка меню, 0 - BACK
    bool close_                             = false;
    uint8_t profile_                        = 0;
    uint8_t row_                            = 0; // строка профиля или сочетание
    uint8_t col_                            = 0; // колонка профиля: 1 - с модификатором
    uint8_t top_                            = 0; // первая показанная строка
    Dialog dlg_                             = {};
    devices::hid::PadControls last_pressed_ = 0; // нажатые не в покое
    devices::hid::PadControls resting_      = 0; // нажатые при появлении геймпада
    uint8_t held_                           = 0; // орган-кандидат + 1, 0 - нет
    uint8_t flash_                          = 0; // опросов подсветки назначенной строки
    uint8_t flash_row_                      = 0;
    uint16_t last_vid_                      = 0;
    uint16_t last_pid_                      = 0;
    uint32_t last_crc_                      = 0;

    int find(const PadLive& p) const;
    uint8_t own(const PadLive& p);
    const devices::hid::PadProfile& shown(const PadLive& p) const;
    devices::hid::PadSystem shown_system(const PadLive& p) const;
    uint8_t shown_modifier(const PadLive& p) const;
    void one_of(const PadLive& p, devices::hid::PadOne& o) const;
    void one_apply(const PadLive& p, const devices::hid::PadOne& o);
    bool profile_action(const PadLive& p, uint8_t code);
    uint32_t rows(const PadLive& p, uint8_t* out) const;
    const uint8_t* targets(const PadLive& p, uint8_t code) const;
    uint8_t* targets_mut(const PadLive& p, uint8_t code);
    bool locked(const PadLive& p, uint8_t code) const;
    void go_to(const uint8_t* r, uint32_t n, uint8_t code);
    void scroll_to_row(uint32_t n);
    void flash(uint8_t row);
    bool capture(const PadLive& p, uint8_t control);
    bool field_shown(const PadLive& p, uint8_t f) const;
    bool field_selectable(const PadLive& p, uint8_t f) const;
    uint8_t dialog_target() const;
    bool apply(const PadLive& p);
    bool menu_key(const PadLive& p, uint8_t k, uint32_t n);
    bool controls_key(const PadLive& p, uint8_t k);
    bool dialog_key(const PadLive& p, uint8_t k);
    bool combos_key(const PadLive& p, uint8_t k);
    void render_menu(ui::ToolScreen& scr, const PadLive& p, uint32_t n) const;
    void render_controls(ui::ToolScreen& scr, const PadLive& p) const;
    void render_dialog(ui::ToolScreen& scr, const PadLive& p) const;
    void render_combos(ui::ToolScreen& scr, const PadLive& p) const;
    void render_saved(ui::ToolScreen& scr, const char* idle) const;
};

// Имя цели, до 6 знаков; "-" - пусто.
const char* pad_target_name(uint8_t target);

// Экран редактора геймпадов.
class PadsTool final : public Tool {
public:
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;
    bool all_keys() const override { return true; }

private:
    uint32_t live();
    void show(ui::ToolScreen& scr, uint32_t n);

    devices::hid::PadStore pads_{};
    uint8_t file_[devices::hid::kPadFileBytes]{};
    bool pads_ready_ = false;
    PadEditor editor_;
    PadLive live_[kPadLiveMax]{};
    uint32_t drawn_ms_ = 0;
};

} // namespace setup::tools