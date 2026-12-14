// SPDX-License-Identifier: MIT
#pragma once

// Экран TOOLS проверки звукового выхода: генератор мимо шины; сигнал,
// частота, уровень и каналы стрелками, Enter - пуск и стоп.

#include "setup/tools/tool.h"
#include "setup/tools/tools_view.h"

namespace setup::tools {

class AudioTool final : public Tool {
public:
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void stop() override;

private:
    AudioView view_{};
};

} // namespace setup::tools