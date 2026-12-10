// SPDX-License-Identifier: MIT
#include "setup/tools/tool_speed.h"

#include "platform/mono_time.h"

#include "util/fnv1a.h"

#include "devices/sd/card_protocol.h"

#include "player/config/config_service.h"

namespace setup::tools {

using namespace ui;

namespace hal = devices::hal;
namespace sd  = devices::sd;
using player::config::kSdSpeedCount;
using player::config::kSdSpeedHz;

namespace {

constexpr uint32_t kSpeedRuns     = 256; // пачек на частоту
constexpr uint32_t kSpeedSingles  = 512; // одиночных чтений на частоту
constexpr uint32_t kSpeedSteps    = kSpeedRuns + kSpeedSingles;
constexpr uint32_t kSpeedPerTurn  = 4; // чтений за оборот цикла
constexpr uint32_t kSpeedSeed     = 12345;
constexpr uint32_t kSpeedRunBytes = kToolRunSectors * hal::kSectorBytes;
// ГПСЧ места чтения: линейный конгруэнтный, множитель и шаг из ANSI C.
constexpr uint32_t kLcgMul = 1103515245u;
constexpr uint32_t kLcgInc = 12345u;

} // namespace

void sd_speed_restore() {
    (void)sd::sd_card_set_speed(kSdSpeedHz[player::config::settings().sd_speed]);
}

// Частоты с row вверх, которые карта не приняла (High Speed нет), - строка
// без чтений. Возврат - первая принятая или kSdSpeedCount.
uint32_t SpeedTool::skip_unsupported(uint32_t row) {
    for (; row < kSdSpeedCount; ++row) {
        if (sd::sd_card_set_speed(kSdSpeedHz[row]) >= kSdSpeedHz[row]) break;
        view_.rows[row].state = SpeedState::NoHighSpeed;
    }
    return row;
}

// Следующая строка теста - с частоты row, счётчики заново. Строк больше
// нет - конец теста, частота из настроек обратно.
void SpeedTool::start_row(uint32_t row) {
    row_ = skip_unsupported(row);
    if (row_ >= kSdSpeedCount) {
        view_.running = false;
        sd_speed_restore();
        return;
    }
    view_.rows[row_].state = SpeedState::Run;
    step_                  = 0;
    rnd_                   = kSpeedSeed;
    hash_                  = util::kFnvSeed;
    fails_                 = 0;
    run_us_                = 0;
    faults0_               = sd::sd_card_faults();
}

void SpeedTool::open(ToolScreen& scr) {
    view_        = SpeedView{};
    row_         = 0;
    step_        = 0;
    rnd_         = 0;
    hash_        = 0;
    ref_         = 0;
    has_ref_     = false;
    fails_       = 0;
    faults0_     = 0;
    run_us_      = 0;
    drawn_ms_    = 0;
    SpeedView& v = view_;
    v.setting    = player::config::settings().sd_speed;
    v.present    = hal::media_state(hal::Medium::Card).present && sd::sd_card_info().sector_count > kToolRunSectors;
    v.running    = v.present;
    v.total      = kSdSpeedCount * kSpeedSteps;
    if (v.present) start_row(0);
    scr.state(v.running ? ToolState::Busy : ToolState::Ready);
    tool_render_speed(scr, v);
}

void SpeedTool::stop() {
    if (!view_.running) return;
    view_.running = false;
    view_.stopped = true;
    sd_speed_restore();
}

// Тест идёт: остановить, экран остаётся.
void SpeedTool::halt(ToolScreen& scr) {
    if (!view_.running) return;
    stop();
    scr.state(ToolState::Ready);
    tool_render_speed(scr, view_);
    scr.publish();
}

void SpeedTool::key(ToolScreen& scr, uint8_t k) {
    if (k == kToolKeyEsc) halt(scr);
}

void SpeedTool::step(ToolScreen& scr) {
    if (!view_.running) return;
    const uint32_t sectors = sd::sd_card_info().sector_count;
    // Карту инициализировали заново, CSD не прочитан: читать нечего, делить не на что.
    if (sectors <= kToolRunSectors) {
        halt(scr);
        return;
    }
    for (uint32_t n = 0; n < kSpeedPerTurn && step_ < kSpeedSteps; ++n, ++step_) {
        rnd_ = rnd_ * kLcgMul + kLcgInc;
        if (step_ < kSpeedRuns) {
            const uint32_t lba  = rnd_ % (sectors - kToolRunSectors);
            const uint32_t t0   = platform::mono_us();
            const bool ok       = sd::sd_card_read_run(lba, kToolRunSectors, b_.run);
            run_us_            += platform::mono_us() - t0;
            if (ok) hash_ = util::fnv1a(hash_, b_.run, sizeof(b_.run));
            fails_ += ok ? 0u : 1u;
        } else {
            const bool ok = sd::sd_card_read_sector(rnd_ % sectors, b_.sector);
            if (ok) hash_ = util::fnv1a(hash_, b_.sector, sizeof(b_.sector));
            fails_ += ok ? 0u : 1u;
        }
    }
    view_.done = row_ * kSpeedSteps + step_;
    if (step_ == kSpeedSteps) {
        SpeedRow& r = view_.rows[row_];
        r.state     = SpeedState::Done;
        r.errors    = fails_ + (sd::sd_card_faults() - faults0_);
        // КиБ/с: прочитанные пачками байты за секунду, делённые на 1024.
        const uint64_t kib = uint64_t{kSpeedRuns} * kSpeedRunBytes * 1000000u / 1024u;
        r.kbps             = run_us_ != 0 ? static_cast<uint32_t>(kib / run_us_) : 0u;
        // Сверка данных - только у строк без отказов чтения: свёртка строки
        // с пропущенным чтением другая и без порчи.
        if (fails_ == 0 && !has_ref_) {
            ref_     = hash_;
            has_ref_ = true;
        } else if (fails_ == 0) {
            r.differs = hash_ != ref_;
        }
        start_row(row_ + 1u);
        if (!view_.running) scr.state(ToolState::Ready);
    } else if (platform::mono_ms() - drawn_ms_ < kToolRedrawMs) {
        return;
    }
    drawn_ms_ = platform::mono_ms();
    tool_render_speed(scr, view_);
    scr.publish();
}

} // namespace setup::tools