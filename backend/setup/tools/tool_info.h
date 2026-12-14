// SPDX-License-Identifier: MIT
#pragma once

// Экраны TOOLS сведений: карта, плата, устройства USB.

#include "setup/tools/info_view.h"
#include "setup/tools/tool.h"
#include "setup/tools/tool_log.h"

namespace setup::tools {

// CARD INFO: на открытии тест карты по шагам в журнал (CardTest), затем
// сведения карты и тома. ESC - стоп, Enter - журнал на флешку, пробел -
// тест заново.
class CardInfoTool final : public Tool {
public:
    explicit CardInfoTool(ToolBufs& b) : b_(b) {}
    void open(ui::ToolScreen& scr) override;
    void key(ui::ToolScreen& scr, uint8_t k) override;
    void step(ui::ToolScreen& scr) override;
    void stop() override;

private:
    void facts();
    void show(ui::ToolScreen& scr);

    ToolBufs& b_;
    CardTest test_;
    CardFacts card_{};
    devices::storage::FatVolume vol_{};
    bool vol_valid_ = false;
};

// Время работы меняется само: экран заново раз в секунду.
class BoardInfoTool final : public Tool {
public:
    void open(ui::ToolScreen& scr) override;
    void step(ui::ToolScreen& scr) override;

private:
    uint32_t drawn_ms_ = 0;
};

// Список устройств меняется сам: так же раз в секунду.
class UsbInfoTool final : public Tool {
public:
    void open(ui::ToolScreen& scr) override;
    void step(ui::ToolScreen& scr) override;

private:
    uint32_t drawn_ms_ = 0;
};

} // namespace setup::tools