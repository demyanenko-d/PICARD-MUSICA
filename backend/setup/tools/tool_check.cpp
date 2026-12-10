// SPDX-License-Identifier: MIT
#include "setup/tools/tool_check.h"

#include "platform/mono_time.h"

#include "devices/storage/fat_check.h"
#include "devices/storage/storage.h"

namespace setup::tools {

using namespace ui;

namespace hal     = devices::hal;
namespace storage = devices::storage;

namespace {

constexpr uint32_t kCheckRun = 4; // секторов FAT за оборот цикла

} // namespace

void CheckTool::render(ToolScreen& scr) {
    view_.present = hal::media_state(medium_).present;
    tool_render_check(scr, view_);
}

void CheckTool::open(ToolScreen& scr) {
    view_                  = CheckView{};
    view_.usb              = medium_ == hal::Medium::Usb;
    t0_                    = platform::mono_ms();
    drawn_ms_              = 0;
    const hal::SectorIo io = storage::storage_tool_io(medium_);
    if (!hal::media_state(medium_).present || !storage::fat_volume_open(io, b_.sector, view_.vol)) {
        view_.phase = CheckPhase::Failed;
    } else {
        view_.phase = CheckPhase::Scan;
        storage::fat_check_begin(view_.c);
    }
    render(scr);
}

void CheckTool::step(ToolScreen& scr) {
    CheckView& v = view_;
    if (v.phase != CheckPhase::Scan) return;
    const hal::SectorIo io = storage::storage_tool_io(medium_);
    const bool more        = v.vol.fat_bits != 12 && storage::fat_check_step(io, v.vol, v.c, b_.buf, kCheckRun);
    const uint32_t now     = platform::mono_ms();
    if (!more) {
        v.phase   = CheckPhase::Done;
        v.took_ms = now - t0_;
    } else if (now - drawn_ms_ < kToolRedrawMs) {
        return;
    }
    drawn_ms_ = now;
    render(scr);
    scr.publish();
}

// Enter: посчитанное свободное место и первый свободный - в FSINFO.
void CheckTool::key(ToolScreen& scr, uint8_t k) {
    CheckView& v = view_;
    if (k != kToolKeyEnter) return;
    if (v.phase != CheckPhase::Done || v.c.io_error || !storage::fat_fsinfo_wrong(v.vol, v.c)) return;
    const hal::SectorIo io = storage::storage_tool_io(medium_);
    v.fixed                = storage::fat_fix_fsinfo(io, v.vol, v.c, b_.sector);
    v.fix_failed           = !v.fixed;
    render(scr);
    scr.publish();
}

} // namespace setup::tools