// SPDX-License-Identifier: MIT
#include "setup/config_term_service.h"

#include <new>

#include "devices/hid/usb_map.h"

#include "machine/config/config_service.h"

namespace setup {

using namespace ui;

namespace {

struct TermMem {
    ConfigUi ui;
    TermGrid grid;
    uint32_t drawn;     // stamp() выложенного кадра
    uint32_t rendered;  // stamp() кадра в grid
    uint8_t rom_starts; // счётчик стартов ПЗУ, при котором выложен кадр

    // Следующий кадр - целиком: отметка выложенного заведомо не совпадёт.
    void force_redraw() { drawn = ui.stamp() - 1u; }
};

static_assert(sizeof(TermMem) <= kTermMemBytes, "the menu fits its block");

// Блок до config_term_begin - сырой, после - меню.
TermMem* s_mem = nullptr;
bool s_on      = false;

const ConfigUiHost kHost{
    &devices::hid::usb_map_capture_arm,
    &devices::hid::usb_map_capture_cancel,
    &devices::hid::usb_map_capture_take,
};

} // namespace

void config_term_reserve(void* mem) {
    s_mem = static_cast<TermMem*>(mem);
}

bool config_term_begin(uint8_t* page) {
    if (s_mem == nullptr) return false;
    term_page_init(page);
    tool_area_reset(page);
    s_mem = new (s_mem) TermMem();
    s_on  = true;
    s_mem->ui.start(machine::config::settings(), kHost, reinterpret_cast<ToolArea*>(page + kToolOffset));
    s_mem->force_redraw();
    s_mem->rendered   = s_mem->drawn; // grid ещё не построен
    s_mem->rom_starts = page[kTermStartsAt];
    return true;
}

bool config_term_on() {
    return s_on;
}

ConfigUiExit config_term_serve(uint8_t* page) {
    if (!s_on) return ConfigUiExit::None;
    ConfigUi& ui = s_mem->ui;
    uint8_t k    = 0;
    while (term_key(page, k)) {
        ui.key(k);
    }
    ui.poll();
    // Машину сбросили: ПЗУ стартовало заново с пустым экраном - кадр целиком.
    const uint8_t starts = *static_cast<volatile uint8_t*>(page + kTermStartsAt);
    if (starts != s_mem->rom_starts) {
        s_mem->rom_starts = starts;
        s_mem->force_redraw();
        term_resend(page);
    }
    // Кадр строится, когда экран сменился; не выложен (ПЗУ ещё выводит
    // прошлый) - на следующем обороте выкладывается готовый.
    const uint32_t stamp = ui.stamp();
    if (stamp != s_mem->drawn) {
        if (stamp != s_mem->rendered) {
            ui.render(s_mem->grid);
            s_mem->rendered = stamp;
        }
        if (term_publish(page, s_mem->grid)) s_mem->drawn = stamp;
    }
    return ui.exit();
}

const machine::config::Settings& config_term_draft() {
    return s_mem->ui.draft();
}

} // namespace setup
