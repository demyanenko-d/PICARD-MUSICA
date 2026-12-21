// SPDX-License-Identifier: MIT
#include "setup/tools/tool_psram.h"

#include "platform/board_info.h"
#include "platform/mono_time.h"
#include "util/log_history.h"

#include "core/memory/psram_store.h"

namespace setup::tools {

using namespace ui;

using machine::config::kPsramClockCount;
using machine::config::kPsramClockDiv;

namespace {

constexpr uint32_t kPsramPerTurn    = 16384;    // обращений за оборот цикла, около 3 мс
constexpr uint32_t kPsramQuickWords = 1u << 16; // сплошные шаги подбора: 256 КБ
constexpr uint32_t kPsramSeed       = 0x2545f491u;
// Затравка подбора - своя у каждой пары частота-сдвиг (сдвигов меньше 8);
// у полного теста - своя у каждого прохода (золотое сечение 2^32).
constexpr uint32_t kSeedStride    = 8;
constexpr uint32_t kGoldenRatio32 = 0x9e3779b9u;
static_assert(machine::config::kPsramRxMax < kSeedStride, "the seeds of two clocks do not overlap");

// Частоты - от быстрой: берётся первая, на которой прошёл хоть один сдвиг.
// Сдвиг - середина самого широкого окна; узкое окно проверяет полный тест.
void pick_best(PsramView& v) {
    for (uint32_t c = 0; c < kPsramClockCount; ++c) {
        uint32_t run   = 0;
        uint32_t width = 0;
        uint32_t hi    = 0;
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
    const PsramPhase ph = st_.view.phase;
    return ph == PsramPhase::Search || ph == PsramPhase::Full;
}

void PsramTool::restore() {
    st_.mem.sync();
    platform::psram_timing_set({st_.view.now_div, st_.view.now_rx});
    util::log_history_pause(false);
}

void PsramTool::cell_start() {
    st_.view.grid[st_.clock][st_.rx - kPsramRxFirst] = PsramCell::Run;
    platform::psram_timing_set({kPsramClockDiv[st_.clock], static_cast<uint8_t>(st_.rx)});
    util::mem_test_start(st_.test, st_.words, kPsramQuickWords, kPsramSeed + st_.clock * kSeedStride + st_.rx);
}

void PsramTool::full_start(uint8_t div, uint8_t rx) {
    st_.view.phase    = PsramPhase::Full;
    st_.view.full_div = div;
    st_.view.full_rx  = rx;
    platform::psram_timing_set({div, rx});
    util::mem_test_start(st_.test, st_.words, st_.words, kPsramSeed ^ (st_.view.passes * kGoldenRatio32));
}

void PsramTool::open(ToolScreen& scr) {
    st_                               = State{};
    const platform::PsramTestWindow w = platform::psram_test_window();
    const platform::PsramTiming now   = platform::psram_timing();
    st_.mem                           = {w.cached, w.direct};
    // Хвост чипа - образы ПЗУ, ждущие SAVE, и история журнала: узор теста
    // его не трогает.
    st_.words           = soundsinth::memory::kRomStageOffset / 4u;
    st_.view.sys_hz     = platform::board_info().sys_hz;
    st_.view.chip_bytes = w.bytes;
    st_.view.now_div    = now.clkdiv;
    st_.view.now_rx     = now.rxdelay;
    tool_render_psram(scr, st_.view);
}

// Новый прогон: результаты прошлого заново, тайминг с загрузки остаётся.
void PsramTool::begin(ToolScreen& scr, bool nonstop) {
    if (busy() || st_.words == 0) return;
    // Тест меняет тайминг PSRAM: задача логгера уходит из PSRAM до первой
    // смены тайминга.
    util::log_history_pause(true);
    const PsramView keep = st_.view;
    st_.view             = PsramView{};
    st_.view.sys_hz      = keep.sys_hz;
    st_.view.chip_bytes  = keep.chip_bytes;
    st_.view.now_div     = keep.now_div;
    st_.view.now_rx      = keep.now_rx;
    st_.view.nonstop     = nonstop;
    st_.errors           = 0;
    if (nonstop) {
        full_start(st_.view.now_div, st_.view.now_rx);
    } else {
        st_.view.phase = PsramPhase::Search;
        st_.clock      = 0;
        st_.rx         = kPsramRxFirst;
        cell_start();
    }
    scr.state(ToolState::Busy);
    tool_render_psram(scr, st_.view);
    scr.publish();
}

void PsramTool::stop() {
    if (!busy()) return;
    st_.view.phase = PsramPhase::Stopped;
    restore();
}

void PsramTool::key(ToolScreen& scr, uint8_t k) {
    if (k == kToolKeyEsc && busy()) {
        stop();
        scr.state(ToolState::Ready);
        tool_render_psram(scr, st_.view);
        scr.publish();
    }
    if (k == kToolKeyEnter) begin(scr, false);
    if (k == kToolKeySpace) begin(scr, true);
}

void PsramTool::done(ToolScreen& scr) {
    st_.view.phase = PsramPhase::Done;
    restore();
    scr.state(ToolState::Ready);
}

void PsramTool::step(ToolScreen& scr) {
    if (!busy()) return;
    const bool finished = util::mem_test_step(st_.test, st_.mem, kPsramPerTurn);
    PsramView& v        = st_.view;
    if (v.phase == PsramPhase::Search) {
        if (finished) {
            v.grid[st_.clock][st_.rx - kPsramRxFirst] = st_.test.errors == 0 ? PsramCell::Pass : PsramCell::Fail;
            if (++st_.rx >= kPsramRxFirst + kPsramRxCells) {
                st_.rx = kPsramRxFirst;
                ++st_.clock;
            }
            if (st_.clock < kPsramClockCount) {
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
        if (st_.errors == 0 && st_.test.errors != 0) v.first = st_.test.first;
        v.errors    = st_.errors + st_.test.errors;
        v.bad_bits |= st_.test.bad_bits;
        v.step      = st_.test.step;
        v.permille  = util::mem_test_permille(st_.test);
        if (finished) {
            st_.errors = v.errors;
            ++v.passes;
            if (v.nonstop) {
                full_start(v.full_div, v.full_rx);
            } else {
                done(scr);
            }
        }
    }
    if (!tool_due(st_.drawn_ms, kToolRedrawMs, finished)) return;
    tool_render_psram(scr, v);
    scr.publish();
}

} // namespace setup::tools