// SPDX-License-Identifier: MIT
// Экран TOOLS "GAMEPAD PROFILES": геймпады с шины, копия записи, редактор.
#include <cstring>

#include "platform/mono_time.h"
#include "platform/usb_host.h"

#include "player/config/config_service.h"

#include "setup/tools/tool_pads.h"

namespace setup::tools {

using namespace ui;

using devices::hid::PadKind;

namespace {

constexpr uint32_t kPadsRedrawMs = 50;

} // namespace

// Геймпады HID и Xbox - в live_.
uint32_t PadsTool::live() {
    platform::UsbPad pads[kPadLiveMax];
    const uint32_t n = platform::usb_host_pads(pads, kPadLiveMax);
    for (uint32_t i = 0; i < n; ++i) {
        live_[i] = PadLive{pads[i].vid, pads[i].pid, pads[i].serial_crc, pads[i].present, pads[i].pressed, static_cast<PadKind>(pads[i].kind)};
    }
    return n;
}

// Экран заново; ESC вне меню и при ожидании кнопки принадлежит редактору.
void PadsTool::show(ToolScreen& scr, uint32_t n) {
    scr.state(editor_.holds_esc() ? ToolState::Busy : ToolState::Ready);
    editor_.render(scr, live_, n);
}

void PadsTool::open(ToolScreen& scr) {
    // Копия берётся один раз: повторное открытие экрана видит свою правку.
    // Запись прежней прошивки короче: хвост - нули, системных кнопок нет.
    uint32_t bytes        = 0;
    const uint8_t* stored = player::config::pads_stored(&bytes);
    if (stored == nullptr) bytes = 0;
    if (!pads_ready_) {
        std::memset(&pads_, 0, sizeof(pads_));
        if (stored != nullptr) std::memcpy(&pads_, stored, bytes < sizeof(pads_) ? bytes : sizeof(pads_));
        pads_ready_ = true;
    }
    editor_.open(&pads_, stored, bytes, file_);
    tool_file_buffer_set(file_);
    const uint32_t n = live();
    editor_.watch(live_, n);
    show(scr, n);
}

void PadsTool::key(ToolScreen& scr, uint8_t k) {
    const uint32_t n   = live();
    const bool changed = k == kToolKeyFile ? editor_.file_done(scr.file_result(), live_, n) : editor_.key(k, live_, n);
    if (changed) player::config::pads_edit_set(reinterpret_cast<const uint8_t*>(&pads_));
    uint8_t kind = 0;
    if (const ToolFile op = editor_.file_request(kind); op != ToolFile::None) scr.file_ask(op, kind);
    if (editor_.closed()) {
        scr.state(ToolState::Closed);
        scr.publish();
        return;
    }
    show(scr, n);
    scr.publish();
}

void PadsTool::step(ToolScreen& scr) {
    const uint32_t now = platform::mono_ms();
    if (now - drawn_ms_ < kPadsRedrawMs) return;
    drawn_ms_        = now;
    const uint32_t n = live();
    if (!editor_.watch(live_, n)) return;
    // Кнопкой геймпада назначаются системная и сочетания.
    if (editor_.dirty()) player::config::pads_edit_set(reinterpret_cast<const uint8_t*>(&pads_));
    show(scr, n);
    scr.publish();
}

} // namespace setup::tools