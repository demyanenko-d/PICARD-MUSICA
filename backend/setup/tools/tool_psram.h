// SPDX-License-Identifier: MIT
#pragma once

// Экран TOOLS теста PSRAM. Тест пишет весь чип, с историей журнала и
// зоной образов ПЗУ, и меняет тайминг окна; в конце - тайминг с загрузки.
// Enter - подбор частоты и сдвига выборки, затем весь чип на лучшей паре;
// пробел - весь чип по кругу на нынешнем тайминге до ESC.

#include "platform/psram_tune.h"

#include "util/mem_test.h"

#include "setup/tools/tool.h"
#include "setup/tools/tools_view.h"

namespace setup::tools {

class PsramTool final : public Tool {
public:
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;
    void stop() override;

private:
    // Окно PSRAM для теста: слова, байты и полуслова мимо кэша, слова через кэш.
    struct Mem {
        uint8_t* cached;
        uint8_t* direct;
        uint32_t rd(uint32_t w) const { return reinterpret_cast<volatile uint32_t*>(direct)[w]; }
        void wr(uint32_t w, uint32_t v) { reinterpret_cast<volatile uint32_t*>(direct)[w] = v; }
        void wr8(uint32_t b, uint8_t v) { reinterpret_cast<volatile uint8_t*>(direct)[b] = v; }
        void wr16(uint32_t h, uint16_t v) { reinterpret_cast<volatile uint16_t*>(direct)[h] = v; }
        uint32_t rd_cached(uint32_t w) const { return reinterpret_cast<volatile uint32_t*>(cached)[w]; }
        void wr_cached(uint32_t w, uint32_t v) { reinterpret_cast<volatile uint32_t*>(cached)[w] = v; }
        void sync() { platform::psram_test_sync(); }
    };
    struct State {
        PsramView view;
        util::MemTest test;
        Mem mem;
        uint32_t words;
        uint32_t clock; // клетка подбора
        uint32_t rx;
        uint32_t errors; // прошлых проходов
        uint32_t drawn_ms;
    };

    bool busy() const;
    void restore();
    void cell_start();
    void full_start(uint8_t div, uint8_t rx);
    void begin(ui::ToolScreen& scr, bool nonstop);
    void done(ui::ToolScreen& scr);

    State st_{};
};

} // namespace setup::tools