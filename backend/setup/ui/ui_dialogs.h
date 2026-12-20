// SPDX-License-Identifier: MIT
#pragma once

// Окна меню конфигуратора поверх списка: выбор из списка, число, строка,
// клавиша USB, экран инструмента. ConfigUi держит по одному окну каждого
// вида и указатель на открытое.

#include <cstdint>

#include "setup/ui/term_draw.h"
#include "setup/ui/tool_screen.h"

namespace setup {
class ConfigUi;
}

namespace setup::ui {

// Окно.
constexpr uint32_t kDlgWidthMax = kInner - 2;
constexpr uint32_t kDlgListRows = 7; // окно списка: 5 вариантов и две метки "---" или до 7 без меток
constexpr uint32_t kTextView    = kDlgWidthMax - 4;
constexpr uint32_t kDlgToolRows = kToolBodyLines - kDlgBody - 1u; // тело окна инструмента

class UiDialog {
public:
    // Нажатие; true - окно закрыто.
    virtual bool key(ConfigUi& ui, uint8_t k) = 0;
    // Обслуживание без нажатий; true - окно закрыто.
    virtual bool poll(ConfigUi&) { return false; }
    // Окно поверх меню; возврат - нижняя строка экрана.
    virtual const char* render(const ConfigUi& ui, Pen& p, const char* label) const = 0;
    // Окно занимает весь экран под заголовком вместо списка.
    virtual bool full_screen() const { return false; }
    // Заголовок окна на весь экран в out (cap байт); false - имя пункта.
    virtual bool title(char*, uint32_t) const { return false; }

protected:
    ~UiDialog() = default;
};

// Выбор из списка вариантов перечисления.
class ListDialog final : public UiDialog {
public:
    void open(const ConfigUi& ui, uint8_t f);
    bool key(ConfigUi& ui, uint8_t k) override;
    const char* render(const ConfigUi& ui, Pen& p, const char* label) const override;

private:
    const char* option(uint32_t n) const;

    uint8_t field_   = 0;
    uint8_t count_   = 0;
    uint8_t sel_     = 0;
    uint8_t top_     = 0;
    bool divmmc_rom_ = false; // из ConfigUi при открытии
};

// Число: стрелки влево и вправо по одному, вверх и вниз по десять.
class NumberDialog final : public UiDialog {
public:
    void open(uint8_t f, uint8_t v) {
        field_ = f;
        value_ = v;
    }
    bool key(ConfigUi& ui, uint8_t k) override;
    const char* render(const ConfigUi& ui, Pen& p, const char* label) const override;

private:
    uint8_t field_ = 0;
    uint8_t value_ = 0;
};

// Строка: видна целиком, и секрет тоже; длинная - хвостом.
class TextDialog final : public UiDialog {
public:
    static constexpr uint32_t kTextMax = 64;
    void open(uint8_t f, const char* t);
    bool key(ConfigUi& ui, uint8_t k) override;
    const char* render(const ConfigUi& ui, Pen& p, const char* label) const override;

private:
    char text_[kTextMax + 1]{};
    uint8_t len_   = 0;
    uint8_t field_ = 0;
};

// Клавиша USB для привязки: ждёт захвата платы.
class KeyDialog final : public UiDialog {
public:
    // f - поле клавиши, col - колонка таблицы (KEY 1 или KEY 2).
    void open(uint8_t f, uint8_t col) {
        field_ = f;
        col_   = col;
    }
    bool key(ConfigUi& ui, uint8_t k) override;
    bool poll(ConfigUi& ui) override;
    const char* render(const ConfigUi& ui, Pen& p, const char* label) const override;

private:
    uint8_t field_ = 0;
    uint8_t col_   = 0;
};

// Экран инструмента: текст пишет служба инструментов (ToolArea), нажатия
// уходят ей кольцом.
class ToolDialog final : public UiDialog {
public:
    void open(ToolArea* a, uint8_t tool);
    bool key(ConfigUi& ui, uint8_t k) override;
    bool poll(ConfigUi& ui) override;
    const char* render(const ConfigUi& ui, Pen& p, const char* label) const override;
    bool full_screen() const override { return true; }
    bool title(char* out, uint32_t cap) const override;
    // Меняется с экраном инструмента.
    uint32_t stamp() const;
    // Инструмент просит диалог файла; file_done - диалог закрыт.
    ToolFile file_asked() const;
    uint8_t file_kind() const;
    void file_done(bool ok);

private:
    void send(uint8_t k);

    ToolArea* area_ = nullptr;
};

} // namespace setup::ui