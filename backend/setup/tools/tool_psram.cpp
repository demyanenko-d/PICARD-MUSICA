// SPDX-License-Identifier: MIT
#include "setup/tools/tool_psram.h"

#include "platform/board_info.h"
#include "platform/mono_time.h"
#include "util/log_history.h"

#include "core/memory/psram_store.h"

namespace setup::tools {

using namespace ui;

using player::config::kPsramClockCount;
using player::config::kPsramClockDiv;

namespace {

constexpr uint32_t kPsramPerTurn    = 16384;    // обращений за оборот цикла, около 3 мс
constexpr uint32_t kPsramQuickWords = 1u << 16; // сплошные шаги подбора: 256 КБ
constexpr uint32_t kPsramSeed       = 0x2545f491u;

// Частоты - от быстрой: берётся первая, на которой прошёл хоть один сдвиг.
// Сдвиг - середина самого широкого окна; узкое окно проверяет полный тест.
void pick_best(PsramView& v) {
    for (uint32_t c = 0; c < kPsramClockCount; ++c) {
        uint32_t run = 0, width = 0, hi = 0;
        for (uint32_t r = 0; r < kPsramRxCells; ++r) {
            run = v.grid[c][r] == PsramCell::Pass ? run + 1u : 0u;
            if (run > width) {
                width = run;
                hi    = r;
            }
        }
        if (width == 0) continue;
        v.has_best   = true;
        v.best_clock = static_cast<uint8_t>(c);
        v.best_rx    = static_cast<uint8_t>(kPsramRxFirst + hi - (width - 1u) / 2u);
        return;
    }
}

} // namespace

bool PsramTool::busy() const {
    const PsramPhase ph = s_.view.phase;
    return ph == PsramPhase::Search || ph == PsramPhase::Full;
}

void PsramTool::restore() {
    s_.mem.sync();
    platform::psram_timing_set({s_.view.now_div, s_.view.now_rx});
    util::log_history_pause(false);
}

void PsramTool::cell_start() {
    s_.view.grid[s_.clock][s_.rx - kPsramRxFirst] = PsramCell::Run;
    platform::psram_timing_set({kPsramClockDiv[s_.clock], static_cast<uint8_t>(s_.rx)});
    util::mem_test_start(s_.test, s_.words, kPsramQuickWords, kPsramSeed + s_.clock * 8u + s_.rx);
}

void PsramTool::full_start(uint8_t div, uint8_t rx) {
    s_.view.phase    = PsramPhase::Full;
    s_.view.full_div = div;
    s_.view.full_rx  = rx;
    platform::psram_timing_set({div, rx});
    util::mem_test_start(s_.test, s_.words, s_.words, kPsramSeed ^ (s_.view.passes * 0x9e3779b9u));
}

void PsramTool::open(ToolScreen& scr) {
    s_                                = State{};
    const platform::PsramTestWindow w = platform::psram_test_window();
    const platform::PsramTiming now   = platform::psram_timing();
    s_.mem                            = {w.cached, w.direct};
    // Хвост чипа - образы ПЗУ, ждущие SAVE, и история журнала: узор теста
    // его не трогает.
    s_.words           = soundsinth::memory::kRomStageOffset / 4u;
    s_.view.sys_hz     = platform::board_info().sys_hz;
    s_.view.chip_bytes = w.bytes;
    s_.view.now_div    = now.clkdiv;
    s_.view.now_rx     = now.rxdelay;
    tool_render_psram(scr, s_.view);
}

// Новый прогон: результаты прошлого заново, тайминг с загрузки остаётся.
void PsramTool::begin(ToolScreen& scr, bool nonstop) {
    if (busy() || s_.words == 0) return;
    // Тест меняет тайминг PSRAM: задача логгера уходит из PSRAM до первой
    // смены тайминга.
    util::log_history_pause(true);
    const PsramView keep = s_.view;
    s_.view              = PsramView{};
    s_.view.sys_hz       = keep.sys_hz;
    s_.view.chip_bytes   = keep.chip_bytes;
    s_.view.now_div      = keep.now_div;
    s_.view.now_rx       = keep.now_rx;
    s_.view.nonstop      = nonstop;
    s_.errors            = 0;
    if (nonstop) {
        full_start(s_.view.now_div, s_.view.now_rx);
    } else {
        s_.view.phase = PsramPhase::Search;
        s_.clock      = 0;
        s_.rx         = kPsramRxFirst;
        cell_start();
    }
    scr.state(ToolState::Busy);
    tool_render_psram(scr, s_.view);
    scr.publish();
}

void PsramTool::stop() {
    if (!busy()) return;
    s_.view.phase = PsramPhase::Stopped;
    restore();
}

void PsramTool::key(ToolScreen& scr, uint8_t k) {
    if (k == kToolKeyEsc && busy()) {
        stop();
        scr.state(ToolState::Ready);
        tool_render_psram(scr, s_.view);
        scr.publish();
    }
    if (k == kToolKeyEnter) begin(scr, false);
    if (k == ' ') begin(scr, true);
}

void PsramTool::done(ToolScreen& scr) {
    s_.view.phase = PsramPhase::Done;
    restore();
    scr.state(ToolState::Ready);
}

void PsramTool::step(ToolScreen& scr) {
    if (!busy()) return;
    const bool finished = util::mem_test_step(s_.test, s_.mem, kPsramPerTurn);
    PsramView& v        = s_.view;
    if (v.phase == PsramPhase::Search) {
        if (finished) {
            v.grid[s_.clock][s_.rx - kPsramRxFirst] = s_.test.errors == 0 ? PsramCell::Pass : PsramCell::Fail;
            if (++s_.rx >= kPsramRxFirst + kPsramRxCells) {
                s_.rx = kPsramRxFirst;
                ++s_.clock;
            }
            if (s_.clock < kPsramClockCount) {
                cell_start();
            } else {
                pick_best(v);
                if (v.has_best) {
                    full_start(kPsramClockDiv[v.best_clock], v.best_rx);
                } else {
                    done(scr);
                }
            }
        }
    } else {
        if (s_.errors == 0 && s_.test.errors != 0) v.first = s_.test.first;
        v.errors    = s_.errors + s_.test.errors;
        v.bad_bits |= s_.test.bad_bits;
        v.step      = s_.test.step;
        v.permille  = util::mem_test_permille(s_.test);
        if (finished) {
            s_.errors = v.errors;
            ++v.passes;
            if (v.nonstop) {
                full_start(v.full_div, v.full_rx);
            } else {
                done(scr);
            }
        }
    }
    if (!finished && platform::mono_ms() - s_.drawn_ms < kToolRedrawMs) return;
    s_.drawn_ms = platform::mono_ms();
    tool_render_psram(scr, v);
    scr.publish();
}

} // namespace setup::tools