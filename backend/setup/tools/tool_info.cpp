// SPDX-License-Identifier: MIT
#include "setup/tools/tool_info.h"

#include <cstring>

#include "platform/board_info.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/usb_host.h"

#include "devices/sd/card_protocol.h"
#include "devices/storage/fat_check.h"
#include "devices/storage/storage.h"

#include "player/config/config_service.h"

#include "setup/tools/info_view.h"
#include "setup/tools/tool_speed.h"

namespace setup::tools {

using namespace ui;

namespace hal     = devices::hal;
namespace sd      = devices::sd;
namespace storage = devices::storage;

// Сведения - после теста: он заново инициализирует карту и возвращает частоту.
void CardInfoTool::facts() {
    const sd::SdInfo& sd = sd::sd_card_info();
    CardFacts& f         = card_;
    f                    = CardFacts{};
    f.present            = hal::media_state(hal::Medium::Card).present;
    f.sdhc               = sd.kind == sd::SdKind::Sdhc;
    f.sectors            = sd.sector_count;
    f.cid_valid          = sd.cid_valid;
    std::memcpy(f.cid, sd.cid, sizeof(f.cid));
    VolumeFacts& v = vol_;
    v              = VolumeFacts{};
    storage::FatVolume fv;
    if (f.present && storage::fat_volume_open(storage::storage_tool_io(hal::Medium::Card), b_.sector, fv)) {
        v.valid         = true;
        v.fat_bits      = fv.fat_bits;
        v.cluster_bytes = fv.cluster_bytes;
        v.clusters      = fv.clusters;
        v.fsinfo_free   = fv.fsinfo_free;
        std::memcpy(v.label, fv.label, sizeof(v.label));
    }
}

void CardInfoTool::show(ToolScreen& scr) {
    scr.state(test_.running() ? ToolState::Busy : ToolState::Ready);
    scr.clear();
    test_.render(scr);
    if (!test_.running()) tool_render_card(scr, 3, card_, vol_);
    scr.hint("EVERY STEP GOES TO THE LOG.\nFREE SPACE IS FROM FSINFO.", kToolCyan);
    scr.put(kToolHintLine + 2, test_.running() ? "" : "ENTER: SAVE LOG. SPACE: RUN.", kToolCyan);
}

void CardInfoTool::open(ToolScreen& scr) {
    test_.start();
    show(scr);
}

// Посреди прогона: стоп, частота карты - снова из настройки.
void CardInfoTool::stop() {
    if (!test_.running()) return;
    test_.stop();
    sd_speed_restore();
    debug_log("cardtest: stopped by the user\n");
}

void CardInfoTool::key(ToolScreen& scr, uint8_t k) {
    if (k == kToolKeyEsc && test_.running()) {
        stop();
        facts();
    } else if (test_.running()) {
        return;
    } else if (k == kToolKeyEnter) {
        test_.save(b_.usb_fs, b_.file);
    } else if (k == ' ') {
        test_.start();
    } else {
        return;
    }
    show(scr);
    scr.publish();
}

void CardInfoTool::step(ToolScreen& scr) {
    if (!test_.step(b_.fs, b_.run)) return;
    if (!test_.running()) facts();
    show(scr);
    scr.publish();
}

void BoardInfoTool::open(ToolScreen& scr) {
    const platform::BoardInfo b = platform::board_info();
    BoardFacts f{};
    f.version       = SOUNDSINTH_VERSION_STR;
    f.chip_revision = b.chip_revision;
    f.sys_hz        = b.sys_hz;
    f.flash_bytes   = b.flash_bytes;
    f.flash_id      = b.flash_id;
    f.psram_bytes   = b.psram_bytes;
    f.psram_sck_hz  = b.psram_sck_hz;
    f.psram_rxdelay = b.psram_rxdelay;
    f.uptime_s      = platform::mono_ms() / 1000u;
    tool_render_board(scr, f);
}

bool BoardInfoTool::redraw(ToolScreen& scr) {
    open(scr);
    return true;
}

void UsbInfoTool::open(ToolScreen& scr) {
    platform::UsbDevice dev[kUsbShownMax];
    const uint32_t n = platform::usb_host_devices(dev, kUsbShownMax);
    tool_render_usb(scr, dev, n);
}

bool UsbInfoTool::redraw(ToolScreen& scr) {
    open(scr);
    return true;
}

} // namespace setup::tools