// SPDX-License-Identifier: MIT
#pragma once

// Вывод в сетку терминала 32x24: перо, строка списка, окно с рамкой,
// нижняя строка. Цвета - атрибуты Спектрума, рамки - знаки CP866.

#include <cstdint>
#include <cstring>

#include "setup/ui/config_term.h"

namespace setup::ui {

// Цвета: чернила | бумага << 3.
constexpr uint8_t A_N       = 0x0f; // белый по синему
constexpr uint8_t A_DIM     = 0x08; // недоступное: чёрный по синему
constexpr uint8_t A_CHG     = 0x0e; // изменённое значение: жёлтый
constexpr uint8_t A_SUB     = 0x0d; // знак подменю: голубой
constexpr uint8_t A_BAR     = 0x32; // полоса курсора: красный по жёлтому
constexpr uint8_t A_BAR_DIM = 0x30; // полоса на недоступном: чёрный по жёлтому
constexpr uint8_t A_CELL    = 0x17; // выбранная ячейка, строка окна: белый по красному
constexpr uint8_t A_ARROW   = 0x10; // стрелки выбранной строки окна: чёрный по красному
constexpr uint8_t A_DLG     = 0x38; // окно: чёрный по серому
constexpr uint8_t A_HDR     = 0x0d; // шапка таблицы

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
constexpr uint8_t CH_SEL_L = 0x10, CH_SEL_R = 0x11;
constexpr uint8_t CH_UP = 0x18, CH_DOWN = 0x19, CH_RIGHT = 0x1a, CH_LEFT = 0x1b;
constexpr uint8_t CH_V = 0xba, CH_H = 0xcd, CH_TL = 0xc9, CH_TR = 0xbb, CH_BL = 0xc8, CH_BR = 0xbc;
constexpr uint8_t CH_VL = 0xc7, CH_VR = 0xb6, CH_H1 = 0xc4;

// Окно: тело с этой строки от верха рамки.
constexpr uint32_t DLG_BODY = 3;

// Вывод в сетку: место, цвет, сдвиг вправо без переноса.
struct Pen {
    TermGrid& g;
    uint32_t x = 0, y = 0;
    uint8_t attr = A_N;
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
        p.at(1, y);
        for (char c : b) {
            p.putc(static_cast<uint8_t>(c));
        }
    }
};

// Окно: рамка, заголовок по центру, черта, пустые строки, низ.
struct Box {
    uint32_t x = 0, y = 0, w = 0, h = 0;
    void place(uint32_t width, uint32_t height) {
        w = width;
        h = height;
        x = (32u - w) / 2u;
        y = (24u - h) / 2u;
    }
    void draw(Pen& p, const char* title) const;
};

// Нижняя строка экрана: подсказка клавиш.
void footer(Pen& p, const char* s);

} // namespace setup::ui