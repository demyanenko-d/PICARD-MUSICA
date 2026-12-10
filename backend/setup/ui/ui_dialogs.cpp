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
    p.attr_run(b.x + 1u, y, b.w - 2u, A_CELL);
    p.attr = A_ARROW;
    p.at(b.x + 1u, y);
    p.putc(CH_SEL_L);
    p.at(b.x + b.w - 2u, y);
    p.putc(CH_SEL_R);
}

} // namespace

// --- Список ---

void ListDialog::open(const ConfigUi& ui, uint8_t f) {
    sel_                              = 0;
    const player::config::NameTable t = player::config::names_of(player::config::config_field_info(f).kind);
    const uint8_t v                   = player::config::config_field_value(ui.shown_, f);
    count_                            = static_cast<uint8_t>(t.count);
    for (uint32_t n = 0; n < t.count; ++n) {
        if (t.items[n].value == v) sel_ = static_cast<uint8_t>(n);
    }
    // Первая видимая - так, чтобы текущая была в окне.
    const uint32_t vis = count_ < DLG_ROWS ? count_ : DLG_ROWS;
    top_               = sel_ >= vis ? static_cast<uint8_t>(sel_ - vis + 1u) : 0u;
}

const char* ListDialog::option(const ConfigUi& ui, uint32_t n) const {
    return player::config::config_choice_name(ui.shown_, player::config::config_field_info(ui.field_).kind, n);
}

bool ListDialog::key(ConfigUi& ui, uint8_t k) {
    const uint32_t vis = count_ < DLG_ROWS ? count_ : DLG_ROWS;
    if (k == KEY_UP && sel_ > 0) {
        --sel_;
        if (sel_ < top_) top_ = sel_;
    } else if (k == KEY_DOWN && sel_ + 1u < count_) {
        ++sel_;
        if (sel_ >= top_ + vis) ++top_;
    } else if ((k == KEY_LEFT || k == KEY_RIGHT) && count_ != 0) {
        // В начало и в конец списка.
        sel_ = k == KEY_LEFT ? 0u : static_cast<uint8_t>(count_ - 1u);
        top_ = k == KEY_LEFT ? 0u : static_cast<uint8_t>(count_ - vis);
    } else if (k == KEY_ENTER || k == KEY_SPACE) {
        const player::config::Kind kind   = player::config::config_field_info(ui.field_).kind;
        const player::config::NameTable t = player::config::names_of(kind);
        if (t.items == nullptr || sel_ >= t.count) return true;
        // Недоступный вариант не выбирается, окно остаётся.
        if (!player::config::config_choice_allowed(kind, t.items[sel_].value)) return false;
        ui.set_value(ui.field_, t.items[sel_].value);
        return true;
    } else if (k == KEY_ESC || k == KEY_DEL) {
        return true;
    }
    return false;
}

const char* ListDialog::render(const ConfigUi& ui, Pen& p, const char* label) const {
    uint32_t w = len_of(label) + 2u;
    for (uint32_t n = 0; n < count_; ++n) {
        if (len_of(option(ui, n)) > w) w = len_of(option(ui, n));
    }
    w += 4u;
    if (w > DLG_W_MAX) w = DLG_W_MAX;
    const uint32_t vis = count_ < DLG_ROWS ? count_ : DLG_ROWS;
    const uint32_t ind = count_ != vis ? 1u : 0u;
    Box b;
    b.place(w, 2u * ind + vis + DLG_BODY + 1u);
    b.draw(p, label);
    const uint32_t y0 = b.y + DLG_BODY + ind;
    p.attr            = A_DLG;
    for (uint32_t r = 0; r < vis; ++r) {
        p.at(b.x + 1u, y0 + r);
        p.putc(' ');
        p.puts_pad(option(ui, top_ + r), b.w - 3u);
    }
    if (ind != 0) {
        // Выше есть ещё - черта над списком, ниже - под ним.
        const uint8_t marks[2] = {static_cast<uint8_t>(top_ != 0 ? '-' : ' '), static_cast<uint8_t>(top_ + vis < count_ ? '-' : ' ')};
        const uint32_t rows[2] = {y0 - 1u, y0 + vis};
        for (uint32_t k = 0; k < 2; ++k) {
            p.at(b.x + 1u, rows[k]);
            const uint32_t room = b.w - 5u;
            p.spaces(room / 2u);
            p.repeat(marks[k], 3);
            p.spaces(room - room / 2u);
        }
    }
    mark_row(p, b, y0 + sel_ - top_);
    return kFootDlg;
}

// --- Число ---

bool NumberDialog::key(ConfigUi& ui, uint8_t k) {
    const player::config::PageFieldInfo fi = player::config::config_field_info(ui.field_);
    const uint32_t step                    = k == KEY_LEFT || k == KEY_RIGHT ? 1u : 10u;
    if (k == KEY_RIGHT || k == KEY_UP) {
        const uint32_t v = value_ + step;
        value_           = static_cast<uint8_t>(v > 255u || v > fi.max ? fi.max : v);
    } else if (k == KEY_LEFT || k == KEY_DOWN) {
        value_ = static_cast<uint8_t>(value_ < step || value_ - step < fi.min ? fi.min : value_ - step);
    } else if (k == KEY_ENTER || k == KEY_SPACE) {
        ui.set_value(ui.field_, value_);
        return true;
    } else if (k == KEY_ESC || k == KEY_DEL) {
        return true;
    }
    return false;
}

const char* NumberDialog::render(const ConfigUi&, Pen& p, const char* label) const {
    Box b;
    b.place(22, DLG_BODY + 2u);
    b.draw(p, label);
    p.attr = A_DLG;
    p.at(b.x + 8u, b.y + DLG_BODY);
    p.putc(CH_LEFT);
    char num[4];
    char* q = num;
    if (value_ >= 100) *q++ = static_cast<char>('0' + value_ / 100);
    if (value_ >= 10) *q++ = static_cast<char>('0' + value_ / 10 % 10);
    *q++ = static_cast<char>('0' + value_ % 10);
    *q   = 0;
    p.spaces(4u - len_of(num));
    p.puts_max(num, 3);
    p.putc(' ');
    p.putc(CH_RIGHT);
    return kFootNum;
}

// --- Строка ---

void TextDialog::open(const char* t) {
    len_ = static_cast<uint8_t>(len_of(t) < kTextMax ? len_of(t) : kTextMax);
    std::memcpy(text_, t, len_);
}

bool TextDialog::key(ConfigUi& ui, uint8_t k) {
    const player::config::PageFieldInfo fi = player::config::config_field_info(ui.field_);
    if (k == KEY_ESC) return true;
    if (k == KEY_ENTER) {
        text_[len_] = 0;
        ui.set_text(ui.field_, text_);
        return true;
    }
    if (k == KEY_DEL) {
        if (len_ != 0) --len_;
    } else if (k >= 0x20 && k < 0x7f && len_ < fi.max && len_ < kTextMax) {
        text_[len_++] = static_cast<char>(k);
    }
    return false;
}

const char* TextDialog::render(const ConfigUi&, Pen& p, const char* label) const {
    Box b;
    b.place(DLG_W_MAX, DLG_BODY + 2u);
    b.draw(p, label);
    p.attr = A_DLG;
    p.at(b.x + 1u, b.y + DLG_BODY);
    uint32_t from = 0;
    if (len_ >= TEXT_VIEW) {
        from = len_ - TEXT_VIEW + 1u;
        p.putc('<');
    } else {
        p.putc(' ');
    }
    uint32_t d = TEXT_VIEW + 1u;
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
    if (k != KEY_ESC && k != KEY_DEL) return false;
    if (ui.host_.capture_cancel != nullptr) ui.host_.capture_cancel();
    return true;
}

bool KeyDialog::poll(ConfigUi& ui) {
    uint8_t code = 0;
    if (ui.host_.capture_take == nullptr || !ui.host_.capture_take(code)) return false;
    if (code != kHidEsc && code != kHidBackspace) ui.set_value(ui.field_, code);
    return true;
}

const char* KeyDialog::render(const ConfigUi& ui, Pen& p, const char* label) const {
    Box b;
    b.place(26, DLG_BODY + 2u);
    b.draw(p, "PRESS A KEY FOR");
    p.attr = A_DLG;
    p.at(b.x + 8u, b.y + DLG_BODY);
    p.puts_max(label, 10);
    p.putc(' ');
    p.putc(static_cast<uint8_t>('1' + ui.col_));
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
    if (k == KEY_ESC && static_cast<volatile ToolArea*>(area_)->state != static_cast<uint8_t>(ToolState::Busy)) {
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

uint32_t ToolDialog::stamp() const {
    const volatile ToolArea& a = *area_;
    return (static_cast<uint32_t>(a.upd) << 16) + (static_cast<uint32_t>(a.state) << 24);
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
        p.at(1, row(i));
        for (uint32_t c = 0; c < kToolCols; ++c) {
            p.putc(static_cast<uint8_t>(a.text[i][c]));
        }
    }
    if (a.cur_row < kToolLines) p.attr_run(a.cur_col + 1u, row(a.cur_row), a.cur_len > 1 ? a.cur_len : 1u, A_CELL);
    const uint32_t top = a.box_top, rows = a.box_rows;
    if (rows == 0 || top + rows + DLG_BODY + 1u > kToolBodyLines) return "ESC-BACK";
    char text[kDlgToolRows + 1][kToolCols];
    for (uint32_t i = 0; i <= rows && i <= kDlgToolRows; ++i) {
        uint32_t n = 0;
        for (uint32_t c = 1; c < kToolCols; ++c) {
            text[i][c - 1u] = a.text[top + i][c];
            if (a.text[top + i][c] != ' ') n = c;
        }
        text[i][n] = 0;
    }
    // Ширина постоянная: поля меняются, окно - нет.
    Box b;
    b.place(DLG_W_MAX, DLG_BODY + rows + 1u);
    b.y = row(top);
    // Под окном строки пусты: в них текст самого окна.
    p.attr = A_N;
    for (uint32_t y = b.y; y < b.y + b.h; ++y) {
        p.at(1, y);
        p.spaces(kInner);
    }
    b.draw(p, text[0]);
    p.attr = A_DLG;
    for (uint32_t r = 0; r < rows && r < kDlgToolRows; ++r) {
        p.at(b.x + 1u, b.y + DLG_BODY + r);
        p.putc(' ');
        p.puts_pad(text[r + 1u], b.w - 3u);
    }
    if (a.box_sel < rows) mark_row(p, b, b.y + DLG_BODY + a.box_sel);
    return kFootDlg;
}

} // namespace setup::ui