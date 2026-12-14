// SPDX-License-Identifier: MIT
#pragma once

// Вывод в сетку терминала 32x24: перо, строка списка, окно с рамкой,
// нижняя строка. Цвета - атрибуты Спектрума, рамки - знаки CP866.

#include <cstdint>
#include <cstring>

#include "setup/ui/config_term.h"
#include "setup/ui/tool_screen.h"

namespace setup::ui {

// Роли цветов меню; палитра, общая с экранами инструментов, - в
// tool_screen.h. Цвет: чернила | бумага << 3.
constexpr uint8_t kAttrNormal  = kToolInk;    // белый по синему
constexpr uint8_t kAttrDim     = 0x08;        // недоступное: чёрный по синему
constexpr uint8_t kAttrChanged = kToolYellow; // изменённое значение
constexpr uint8_t kAttrSubmenu = kToolCyan;   // знак подменю, шапка таблицы
constexpr uint8_t kAttrBar     = kToolBar;    // полоса курсора: красный по жёлтому
constexpr uint8_t kAttrBarDim  = 0x30;        // полоса на недоступном: чёрный по жёлтому
constexpr uint8_t kAttrCell    = kToolAlert;  // выбранная ячейка, строка окна: белый по красному
constexpr uint8_t kAttrArrow   = 0x10;        // стрелки выбранной строки окна: чёрный по красному
constexpr uint8_t kAttrDialog  = 0x38;        // окно: чёрный по серому

// Десятичное без ведущих нулей в buf (до 11 знаков с нулём); вернёт buf.
inline const char* number(uint32_t v, char* buf) {
    char tmp[12];
    uint32_t n = 0;
    do {
        tmp[n++]  = static_cast<char>('0' + v % 10u);
        v        /= 10u;
    } while (v != 0);
    for (uint32_t i = 0; i < n; ++i) {
        buf[i] = tmp[n - 1u - i];
    }
    buf[n] = 0;
    return buf;
}

// Первая клетка внутри рамки.
constexpr uint32_t kFrameX = 1;

// Строки экрана.
constexpr uint32_t kRowFrameTop = 1;
constexpr uint32_t kRowList     = 2;
constexpr uint32_t kListRows    = 16;
constexpr uint32_t kRowSep      = 18;
constexpr uint32_t kRowHelp     = 19;
constexpr uint32_t kHelpRows    = 3;
constexpr uint32_t kRowFrameBot = 22;
constexpr uint32_t kRowFoot     = 23;
constexpr uint32_t kInner       = 30;

// Знаки CP866.
constexpr uint8_t kChSelLeft  = 0x10;
constexpr uint8_t kChSelRight = 0x11;
constexpr uint8_t kChUp       = 0x18;
constexpr uint8_t kChDown     = 0x19;
constexpr uint8_t kChRight    = 0x1a;
constexpr uint8_t kChLeft     = 0x1b;
constexpr uint8_t kChV        = 0xba;
constexpr uint8_t kChH        = 0xcd;
constexpr uint8_t kChTl       = 0xc9;
constexpr uint8_t kChTr       = 0xbb;
constexpr uint8_t kChBl       = 0xc8;
constexpr uint8_t kChBr       = 0xbc;
constexpr uint8_t kChVl       = 0xc7;
constexpr uint8_t kChVr       = 0xb6;
constexpr uint8_t kChH1       = 0xc4;

// Окно: тело с этой строки от верха рамки.
constexpr uint32_t kDlgBody = 3;

// Вывод в сетку: место, цвет, сдвиг вправо без переноса.
struct Pen {
    TermGrid& g;
    uint32_t x   = 0;
    uint32_t y   = 0;
    uint8_t attr = kAttrNormal;
    void at(uint32_t nx, uint32_t ny) {
        x = nx;
        y = ny;
    }
    void putc(uint8_t c) {
        if (x < kTermCols && y < kTermRows) {
            g.ch[y][x] = c;
            g.at[y][x] = attr;
        }
        ++x;
    }
    void repeat(uint8_t c, uint32_t n) {
        while (n-- != 0) {
            putc(c);
        }
    }
    void spaces(uint32_t n) { repeat(' ', n); }
    // Не длиннее n; возвращает выведенное.
    uint32_t puts_max(const char* s, uint32_t n) {
        uint32_t k = 0;
        for (; s != nullptr && s[k] != 0 && k < n; ++k) {
            putc(static_cast<uint8_t>(s[k]));
        }
        return k;
    }
    void puts_pad(const char* s, uint32_t n) { spaces(n - puts_max(s, n)); }
    void attr_run(uint32_t nx, uint32_t ny, uint32_t n, uint8_t a) {
        for (uint32_t i = 0; i < n && nx + i < kTermCols; ++i) {
            g.at[ny][nx + i] = a;
        }
    }
};

inline uint32_t len_of(const char* s) {
    return s == nullptr ? 0u : static_cast<uint32_t>(std::strlen(s));
}

void frame_row(Pen& p, uint32_t y, uint8_t l, uint8_t r, uint8_t fill);

// Строка списка: 30 знаков с x = 1.
struct RowBuf {
    char b[kInner];
    void clear() { std::memset(b, ' ', sizeof(b)); }
    // Строку с индекса e, не длиннее n; возвращает число записанных знаков.
    uint32_t left(const char* s, uint32_t e, uint32_t n) {
        uint32_t k = 0;
        for (; s != nullptr && s[k] != 0 && k < n && e + k < kInner; ++k) {
            b[e + k] = s[k];
        }
        return k;
    }
    void print(Pen& p, uint32_t y, uint8_t a) {
        p.attr = a;
        p.at(kFrameX, y);
        for (char c : b) {
            p.putc(static_cast<uint8_t>(c));
        }
    }
};

// Окно: рамка, заголовок по центру, черта, пустые строки, низ.
struct Box {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
    void place(uint32_t width, uint32_t height) {
        w = width;
        h = height;
        x = (kTermCols - w) / 2u;
        y = (kTermRows - h) / 2u;
    }
    void draw(Pen& p, const char* title) const;
};

// Нижняя строка экрана: подсказка клавиш.
void footer(Pen& p, const char* s);

// Длина строки текста s шириной width: до '\n' или конца текста; слово, что
// не влезло, уходит на следующую строку (перенос по последнему пробелу).
uint32_t wrap_len(const char* s, uint32_t width);

} // namespace setup::ui