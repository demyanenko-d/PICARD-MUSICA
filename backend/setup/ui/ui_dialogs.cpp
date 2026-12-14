// SPDX-License-Identifier: MIT
#include "setup/ui/ui_dialogs.h"

#include <atomic>
#include <cstring>

#include "player/config/config_fields.h"

#include "setup/config_ui.h"

namespace setup::ui {

namespace {

const char kFootDlg[]  = "\x18\x19-MOVE  ENTER-OK  ESC-CANCEL";
const char kFootNum[]  = "\x1b\x1a\x18\x19-CHANGE ENTER-OK ESC-CANCEL";
const char kFootText[] = "TYPE  ENTER-OK  ESC-CANCEL";
const char kFootKey[]  = "PRESS A KEY ON USB  ESC-CANCEL";

// Выбранная строка окна: полоса и стрелки по краям.
void mark_row(Pen& p, const Box& b, uint32_t y) {
    p.attr_run(b.x + 1u, y, b.w - 2u, kAttrCell);
    p.attr = kAttrArrow;
    p.at(b.x + 1u, y);
    p.putc(kChSelLeft);
    p.at(b.x + b.w - 2u, y);
    p.putc(kChSelRight);
}

} // namespace

// --- Список ---

void ListDialog::open(const ConfigUi& ui, uint8_t f) {
    field_                            = f;
    sel_                              = 0;
    const player::config::NameTable t = player::config::names_of(player::config::config_field_info(f).kind);
    const uint8_t v                   = player::config::config_field_value(ui.shown_, f);
    count_                            = static_cast<uint8_t>(t.count);
    for (uint32_t n = 0; n < t.count; ++n) {
        if (t.items[n].value == v) sel_ = static_cast<uint8_t>(n);
    }
    top_ = 0;
    (void)list_window(count_, kDlgListRows, sel_, top_);
}

const char* ListDialog::option(uint32_t n) const {
    return player::config::config_choice_name(player::config::config_field_info(field_).kind, n);
}

bool ListDialog::key(ConfigUi& ui, uint8_t k) {
    if (k == kToolKeyUp && sel_ > 0) {
        --sel_;
    } else if (k == kToolKeyDown && sel_ + 1u < count_) {
        ++sel_;
    } else if ((k == kToolKeyLeft || k == kToolKeyRight) && count_ != 0) {
        // В начало и в конец списка.
        sel_ = k == kToolKeyLeft ? 0u : static_cast<uint8_t>(count_ - 1u);
    } else if (k == kToolKeyEnter || k == kToolKeySpace) {
        const player::config::Kind kind   = player::config::config_field_info(field_).kind;
        const player::config::NameTable t = player::config::names_of(kind);
        if (t.items == nullptr || sel_ >= t.count) return true;
        // Недоступный вариант не выбирается, окно остаётся.
        if (!player::config::config_choice_allowed(kind, t.items[sel_].value)) return false;
        ui.set_value(field_, t.items[sel_].value);
        return true;
    } else if (k == kToolKeyEsc || k == kToolKeyDel) {
        return true;
    }
    (void)list_window(count_, kDlgListRows, sel_, top_);
    return false;
}

const char* ListDialog::render(const ConfigUi&, Pen& p, const char* label) const {
    uint32_t w = len_of(label) + 2u;
    for (uint32_t n = 0; n < count_; ++n) {
        if (len_of(option(n)) > w) w = len_of(option(n));
    }
    w += 4u;
    if (w > kDlgWidthMax) w = kDlgWidthMax;
    uint8_t top        = top_;
    const uint32_t vis = list_window(count_, kDlgListRows, sel_, top);
    const uint32_t ind = count_ != vis ? 1u : 0u;
    Box b;
    b.place(w, 2u * ind + vis + kDlgBody + 1u);
    b.draw(p, label);
    const uint32_t y0 = b.y + kDlgBody + ind;
    p.attr            = kAttrDialog;
    for (uint32_t r = 0; r < vis; ++r) {
        p.at(b.x + 1u, y0 + r);
        p.putc(' ');
        p.puts_pad(option(top_ + r), b.w - 3u);
    }
    if (ind != 0) {
        // Выше есть ещё - черта над списком, ниже - под ним.
        const bool more[2]     = {top != 0, top + vis < count_};
        const uint32_t rows[2] = {y0 - 1u, y0 + vis};
        char mark[kDlgWidthMax + 1];
        for (uint32_t k = 0; k < 2; ++k) {
            scroll_mark(mark, b.w - 2u, more[k]);
            mark[b.w - 2u] = 0;
            p.at(b.x + 1u, rows[k]);
            p.puts_max(mark, b.w - 2u);
        }
    }
    mark_row(p, b, y0 + sel_ - top_);
    return kFootDlg;
}

// --- Число ---

bool NumberDialog::key(ConfigUi& ui, uint8_t k) {
    const player::config::PageFieldInfo fi = player::config::config_field_info(field_);
    const uint32_t step                    = k == kToolKeyLeft || k == kToolKeyRight ? 1u : 10u;
    if (k == kToolKeyRight || k == kToolKeyUp) {
        const uint32_t v = value_ + step;
        value_           = static_cast<uint8_t>(v > 255u || v > fi.max ? fi.max : v);
    } else if (k == kToolKeyLeft || k == kToolKeyDown) {
        value_ = static_cast<uint8_t>(value_ < step || value_ - step < fi.min ? fi.min : value_ - step);
    } else if (k == kToolKeyEnter || k == kToolKeySpace) {
        ui.set_value(field_, value_);
        return true;
    } else if (k == kToolKeyEsc || k == kToolKeyDel) {
        return true;
    }
    return false;
}

const char* NumberDialog::render(const ConfigUi&, Pen& p, const char* label) const {
    Box b;
    b.place(22, kDlgBody + 2u);
    b.draw(p, label);
    p.attr = kAttrDialog;
    p.at(b.x + 8u, b.y + kDlgBody);
    p.putc(kChLeft);
    char num[4];
    number(value_, num);
    p.spaces(4u - len_of(num));
    p.puts_max(num, 3);
    p.putc(' ');
    p.putc(kChRight);
    return kFootNum;
}

// --- Строка ---

void TextDialog::open(uint8_t f, const char* t) {
    field_ = f;
    len_   = static_cast<uint8_t>(len_of(t) < kTextMax ? len_of(t) : kTextMax);
    std::memcpy(text_, t, len_);
}

bool TextDialog::key(ConfigUi& ui, uint8_t k) {
    const player::config::PageFieldInfo fi = player::config::config_field_info(field_);
    if (k == kToolKeyEsc) return true;
    if (k == kToolKeyEnter) {
        text_[len_] = 0;
        ui.set_text(field_, text_);
        return true;
    }
    if (k == kToolKeyDel) {
        if (len_ != 0) --len_;
    } else if (player::config::ascii_printable(k) && len_ < fi.max && len_ < kTextMax) {
        text_[len_++] = static_cast<char>(k);
    }
    return false;
}

const char* TextDialog::render(const ConfigUi&, Pen& p, const char* label) const {
    Box b;
    b.place(kDlgWidthMax, kDlgBody + 2u);
    b.draw(p, label);
    p.attr = kAttrDialog;
    p.at(b.x + 1u, b.y + kDlgBody);
    uint32_t from = 0;
    if (len_ >= kTextView) {
        from = len_ - kTextView + 1u;
        p.putc('<');
    } else {
        p.putc(' ');
    }
    uint32_t d = kTextView + 1u;
    for (uint32_t i = from; i < len_; ++i, --d) {
        p.putc(static_cast<uint8_t>(text_[i]));
    }
    p.putc('_');
    p.spaces(d - 1u);
    return kFootText;
}

// --- Клавиша USB ---

// Клавишу отменяют ESC и забой и с клавиатуры машины, и с USB.
bool KeyDialog::key(ConfigUi& ui, uint8_t k) {
    if (k != kToolKeyEsc && k != kToolKeyDel) return false;
    if (ui.host_.capture_cancel != nullptr) ui.host_.capture_cancel();
    return true;
}

bool KeyDialog::poll(ConfigUi& ui) {
    uint8_t code = 0;
    if (ui.host_.capture_take == nullptr || !ui.host_.capture_take(code)) return false;
    if (code != player::config::kKeyEsc && code != player::config::kKeyBackspace) ui.set_value(field_, code);
    return true;
}

const char* KeyDialog::render(const ConfigUi&, Pen& p, const char* label) const {
    Box b;
    b.place(26, kDlgBody + 2u);
    b.draw(p, "PRESS A KEY FOR");
    p.attr = kAttrDialog;
    p.at(b.x + 8u, b.y + kDlgBody);
    p.puts_max(label, 10);
    p.putc(' ');
    p.putc(static_cast<uint8_t>('1' + col_));
    return kFootKey;
}

// --- Экран инструмента ---

// Номер и состояние - до нажатия "открыт": по нему инструмент читает номер.
void ToolDialog::open(ToolArea* a, uint8_t tool) {
    area_           = a;
    area_->tool     = tool;
    area_->state    = static_cast<uint8_t>(ToolState::Ready);
    area_->file_op  = static_cast<uint8_t>(ToolFile::None);
    area_->title[0] = 0;
    send(kToolKeyOpen);
}

// Нажатие инструменту: ячейка кольца, потом счётчик. Кольцо полно -
// нажатие теряется.
void ToolDialog::send(uint8_t k) {
    volatile ToolArea& a = *area_;
    if (static_cast<uint8_t>(a.req - a.ack) >= kToolKeySlots) return;
    a.keys[a.req % kToolKeySlots] = k;
    // Инструмент, его состояние и ячейка видны потребителю раньше счётчика.
    std::atomic_thread_fence(std::memory_order_release);
    a.req = static_cast<uint8_t>(a.req + 1u);
}

// ESC закрывает экран, пока плата не занята; занятой уходит ей.
bool ToolDialog::key(ConfigUi&, uint8_t k) {
    if (k == kToolKeyEsc && static_cast<volatile ToolArea*>(area_)->state != static_cast<uint8_t>(ToolState::Busy)) {
        send(kToolKeyClose);
        return true;
    }
    send(k);
    return false;
}

// Плата сама закрыла экран.
bool ToolDialog::poll(ConfigUi&) {
    return static_cast<volatile ToolArea*>(area_)->state == static_cast<uint8_t>(ToolState::Closed);
}

bool ToolDialog::title(char* out, uint32_t cap) const {
    std::atomic_thread_fence(std::memory_order_acquire);
    const volatile ToolArea& a = *area_;
    uint32_t n                 = 0;
    for (; n + 1u < cap && n < kToolTitleMax && a.title[n] != 0; ++n) {
        out[n] = a.title[n];
    }
    out[n] = 0;
    return n != 0;
}

ToolFile ToolDialog::file_asked() const {
    return static_cast<ToolFile>(static_cast<volatile ToolArea*>(area_)->file_op);
}

uint8_t ToolDialog::file_kind() const {
    return area_->file_kind;
}

void ToolDialog::file_done(bool ok) {
    area_->file_result = ok ? 1u : 0u;
    area_->file_op     = static_cast<uint8_t>(ToolFile::None);
    send(kToolKeyFile);
}

// Отметка экрана инструмента над changes_ меню: те - в младших 16 разрядах.
constexpr uint32_t kStampUpdShift   = 16;
constexpr uint32_t kStampStateShift = 24;

uint32_t ToolDialog::stamp() const {
    const volatile ToolArea& a = *area_;
    return (static_cast<uint32_t>(a.upd) << kStampUpdShift) + (static_cast<uint32_t>(a.state) << kStampStateShift);
}

// 14 строк над чертой, 3 под ней, клетка курсора; окно инструмента -
// рамкой, текст из строк экрана.
const char* ToolDialog::render(const ConfigUi&, Pen& p, const char*) const {
    // Пара барьеру publish у писателя экрана: upd прочитан в stamp.
    std::atomic_thread_fence(std::memory_order_acquire);
    const volatile ToolArea& a = *area_;
    auto row                   = [](uint32_t i) { return i < kToolBodyLines ? kRowList + 2u + i : kRowHelp + i - kToolBodyLines; };
    for (uint32_t i = 0; i < kToolLines; ++i) {
        p.attr = a.attr[i];
        p.at(kFrameX, row(i));
        for (uint32_t c = 0; c < kToolCols; ++c) {
            p.putc(static_cast<uint8_t>(a.text[i][c]));
        }
    }
    if (a.cur_row < kToolLines) p.attr_run(kFrameX + a.cur_col, row(a.cur_row), a.cur_len > 1 ? a.cur_len : 1u, kAttrCell);
    const uint32_t top  = a.box_top;
    const uint32_t rows = a.box_rows;
    if (rows == 0 || top + rows + kDlgBody + 1u > kToolBodyLines) return "ESC-BACK";
    char text[kDlgToolRows + 1][kToolCols];
    for (uint32_t i = 0; i <= rows && i <= kDlgToolRows; ++i) {
        uint32_t n = 0;
        for (uint32_t c = kToolIndent; c < kToolCols; ++c) {
            text[i][c - kToolIndent] = a.text[top + i][c];
            if (a.text[top + i][c] != ' ') n = c;
        }
        text[i][n] = 0;
    }
    // Ширина постоянная: поля меняются, окно - нет.
    Box b;
    b.place(kDlgWidthMax, kDlgBody + rows + 1u);
    b.y = row(top);
    // Под окном строки пусты: в них текст самого окна.
    p.attr = kAttrNormal;
    for (uint32_t y = b.y; y < b.y + b.h; ++y) {
        p.at(kFrameX, y);
        p.spaces(kInner);
    }
    b.draw(p, text[0]);
    p.attr = kAttrDialog;
    for (uint32_t r = 0; r < rows && r < kDlgToolRows; ++r) {
        p.at(b.x + 1u, b.y + kDlgBody + r);
        p.putc(' ');
        p.puts_pad(text[r + 1u], b.w - 3u);
    }
    if (a.box_sel < rows) mark_row(p, b, b.y + kDlgBody + a.box_sel);
    return kFootDlg;
}

} // namespace setup::ui