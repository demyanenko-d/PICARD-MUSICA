// SPDX-License-Identifier: MIT
#include "setup/ui/tool_screen.h"

#include <atomic>
#include <cstdio>
#include <cstring>

namespace setup::ui {

namespace {
uint8_t* s_file_buffer = nullptr;
} // namespace

void tool_file_buffer_set(uint8_t* buf) {
    s_file_buffer = buf;
}

uint8_t* tool_file_buffer() {
    return s_file_buffer;
}

void ToolScreen::file_ask(ToolFile op, uint8_t kind) {
    a_->file_kind   = kind;
    a_->file_result = 0;
    a_->file_op     = static_cast<uint8_t>(op);
}

ToolId ToolScreen::tool() const {
    return static_cast<ToolId>(a_->tool);
}

bool ToolScreen::key(uint8_t& k, ToolId mine) {
    volatile ToolArea& a = *a_;
    const uint8_t ack    = a.ack;
    const uint8_t req    = a.req;
    if (ack == req) return false;
    // Инструмент и ячейку писатель кладёт раньше счётчика.
    std::atomic_thread_fence(std::memory_order_acquire);
    if (static_cast<ToolId>(a.tool) != mine) return false;
    k = a.keys[ack % kToolKeySlots];
    // Ячейка прочитана до того, как писатель увидит её свободной.
    std::atomic_thread_fence(std::memory_order_release);
    a.ack = static_cast<uint8_t>(ack + 1u);
    return true;
}

void ToolScreen::clear() {
    std::memset(a_->text, ' ', sizeof(a_->text));
    std::memset(a_->attr, kToolInk, sizeof(a_->attr));
    a_->cur_row  = kToolNoCursor;
    a_->cur_len  = 0;
    a_->box_rows = 0;
    a_->title[0] = 0;
}

void ToolScreen::title(const char* s) {
    std::snprintf(a_->title, sizeof(a_->title), "%s", s);
}

void ToolScreen::put(uint32_t line, const char* s, uint8_t attr) {
    if (line >= kToolLines) return;
    char* row = a_->text[line];
    std::memset(row, ' ', kToolCols);
    for (uint32_t n = 0; s != nullptr && s[n] != 0 && n < kToolTextCols; ++n) {
        const auto c = static_cast<uint8_t>(s[n]);
        row[1u + n]  = ascii_or_q(c);
    }
    a_->attr[line] = attr;
}

void ToolScreen::vputf(uint32_t line, uint8_t attr, const char* fmt, va_list ap) {
    char buf[kToolCols + 1];
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    put(line, buf, attr);
}

void ToolScreen::putf(uint32_t line, uint8_t attr, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vputf(line, attr, fmt, ap);
    va_end(ap);
}

void ToolScreen::row(uint32_t line, uint8_t attr, const char* label, const char* fmt, ...) {
    char buf[kToolCols + 1];
    const int n = std::snprintf(buf, sizeof(buf), "%-*s", static_cast<int>(kToolLabelCols), label);
    va_list ap;
    va_start(ap, fmt);
    if (n >= 0 && static_cast<uint32_t>(n) < sizeof(buf)) std::vsnprintf(buf + n, sizeof(buf) - static_cast<uint32_t>(n), fmt, ap);
    va_end(ap);
    put(line, buf, attr);
}

void ToolScreen::hint(const char* text, uint8_t attr) {
    const char* s = text != nullptr ? text : "";
    for (uint32_t line = kToolHintLine; line < kToolLines; ++line) {
        while (*s == ' ') {
            ++s;
        }
        uint32_t len = 0, cut = 0;
        while (s[len] != 0 && s[len] != '\n' && len < kToolTextCols) {
            if (s[len] == ' ') cut = len;
            ++len;
        }
        // Слово не влезло: перенос по последнему пробелу.
        if (len == kToolTextCols && s[len] != 0 && s[len] != '\n' && s[len] != ' ' && cut != 0) len = cut;
        char buf[kToolTextCols + 1];
        std::memcpy(buf, s, len);
        buf[len] = 0;
        put(line, buf, attr);
        s += len;
        if (*s == '\n') ++s;
    }
}

void ToolScreen::progress(uint32_t line, uint32_t done, uint32_t total) {
    constexpr uint32_t kBar = kToolTextCols - 8u; // [ ] и " 100%"
    const uint32_t pct      = total == 0 ? 100u : static_cast<uint32_t>(static_cast<uint64_t>(done) * 100u / total);
    const uint32_t fill     = pct * kBar / 100u;
    char buf[kToolCols + 1];
    buf[0] = '[';
    for (uint32_t i = 0; i < kBar; ++i) {
        buf[1 + i] = i < fill ? '#' : '.';
    }
    std::snprintf(buf + 1 + kBar, sizeof(buf) - 1 - kBar, "] %3u%%", static_cast<unsigned>(pct));
    put(line, buf, kToolYellow);
}

void ToolScreen::cursor(uint32_t line, uint32_t col, uint32_t len) {
    a_->cur_row = static_cast<uint8_t>(line);
    a_->cur_col = static_cast<uint8_t>(col + 1u);
    a_->cur_len = static_cast<uint8_t>(len);
}

void ToolScreen::box(uint32_t top, uint32_t rows, uint32_t sel) {
    a_->box_top  = static_cast<uint8_t>(top);
    a_->box_rows = static_cast<uint8_t>(rows);
    a_->box_sel  = static_cast<uint8_t>(sel);
}

void ToolScreen::no_cursor() {
    a_->cur_row = kToolNoCursor;
}

void ToolScreen::state(ToolState s) {
    a_->state = static_cast<uint8_t>(s);
}

ToolState ToolScreen::state() const {
    return static_cast<ToolState>(a_->state);
}

void ToolScreen::publish() {
    // Текст раньше счётчика: меню читает их в обратном порядке.
    std::atomic_thread_fence(std::memory_order_release);
    *static_cast<volatile uint8_t*>(&a_->upd) = static_cast<uint8_t>(a_->upd + 1u);
}

void tool_area_reset(uint8_t* page) {
    std::memset(page + kToolOffset, 0, sizeof(ToolArea));
    ToolScreen scr(page);
    scr.clear();
}

} // namespace setup::ui