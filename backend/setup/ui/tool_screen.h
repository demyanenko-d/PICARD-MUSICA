// SPDX-License-Identifier: MIT
#pragma once

// Раздел TOOLS конфигуратора: экран инструмента в странице настроек.
//
// Рисует его меню на плате (ToolDialog) в сетку терминала: 17 строк по 30
// знаков, цвет на строку, курсор. Нажатия меню кладёт инструменту кольцом
// на восемь ячеек. Инструмент пишет текст и двигает счётчик обновлений, по
// нему меню перерисовывает экран.
//
// Писатель экрана один: ядро, которое обслуживает открытый инструмент.
// Сведения и проверка дисков - Core1, модуль Wi-Fi - Core0.

#include <cstddef>
#include <cstdint>

#include "machine/config/config_page.h"

namespace setup::ui {

// Номер инструмента. Числа уходят в страницу как есть.
enum class ToolId : uint8_t {
    None        = 0,
    CardInfo    = 1,
    BoardInfo   = 2,
    UsbInfo     = 3,
    CardCheck   = 4,
    UsbCheck    = 5,
    AtTerminal  = 6,
    CardSpeed   = 7,
    UsbHid      = 8,
    PsramTest   = 9,
    AudioTest   = 10,
    PadMap      = 11,
    SaveLog     = 12,
    Bluetooth   = 13,
    SaveLogCard = 14,
};
inline constexpr uint8_t kToolCount = 15;

// Терминал модуля Wi-Fi живёт в задаче модуля на Core0.
inline constexpr bool tool_on_wifi_core(ToolId t) {
    return t == ToolId::AtTerminal;
}

// Ready - ESC закрывает экран. Busy - ESC уходит плате, экран не
// закрывается. Closed - плата сама закрыла экран.
enum class ToolState : uint8_t { Ready = 0, Busy = 1, Closed = 2 };

// Коды нажатий: коды клавиш ПЗУ и три служебных.
inline constexpr uint8_t kToolKeyLeft  = 8;
inline constexpr uint8_t kToolKeyRight = 9;
inline constexpr uint8_t kToolKeyDown  = 10;
inline constexpr uint8_t kToolKeyUp    = 11;
inline constexpr uint8_t kToolKeyDel   = 12;
inline constexpr uint8_t kToolKeyEnter = 13;
inline constexpr uint8_t kToolKeyEsc   = 27;
inline constexpr uint8_t kToolKeySpace = 32;
inline constexpr uint8_t kToolKeyOpen  = 0xf0; // экран открыт, номер в tool
inline constexpr uint8_t kToolKeyClose = 0xf1; // экран закрыт по ESC
inline constexpr uint8_t kToolKeyFile  = 0xf2; // диалог файла закрыт, итог в file_result

// Диалог файла по просьбе инструмента: Save пишет буфер tool_file_buffer()
// на носитель, Load читает в него; вид файла - в file_kind.
enum class ToolFile : uint8_t { None = 0, Save = 1, Load = 2 };
// Вид файла геймпада: PadKind в младших четырёх разрядах, номер профиля 0..2 -
// в старших.
inline constexpr uint8_t kFileKindPadBits     = 0x0f;
inline constexpr uint32_t kFileKindProfileLsb = 4;
inline constexpr uint8_t file_kind_of(uint8_t pad_kind, uint8_t profile) {
    return static_cast<uint8_t>(pad_kind | profile << kFileKindProfileLsb);
}
inline constexpr uint8_t file_kind_pad(uint8_t kind) {
    return static_cast<uint8_t>(kind & kFileKindPadBits);
}
inline constexpr uint8_t file_kind_profile(uint8_t kind) {
    return static_cast<uint8_t>(kind >> kFileKindProfileLsb);
}

inline constexpr uint32_t kToolOffset = 0x1dc0; // от начала страницы, её конец
inline constexpr uint32_t kToolCols   = 30;
// Текста в строке: по клетке отступа от рамки слева и справа.
inline constexpr uint32_t kToolIndent    = 1;
inline constexpr uint32_t kToolTextCols  = kToolCols - 2u * kToolIndent;
inline constexpr uint32_t kToolLines     = 17;
inline constexpr uint32_t kToolBodyLines = 14; // над чертой; под ней три строки подсказки
inline constexpr uint32_t kToolHintLine  = kToolBodyLines;
inline constexpr uint32_t kToolLabelCols = 12; // подпись строки "подпись - значение"
inline constexpr uint32_t kToolKeySlots  = 8;
inline constexpr uint8_t kToolNoCursor   = 0xff;
inline constexpr uint32_t kToolTitleMax  = 24; // заголовок экрана с нулём

// Цвета строк - атрибуты Спектрума.
inline constexpr uint8_t kToolInk    = 0x0f; // белый по синему
inline constexpr uint8_t kToolYellow = 0x0e;
inline constexpr uint8_t kToolCyan   = 0x0d;
inline constexpr uint8_t kToolGreen  = 0x0c;
inline constexpr uint8_t kToolBar    = 0x32; // выбранная строка: красный по жёлтому
inline constexpr uint8_t kToolAlert  = 0x17; // белый по красному

// volatile - поля, которые читает другая сторона обмена (меню на другом
// ядре); порядок с остальными полями держат барьеры у писателей.
struct ToolArea {
    volatile uint8_t req;   // меню: сколько нажатий положено, по модулю 256
    volatile uint8_t ack;   // плата: сколько взято
    uint8_t tool;           // меню: ToolId открытого экрана
    volatile uint8_t state; // плата: ToolState
    volatile uint8_t upd;   // плата: растёт после записи текста
    uint8_t cur_row;        // плата: курсор, kToolNoCursor - нет
    uint8_t cur_col;
    uint8_t cur_len; // плата: клеток курсора, 0 - одна
    uint8_t keys[kToolKeySlots];
    uint8_t attr[kToolLines];
    // Окно поверх экрана в стиле конфигуратора: строка box_top - заголовок,
    // следующие box_rows строк - тело; box_rows 0 - окна нет. box_sel -
    // выбранная строка тела, kToolNoCursor - нет.
    uint8_t box_top;
    uint8_t box_rows;
    uint8_t box_sel;
    volatile uint8_t file_op;     // инструмент: ToolFile, меню гасит по закрытии диалога
    uint8_t file_kind;            // инструмент: вид файла (у геймпадов - вид и номер профиля)
    volatile uint8_t file_result; // меню: 1 - записан или прочитан, 0 - отмена
    uint8_t _pad0;
    char text[kToolLines][kToolCols]; // без нулей, добито пробелами
    char title[kToolTitleMax];        // инструмент: заголовок рамки, пусто - имя пункта
};
static_assert(offsetof(ToolArea, text) == 0x28 && sizeof(ToolArea) == offsetof(ToolArea, text) + kToolLines * kToolCols + kToolTitleMax,
              "the tool area layout is frozen");
static_assert(kToolOffset + sizeof(ToolArea) <= machine::config::kConfigPageBytes, "the tool area lies inside the page");

// Писатель экрана поверх страницы.
class ToolScreen {
public:
    explicit ToolScreen(uint8_t* page) : a_(reinterpret_cast<ToolArea*>(page + kToolOffset)) {}

    ToolId tool() const;
    // Следующее нажатие экрана mine. false - нажатий нет или открыт уже
    // другой инструмент: его нажатия берёт его владелец, ack пишет один.
    bool key(uint8_t& k, ToolId mine);
    // Пустой экран: пробелы, белый, без курсора, заголовок - имя пункта.
    void clear();
    // Заголовок рамки вместо имени пункта, до kToolTitleMax - 1 знаков.
    void title(const char* s);
    // Строка с отступом в клетку, не длиннее kToolTextCols.
    void put(uint32_t line, const char* s, uint8_t attr = kToolInk);
    void putf(uint32_t line, uint8_t attr, const char* fmt, ...);
    // Строка "подпись - значение": подпись в kToolLabelCols знаков, за ней
    // значение по формату.
    void row(uint32_t line, uint8_t attr, const char* label, const char* fmt, ...);
    // Подсказка под чертой: строки kToolHintLine и ниже. '\n' - новая
    // строка, длинная - перенос по словам; строки ниже текста пустые.
    void hint(const char* text, uint8_t attr = kToolInk);
    // Полоса хода: [#####.....] 45%.
    void progress(uint32_t line, uint32_t done, uint32_t total);
    // col - знак строки, отступ учтён; len - клеток.
    void cursor(uint32_t line, uint32_t col, uint32_t len = 1);
    void no_cursor();
    // Окно: заголовок в строке top, тело - rows строк под ним, sel -
    // выбранная строка тела. Влезать обязано в kToolBodyLines вместе с
    // рамкой: top + rows + 4 строк.
    void box(uint32_t top, uint32_t rows, uint32_t sel);
    void state(ToolState s);
    ToolState state() const;
    // Попросить у меню диалог файла; итог придёт нажатием kToolKeyFile.
    void file_ask(ToolFile op, uint8_t kind);
    bool file_result() const { return a_->file_result != 0; }
    // Текст готов: меню перерисует экран.
    void publish();

    ToolArea& area() { return *a_; }

private:
    ToolArea* a_;
};

// Буфер файла инструмента для диалога меню: его держит инструмент (память
// инструментов), здесь только указатель. nullptr - нет.
void tool_file_buffer_set(uint8_t* buf);
uint8_t* tool_file_buffer();

// Окно списка из count строк на rows строках экрана:
// не влезло - первая и последняя строки под метки "---", пунктов на две
// меньше; строка sel держится в окне, top - первая показанная. Возврат -
// строк пунктов в окне.
inline uint32_t list_window(uint32_t count, uint32_t rows, uint32_t sel, uint8_t& top) {
    if (count <= rows) {
        top = 0;
        return count;
    }
    const uint32_t vis = rows - 2u;
    if (sel < top) top = static_cast<uint8_t>(sel);
    if (sel >= top + vis) top = static_cast<uint8_t>(sel - vis + 1u);
    if (top + vis > count) top = static_cast<uint8_t>(count - vis);
    return vis;
}

// Строка метки окна списка шириной w (не меньше 3): "---" по центру, если в
// ту сторону есть ещё пункты, иначе пробелы.
void scroll_mark(char* row, uint32_t w, bool more);

// Курсор списка: первая строка от from шагами dir (+1 или -1), на которую
// можно встать (ok); from может быть -1 или n - поиск с конца. Нет такой -
// -1: на краю курсор стоит.
template <class Ok>
int list_find(int from, uint32_t n, int dir, Ok ok) {
    for (int i = from + dir; i >= 0 && i < static_cast<int>(n); i += dir) {
        if (ok(static_cast<uint8_t>(i))) return i;
    }
    return -1;
}
// Курсор на шаг dir; на краю или без строки, где встать, - на месте.
template <class Ok>
uint8_t list_move(uint8_t at, uint32_t n, int dir, Ok ok) {
    const int i = list_find(at, n, dir, ok);
    return i < 0 ? at : static_cast<uint8_t>(i);
}
inline uint8_t list_move(uint8_t at, uint32_t n, int dir) {
    return list_move(at, n, dir, [](uint8_t) { return true; });
}

// Значение из n вариантов на шаг dir: wrap - по кругу, иначе до упора.
template <class T>
T value_step(T v, int dir, uint32_t n, bool wrap) {
    const int i = static_cast<int>(v) + dir;
    if (i < 0) return static_cast<T>(wrap ? n - 1u : 0u);
    if (i >= static_cast<int>(n)) return static_cast<T>(wrap ? 0u : n - 1u);
    return static_cast<T>(i);
}

// Знак для экрана: печатный ASCII как есть, иначе '?'.
inline char ascii_or_q(uint8_t c) {
    return machine::config::ascii_printable(c) ? static_cast<char>(c) : '?';
}

// Обнулить область: зовёт сборка страницы.
void tool_area_reset(uint8_t* page);

} // namespace setup::ui