// SPDX-License-Identifier: MIT
#pragma once

// Экран TOOLS теста частоты карты. Частоты по возрастанию; на каждой -
// пачки CMD18 и одиночные чтения по одним и тем же местам карты, мимо
// кэша носителя. Сверка - свёрткой прочитанного с первой частотой без
// сбоев чтения. Потом частота из настроек.

#include "setup/tools/tool.h"
#include "setup/tools/tools_view.h"

namespace setup::tools {

// Частота карты - снова из настроек.
void tool_sd_clock_restore();

class SpeedTool final : public Tool {
public:
    explicit SpeedTool(ToolBufs& b) : b_(b) {}
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;
    void stop() override;

private:
    uint32_t skip_unsupported(uint32_t row);
    void start_row(uint32_t row);
    void halt(ui::ToolScreen& scr);

    ToolBufs& b_;
    SpeedView view_{};
    uint32_t row_      = 0; // частота в работе
    uint32_t step_     = 0; // чтение в ней
    uint32_t rnd_      = 0; // место следующего чтения
    uint32_t hash_     = 0; // свёртка прочитанного
    uint32_t ref_      = 0; // она же на первой чистой строке
    bool has_ref_      = false;
    uint32_t fails_    = 0; // неудачных чтений
    uint32_t faults0_  = 0;
    uint32_t run_us_   = 0; // время пачек
    uint32_t drawn_ms_ = 0;
};

} // namespace setup::tools