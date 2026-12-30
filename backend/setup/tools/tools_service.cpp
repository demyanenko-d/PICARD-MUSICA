// SPDX-License-Identifier: MIT
#include "setup/tools/tools_service.h"

#include <new>
#include <iterator>

#include "platform/mono_time.h"

#include "devices/hid/usb_map.h"
#include "devices/storage/volumes.h"

#include "setup/ui/tool_screen.h"
#include "setup/tools/tool.h"
#include "setup/tools/tool_audio.h"
#include "setup/tools/tool_bt.h"
#include "setup/tools/tool_check.h"
#include "setup/tools/tool_hid.h"
#include "setup/tools/tool_info.h"
#include "setup/tools/tool_log.h"
#include "setup/tools/tool_pads.h"
#include "setup/tools/tool_psram.h"
#include "setup/tools/tool_speed.h"

namespace setup::tools {

using namespace ui;

namespace {

using devices::hal::Medium;
namespace storage = devices::storage;

// Утилиты и их буферы - в TrackScratch: трека в режиме конфигуратора нет,
// в рабочей прошивке утилиты не стоят ни байта ОЗУ.
struct ToolMem {
    ToolBufs bufs;
    CardInfoTool card_info{bufs};
    BoardInfoTool board_info;
    UsbInfoTool usb_info;
    CheckTool card_check{bufs, Medium::Card};
    CheckTool usb_check{bufs, Medium::Usb};
    SpeedTool speed{bufs};
    HidTool hid{bufs};
    PsramTool psram;
    AudioTool audio;
    PadsTool pads;
    BtTool bt;
    LogSaveTool log_usb{bufs, storage::kVolumeUsb};
    LogSaveTool log_card{bufs, storage::kVolumeCard};

    // Утилита экрана t; nullptr - экрана здесь нет (терминал Wi-Fi - Core0).
    Tool* of(ToolId t) {
        Tool* const by_id[] = {nullptr, &card_info, &board_info, &usb_info, &card_check, &usb_check, nullptr,  &speed,
                               &hid,    &psram,     &audio,      &pads,     &log_usb,    &bt,        &log_card};
        static_assert(std::size(by_id) == kToolCount, "one tool per ToolId");
        const auto i = static_cast<uint8_t>(t);
        return i < kToolCount ? by_id[i] : nullptr;
    }
};

static_assert(sizeof(ToolMem) <= kToolMemBytes, "the tools fit their block");

// Занята при первом экране и дальше не сходит.
ToolMem* s_mem = nullptr;
ToolId s_open  = ToolId::None; // экран, который ведёт Core1

bool tool_mem_take(soundsinth::memory::TrackScratch& scratch) {
    if (s_mem == nullptr) {
        uint8_t* p = soundsinth::memory::scratch_take(scratch, soundsinth::memory::Scratch::Tools, sizeof(ToolMem));
        if (p != nullptr) s_mem = new (p) ToolMem();
    }
    return s_mem != nullptr;
}

// Открытую утилиту остановить без отрисовки: Close, Del, Open без Close и
// уход на экран другого ядра.
void close_open() {
    if (Tool* t = s_mem->of(s_open); t != nullptr) t->stop();
    s_open = ToolId::None;
}

void serve(uint8_t* page, soundsinth::memory::TrackScratch& scratch) {
    ToolScreen scr(page);
    const ToolId tool = scr.tool();
    if (tool == ToolId::None || tool_on_wifi_core(tool)) {
        // Close и Open забрало другое ядро: идущее здесь - остановить.
        if (s_open != ToolId::None && s_mem != nullptr) close_open();
        s_open = ToolId::None;
        return;
    }
    // Без памяти инструментов экранов нет: состояние живёт в ней.
    if (!tool_mem_take(scratch)) {
        uint8_t key = 0;
        while (scr.key(key, tool)) {
            if (key != kToolKeyOpen) continue;
            scr.clear();
            scr.put(0, "NO MEMORY FOR THE TOOLS", kToolAlert);
            scr.state(ToolState::Ready);
            scr.publish();
        }
        s_open = ToolId::None;
        return;
    }
    Tool* const t = s_mem->of(tool);
    uint8_t k     = 0;
    while (scr.key(k, tool)) {
        if (k == kToolKeyOpen) {
            // Open без Close: идущее - остановить, иначе остаются тон, пауза
            // журнала и тайминг теста.
            close_open();
            s_open = tool;
            scr.state(ToolState::Ready);
            if (t != nullptr) {
                t->open(scr);
            } else {
                scr.clear();
            }
            scr.publish();
            continue;
        }
        if (k == kToolKeyClose) {
            close_open();
            continue;
        }
        if (s_open == ToolId::None || t == nullptr) continue;
        if (k == kToolKeyDel && !t->all_keys()) {
            // Забой - назад, как ESC: ввода на этих экранах нет.
            close_open();
            scr.state(ToolState::Closed);
            scr.publish();
            continue;
        }
        t->key(scr, k);
        // Утилита сама закрыла экран.
        if (scr.state() == ToolState::Closed) s_open = ToolId::None;
    }
    if (s_open == ToolId::None || t == nullptr) return;
    t->step(scr);
}

} // namespace

void tools_serve(uint8_t* page, soundsinth::memory::TrackScratch& scratch) {
    serve(page, scratch);
    // Редактор геймпадов видит нажатия, машина - нет.
    devices::hid::pad_gamepad_mute(s_open == ToolId::PadMap);
}

} // namespace setup::tools