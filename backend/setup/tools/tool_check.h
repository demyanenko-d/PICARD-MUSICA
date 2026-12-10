// SPDX-License-Identifier: MIT
#pragma once

// Экран TOOLS проверки тома FAT на карте или флешке: свободное место
// пересчётом FAT, сверка FSINFO и копий FAT; Enter пишет посчитанное в
// FSINFO.

#include "setup/tools/tool.h"
#include "setup/tools/tools_view.h"

namespace setup::tools {

class CheckTool final : public Tool {
public:
    CheckTool(ToolBufs& b, devices::hal::Medium m) : b_(b), medium_(m) {}
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;

private:
    void render(ui::ToolScreen& scr);

    ToolBufs& b_;
    const devices::hal::Medium medium_;
    CheckView view_{};
    uint32_t t0_       = 0;
    uint32_t drawn_ms_ = 0;
};

} // namespace setup::tools