// SPDX-License-Identifier: MIT
#include "setup/config_ui.h"

#include <cstring>

#include "devices/hid/pad_file.h"
#include "machine/config/config_fields.h"
#include "machine/config/rom_areas.h"
#include "setup/pages/menu.h"
#include "setup/ui/term_draw.h"

namespace setup {

namespace {

using namespace ui;
using namespace pages;

// Таблица клавиш: индексы в строке от x = 1.
constexpr uint32_t kTbCell1 = 8;
constexpr uint32_t kTbCell2 = 19;
constexpr uint32_t kTbCellW = 9;

const char kFootMain[]  = "\x18\x19-MOVE  ENTER/SPACE-SELECT";
const char kFootSub[]   = "\x18\x19-MOVE  ENTER-SELECT  ESC-BACK";
const char kFootTable[] = "\x18\x19\x1b\x1a ENTER-SET DEL-CLR ESC-BACK";

const MenuItemDesc& item_of(uint8_t menu, uint8_t i) {
    return kMenus[menu].items[i];
}

uint8_t item_field(const MenuItemDesc& it) {
    return it.key == nullptr ? machine::config::kNoField : machine::config::config_field_by_name(it.key);
}

// На пункт курсор встаёт: не пустая строка и не шапка.
bool stops(const MenuItemDesc& it) {
    return it.type != T::Blank && it.type != T::Header;
}

// Значение поля текстом.
const char* value_text(const machine::config::Settings& s, uint8_t f, char* buf, bool divmmc_rom) {
    const machine::config::PageFieldInfo fi = machine::config::config_field_info(f);
    const uint8_t v                         = machine::config::config_field_value(s, f);
    switch (fi.page_kind) {
        case machine::config::PageKind::Flag:
            return v != 0 ? "ON" : "OFF";
        case machine::config::PageKind::Text: {
            const char* t = machine::config::config_field_text(s, f);
            if (t[0] == 0) return "-";
            if (!fi.secret) return t;
            // Секрет - звёздочками по длине.
            const uint32_t n = len_of(t);
            std::memset(buf, '*', n);
            buf[n] = 0;
            return buf;
        }
        case machine::config::PageKind::Key:
            if (v == 0) return "-";
            [[fallthrough]];
        case machine::config::PageKind::Choice: {
            const machine::config::NameTable t = machine::config::names_of(fi.kind);
            for (uint32_t n = 0; n < t.count; ++n) {
                if (t.items[n].value == v) return machine::config::config_choice_name(fi.kind, n, divmmc_rom);
            }
            break;
        }
        default:
            break;
    }
    return number(v, buf);
}

machine::config::RomArea area_of(const MenuItemDesc& it) {
    return static_cast<machine::config::RomArea>(it.menu);
}

bool rom_staged(const MenuItemDesc& it) {
    return machine::config::rom_stage_name(area_of(it)) != nullptr;
}

// Образ ПЗУ: выбранный ждёт SAVE, иначе прошитый; без PSRAM прошивать
// нечем.
const char* rom_text(const MenuItemDesc& it) {
    if (!machine::config::rom_stage_ready()) return "NO PSRAM";
    if (const char* s = machine::config::rom_stage_name(area_of(it)); s != nullptr) return s;
    const char* f = machine::config::rom_name(area_of(it));
    return f[0] != 0 ? f : "-";
}

// Выбранный в диалоге файл - в зону PSRAM области пункта ctx.
const char* take_rom(FIL& f, uint8_t* chunk, const char* name, void* ctx) {
    const machine::config::RomArea a = area_of(*static_cast<const MenuItemDesc*>(ctx));
    uint8_t* const dst               = machine::config::rom_stage_data(a);
    const uint32_t bytes             = platform::rom_area_bytes(a);
    for (uint32_t at = 0; at < bytes; at += FileDialog::kChunkBytes) {
        UINT got = 0;
        if (f_read(&f, chunk, FileDialog::kChunkBytes, &got) != FR_OK || got != FileDialog::kChunkBytes) return "READ FAILED";
        std::memcpy(dst + at, chunk, FileDialog::kChunkBytes);
    }
    machine::config::rom_stage_put(a, name);
    return nullptr;
}

// Файл геймпада - в буфер инструмента; не профиль геймпада - отказ.
const char* take_pad(FIL& f, uint8_t*, const char*, void*) {
    uint8_t* const dst = tool_file_buffer();
    UINT got           = 0;
    if (dst == nullptr || f_read(&f, dst, devices::hid::kPadFileBytes, &got) != FR_OK || got != devices::hid::kPadFileBytes) return "READ FAILED";
    return devices::hid::pad_file_check(dst, got) ? nullptr : "NOT A GAMEPAD PROFILE";
}

} // namespace

void ConfigUi::start(const machine::config::Settings& saved, const ConfigUiHost& host, ToolArea* tools) {
    tools_ = tools;
    // Флеш за сеанс конфигуратора не меняется: годность ПЗУ DivMMC - раз.
    divmmc_rom_ = machine::config::rom_image(platform::RomArea::Divmmc) != nullptr;
    ++changes_;
    saved_       = saved;
    draft_       = saved;
    shown_       = saved;
    active_mask_ = machine::config::settings_active_mask(shown_);
    host_        = host;
    exit_        = ConfigUiExit::None;
    depth_       = 0;
    col_         = 0;
    dlg_         = nullptr;
    open_menu(kMenuMain);
    first_sel();
}

bool ConfigUi::active(uint8_t f) const {
    return f == machine::config::kNoField || (f < machine::config::kActiveMaskBits && ((active_mask_ >> f) & 1u) != 0);
}

bool ConfigUi::changed(uint8_t f) const {
    const char* a = machine::config::config_field_text(shown_, f);
    if (a != nullptr) return std::strcmp(a, machine::config::config_field_text(saved_, f)) != 0;
    return machine::config::config_field_value(shown_, f) != machine::config::config_field_value(saved_, f);
}

// Номера полей пунктов - раз на экран: поиск по имени ключа - strcmp по
// всем полям.
void ConfigUi::open_menu(uint8_t m) {
    menu_ = m;
    top_  = 0;
    for (uint8_t i = 0; i < kMenus[m].count; ++i) {
        fields_[i] = item_field(item_of(m, i));
    }
}

// Строк под пункты: у главного экрана - под заголовком, у подменю - под
// именем и чертой.
uint32_t ConfigUi::list_rows() const {
    return kListRows - (depth_ == 0 ? kMenuMainTop : kMenuSubTop);
}

void ConfigUi::follow() {
    (void)list_window(kMenus[menu_].count, list_rows(), cursor_, top_);
}

// Первый пункт, на котором можно стоять при входе: не пустая строка, не
// шапка и не назад.
void ConfigUi::first_sel() {
    const MenuDesc& m = kMenus[menu_];
    const int i       = list_find(-1, m.count, 1, [&](uint8_t n) {
        const T t = m.items[n].type;
        return t != T::Blank && t != T::Header && t != T::Back;
    });
    cursor_           = i < 0 ? 0 : static_cast<uint8_t>(i);
    follow();
}

// На краю курсор стоит. from - откуда искать: влево и вправо ищут с концов.
void ConfigUi::move_cursor(int step, int from) {
    const MenuDesc& m = kMenus[menu_];
    const int i       = list_find(from, m.count, step, [&](uint8_t n) { return stops(m.items[n]); });
    if (i < 0) return;
    cursor_ = static_cast<uint8_t>(i);
    follow();
}

void ConfigUi::go_back() {
    if (depth_ == 0) return;
    --depth_;
    open_menu(st_menu_[depth_]);
    cursor_ = st_cursor_[depth_];
    follow();
    col_ = 0;
}

// draft_ - выбор человека, shown_ (показ и SAVE) - он же после settings_clamp:
// поправка clamp в draft_ не пишется, иначе остаётся и после отмены причины.
void ConfigUi::reclamp() {
    shown_ = draft_;
    machine::config::settings_clamp(shown_);
    active_mask_ = machine::config::settings_active_mask(shown_);
}

void ConfigUi::set_value(uint8_t f, uint8_t v) {
    machine::config::config_field_set(draft_, f, v);
    reclamp();
}

void ConfigUi::set_text(uint8_t f, const char* s) {
    char* dst                               = machine::config::config_field_text(draft_, f);
    const machine::config::PageFieldInfo fi = machine::config::config_field_info(f);
    std::memset(dst, 0, fi.max + 1u);
    std::strncpy(dst, s, fi.max);
    reclamp();
}

void ConfigUi::activate() {
    const MenuItemDesc& it = item_of(menu_, cursor_);
    switch (it.type) {
        case T::Back:
            go_back();
            break;
        case T::Submenu:
            if (depth_ >= kDepthMax) break;
            st_menu_[depth_]   = menu_;
            st_cursor_[depth_] = cursor_;
            ++depth_;
            open_menu(it.menu);
            first_sel();
            col_ = 0;
            break;
        case T::Save:
            exit_ = ConfigUiExit::Save;
            break;
        case T::Exit:
            exit_ = ConfigUiExit::Discard;
            break;
        case T::Tool:
            if (tools_ == nullptr) break;
            tool_.open(tools_, it.menu);
            dlg_ = &tool_;
            break;
        case T::RomImage: {
            const auto a = area_of(it);
            if (!machine::config::rom_stage_ready()) break;
            file_.open(platform::rom_area_bytes(a), &take_rom, const_cast<MenuItemDesc*>(&it));
            dlg_ = &file_;
            break;
        }
        case T::Preset:
            machine::config::settings_preset(draft_, static_cast<machine::config::Preset>(it.menu));
            reclamp();
            go_back();
            break;
        case T::KeyRow:
            edit_field(static_cast<uint8_t>(fields_[cursor_] + col_));
            break;
        case T::Field:
            edit_field(fields_[cursor_]);
            break;
        default:
            break;
    }
}

void ConfigUi::edit_field(uint8_t f) {
    if (!active(f)) return;
    const machine::config::PageFieldInfo fi = machine::config::config_field_info(f);
    const uint8_t v                         = machine::config::config_field_value(shown_, f);
    switch (fi.page_kind) {
        case machine::config::PageKind::Flag:
            set_value(f, static_cast<uint8_t>(v ^ 1u));
            break;
        case machine::config::PageKind::Choice:
            list_.open(*this, f);
            dlg_ = &list_;
            break;
        case machine::config::PageKind::Number:
            number_.open(f, v);
            dlg_ = &number_;
            break;
        case machine::config::PageKind::Key:
            if (host_.capture_arm != nullptr) host_.capture_arm();
            key_.open(f, col_);
            dlg_ = &key_;
            break;
        case machine::config::PageKind::Text:
            text_.open(f, machine::config::config_field_text(shown_, f));
            dlg_ = &text_;
            break;
    }
}

uint32_t ConfigUi::stamp() const {
    return dlg_ == &tool_ ? changes_ + tool_.stamp() : changes_;
}

void ConfigUi::poll() {
    // Буфер файла ставит редактор геймпада на время своего экрана; без него
    // просьбу инструмента о файле исполнять нечем.
    const bool file_ready = tool_file_buffer() != nullptr;
    if (dlg_ == &tool_ && tool_.file_asked() != ToolFile::None && file_ready) {
        const auto kind = static_cast<devices::hid::PadKind>(file_kind_pad(tool_.file_kind()));
        if (tool_.file_asked() == ToolFile::Save) {
            char name[devices::hid::kPadFileNameMax];
            devices::hid::pad_file_name(kind, file_kind_profile(tool_.file_kind()), name);
            file_.open_save(tool_file_buffer(), devices::hid::kPadFileBytes, ".jmap", name);
        } else {
            file_.open(devices::hid::kPadFileBytes, &take_pad, nullptr, ".jmap");
        }
        dlg_           = &file_;
        file_for_tool_ = true;
        ++changes_;
        return;
    }
    if (dlg_ == nullptr || !dlg_->poll(*this)) return;
    dlg_ = nullptr;
    ++changes_;
}

void ConfigUi::key(uint8_t k) {
    ++changes_;
    if (dlg_ != nullptr) {
        if (!dlg_->key(*this, k)) return;
        dlg_ = nullptr;
        // Диалог файла инструмента - назад к нему, с итогом.
        if (file_for_tool_) {
            file_for_tool_ = false;
            tool_.file_done(file_.done());
            dlg_ = &tool_;
        }
        return;
    }

    const bool table = kMenus[menu_].kind == MenuKind::KeyTable;
    switch (k) {
        case kToolKeyUp:
            move_cursor(-1, cursor_);
            return;
        case kToolKeyDown:
            move_cursor(1, cursor_);
            return;
        case kToolKeyLeft:
        case kToolKeyRight:
            // В таблице клавиш - колонки, в остальных меню - начало и конец.
            if (table) {
                col_ = k == kToolKeyRight ? 1u : 0u;
            } else if (k == kToolKeyLeft) {
                move_cursor(1, -1);
            } else {
                move_cursor(-1, kMenus[menu_].count);
            }
            return;
        case kToolKeyEnter:
        case kToolKeySpace:
            activate();
            return;
        case kToolKeyEsc:
            go_back();
            return;
        case kToolKeyDel: {
            // В таблице забой чистит клавишу, в остальных местах - назад.
            if (!table) {
                go_back();
                return;
            }
            const MenuItemDesc& it = item_of(menu_, cursor_);
            const uint8_t f        = static_cast<uint8_t>(fields_[cursor_] + col_);
            if (it.type == T::KeyRow && active(f)) set_value(f, 0);
            return;
        }
        default:
            break;
    }
    if ((k | 0x20) == 's') exit_ = ConfigUiExit::Save;
    if ((k | 0x20) == 'q') exit_ = ConfigUiExit::Discard;
}

namespace {

// Рамка, строка 0 - за ПЗУ.
void render_frame(Pen& p, TermGrid& g) {
    std::memset(g.ch[0], ' ', kTermCols);
    std::memset(g.at[0], kAttrNormal, kTermCols);
    p.attr = kAttrNormal;
    frame_row(p, kRowFrameTop, kChTl, kChTr, kChH);
    frame_row(p, kRowFrameBot, kChBl, kChBr, kChH);
    frame_row(p, kRowSep, kChVl, kChVr, kChH1);
    for (uint32_t y = kRowList; y < kRowFrameBot; ++y) {
        if (y == kRowSep) continue;
        p.at(0, y);
        p.putc(kChV);
        p.at(kTermCols - 1u, y);
        p.putc(kChV);
    }
}

// Подсказка к пункту под курсором: три строки по 30, перенос по пробелу.
void render_help(Pen& p, const char* h) {
    if (h == nullptr) h = "";
    p.attr = kAttrNormal;
    for (uint32_t y = kRowHelp; y < kRowHelp + kHelpRows; ++y) {
        while (*h == ' ') {
            ++h;
        }
        const uint32_t b = wrap_len(h, kInner);
        p.at(kFrameX, y);
        for (uint32_t i = 0; i < b; ++i) {
            p.putc(static_cast<uint8_t>(h[i]));
        }
        p.spaces(kInner - b);
        h += b;
        if (*h == '\n') ++h;
    }
}

} // namespace

// Главный экран - пустая строка; подменю и инструмент - имя по центру, под
// ним черта и пустая строка.
void ConfigUi::render_title(Pen& p) const {
    RowBuf rb;
    rb.clear();
    const bool full = dlg_ != nullptr && dlg_->full_screen();
    if (depth_ == 0 && !full) {
        rb.print(p, kRowList, kAttrNormal);
        return;
    }
    char own[kInner + 1];
    const char* title   = full && dlg_->title(own, sizeof(own)) ? own : full ? item_of(menu_, cursor_).label : kMenus[menu_].title;
    const uint32_t len  = len_of(title) < kInner ? len_of(title) : kInner;
    const uint32_t left = (kInner - len) / 2u;
    p.at(kFrameX, kRowList);
    p.spaces(left);
    p.puts_max(title, kInner);
    p.spaces(kInner - len - left);
    frame_row(p, kRowList + 1u, kChVl, kChVr, kChH1);
    rb.print(p, kRowList + 2u, kAttrNormal);
}

// Пункт i меню в строке y.
void ConfigUi::render_item(Pen& p, uint32_t i, uint32_t y) const {
    const MenuItemDesc& mi = item_of(menu_, static_cast<uint8_t>(i));
    RowBuf rb;
    rb.clear();
    if (mi.type == T::Header) {
        rb.left("KEY 1", kTbCell1, kTbCellW);
        rb.left("KEY 2", kTbCell2, kTbCellW);
        rb.print(p, y, kAttrSubmenu);
        return;
    }
    char vb[TextDialog::kTextMax + 8];
    const bool sel   = i == cursor_;
    const uint8_t f  = fields_[i];
    const bool rom   = mi.type == T::RomImage;
    const bool act   = rom ? machine::config::rom_stage_ready() : active(f);
    const uint8_t ra = sel ? (act ? kAttrBar : kAttrBarDim) : (act ? kAttrNormal : kAttrDim);
    uint32_t v_start = 0;
    uint32_t v_len   = 0;
    if (mi.type != T::Blank) {
        if (sel) {
            rb.b[0]          = static_cast<char>(kChSelLeft);
            rb.b[kInner - 1] = static_cast<char>(kChSelRight);
        }
        const uint32_t lab = rb.left(mi.label, 1, kMenuLabelMax);
        const bool sub     = mi.type == T::Submenu || mi.type == T::Tool;
        if (sub) rb.b[kInner - 2] = '>';
        if (mi.type == T::Field || rom || (sub && f != machine::config::kNoField)) {
            // Значение прижато вправо к краю перед ">", не левее метки.
            const char* v    = rom ? rom_text(mi) : value_text(shown_, f, vb, divmmc_rom_);
            uint32_t len     = len_of(v);
            const uint32_t c = kInner - 3u;
            const uint32_t e = lab + 2u;
            uint32_t start   = c >= len ? c - len : 0u;
            if (c < len || start < e) {
                len   = c - e;
                start = e;
            }
            v_start = start;
            v_len   = len;
            std::memcpy(rb.b + start, v, len);
        } else if (mi.type == T::KeyRow) {
            rb.left(value_text(shown_, f, vb, divmmc_rom_), kTbCell1, kTbCellW);
            rb.left(value_text(shown_, static_cast<uint8_t>(f + 1u), vb, divmmc_rom_), kTbCell2, kTbCellW);
            if (sel && act) {
                const uint32_t b        = col_ == 0 ? kTbCell1 - 1u : kTbCell2 - 1u;
                rb.b[b]                 = '[';
                rb.b[b + kTbCellW + 1u] = ']';
            }
        }
    }
    rb.print(p, y, ra);
    // Пометки поверх: ячейка, изменённое значение, знак подменю.
    if (mi.type == T::KeyRow) {
        if (sel) {
            if (act) p.attr_run(col_ == 0 ? kTbCell1 : kTbCell2, y, kTbCellW + 2u, kAttrCell);
        } else {
            if (changed(f)) p.attr_run(kTbCell1 + 1u, y, kTbCellW, kAttrChanged);
            if (changed(static_cast<uint8_t>(f + 1u))) p.attr_run(kTbCell2 + 1u, y, kTbCellW, kAttrChanged);
        }
        return;
    }
    if (sel) return;
    if (mi.type == T::Tool || mi.type == T::Submenu) p.attr_run(kInner - 1u, y, 1, kAttrSubmenu);
    if (v_len != 0 && (rom ? rom_staged(mi) : changed(f))) p.attr_run(v_start + 1u, y, v_len, kAttrChanged);
}

void ConfigUi::render(TermGrid& g) const {
    Pen p{g};
    const MenuDesc& m = kMenus[menu_];
    render_frame(p, g);
    render_title(p);

    // Окно на весь экран под заголовком - вместо списка.
    const MenuItemDesc& it = item_of(menu_, cursor_);
    if (dlg_ != nullptr && dlg_->full_screen()) {
        footer(p, dlg_->render(*this, p, it.label));
        return;
    }

    // Список. Не влез - метки "---" над и под окном: есть ли пункты выше и ниже.
    const uint32_t rows  = list_rows();
    const bool scroll    = m.count > rows;
    const uint32_t first = scroll ? top_ : 0u;
    const uint32_t shown = scroll ? rows - 2u : m.count;
    const uint32_t top   = kRowList + kListRows - rows + (scroll ? 1u : 0u);
    RowBuf rb;
    if (scroll) {
        scroll_mark(rb.b, kInner, first != 0);
        rb.print(p, top - 1u, kAttrNormal);
        scroll_mark(rb.b, kInner, first + shown < m.count);
        rb.print(p, top + shown, kAttrNormal);
    }
    for (uint32_t i = first; i < first + shown; ++i) {
        render_item(p, i, top + (i - first));
    }
    rb.clear();
    for (uint32_t y = top + shown + (scroll ? 1u : 0u); y < kRowList + kListRows; ++y) {
        rb.print(p, y, kAttrNormal);
    }
    render_help(p, it.help);

    // Нижняя строка по месту; окно поверх.
    const char* foot = depth_ == 0 ? kFootMain : m.kind == MenuKind::KeyTable ? kFootTable : kFootSub;
    if (dlg_ != nullptr) foot = dlg_->render(*this, p, it.label);
    footer(p, foot);
}

} // namespace setup
