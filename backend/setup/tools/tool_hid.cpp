// SPDX-License-Identifier: MIT
#include "setup/tools/tool_hid.h"

#include <cstdarg>
#include <cstdio>

#include "platform/compiler.h"
#include "platform/usb_host.h"

#include "devices/hid/pad_layouts.h"
#include "devices/hid/report_map.h"
#include "devices/storage/volumes.h"

namespace setup::tools {

using namespace ui;

namespace hid     = devices::hid;
namespace storage = devices::storage;

namespace {

constexpr const char* kHidFile = "0:/USB_HID.TXT";

// Карта интерфейса та же, что у разбора отчётов на плате: мышь в
// загрузочном протоколе (плата просит его, когда дескриптор не годится) -
// загрузочная раскладка, иначе - по дескриптору. Дескриптор длиннее сохранённого здесь не разобрать:
// карты нет, а не чужая раскладка.
bool hid_map(const platform::UsbHidItf& d, hid::ReportMap& map) {
    // Геймпад из таблицы раскладок плата читает мимо дескриптора - так и здесь.
    if (d.role == platform::kUsbRoleGamepad) {
        if (const hid::ReportMap* fixed = hid::fixed_map(d.vid, d.pid, d.desc_len)) {
            map = *fixed;
            return true;
        }
    }
    const bool built = d.desc_len <= platform::kUsbHidDescKeep && hid::report_map_build(d.desc, d.desc_len, map);
    if (d.role == platform::kUsbRoleMouse && d.boot) {
        map = hid::kBootMouseMap;
        return true;
    }
    return built && (d.role != platform::kUsbRoleMouse || map.field(hid::Axis::X).present());
}

SOUNDSINTH_NOINLINE void hid_decode(const platform::UsbHidItf& d, HidRow& r) {
    r                  = HidRow{};
    r.addr             = d.addr;
    r.idx              = d.idx;
    r.role             = d.role;
    r.boot             = d.boot;
    r.vid              = d.vid;
    r.pid              = d.pid;
    r.top_page         = d.top_page;
    r.top_usage        = d.top_usage;
    r.last_len         = d.last_len;
    const uint16_t len = d.last_len < platform::kUsbHidReportKeep ? d.last_len : platform::kUsbHidReportKeep;
    if (d.role == 0 || len == 0) return;
    if (d.role == platform::kUsbRoleKeyboard) {
        // Модификаторы и первый код: у загрузочной раскладки - байты 0 и 2,
        // с номером отчёта всё сдвинуто на байт.
        hid::ReportMap map;
        const uint16_t at = hid_map(d, map) && map.uses_report_ids && !(d.boot && d.last_len < d.need) ? 1u : 0u;
        if (len < at + 3u) return;
        r.keys[0] = d.last[at];
        r.keys[1] = d.last[at + 2u];
        r.decoded = true;
        return;
    }
    hid::ReportMap map;
    if (!hid_map(d, map)) return;
    if (!hid::report_id_matches(hid::pointer_report_id(map), d.last, len)) return;
    (void)hid::report_field_read(map.field(hid::Axis::X), d.last, len, r.x);
    (void)hid::report_field_read(map.field(hid::Axis::Y), d.last, len, r.y);
    for (uint8_t i = 0; i < map.button_count; ++i) {
        if (hid::report_button_read(map.button[i], d.last, len)) r.buttons = static_cast<uint16_t>(r.buttons | (1u << i));
    }
    r.decoded = true;
}

} // namespace

// Экран USB HID заново. only_new - только если с прошлого кадра пришли
// отчёты или сменилось число интерфейсов; false - экран прежний.
SOUNDSINTH_NOINLINE bool HidTool::render(ToolScreen& scr, bool only_new) {
    platform::UsbHidItf itf[kHidRows];
    const uint32_t n = platform::usb_host_hid(itf, kHidRows);
    uint32_t seen    = 0;
    for (uint32_t i = 0; i < n; ++i) {
        seen += itf[i].reports;
    }
    HidView& v = view_;
    if (only_new && seen == seen_ && n == v.count) return false;
    v.count = static_cast<uint8_t>(n);
    seen_   = seen;
    for (uint32_t i = 0; i < n; ++i) {
        hid_decode(itf[i], v.rows[i]);
    }
    tool_render_hid(scr, v);
    return true;
}

// Строка файла; f_write отказал - ok гаснет, дальше не пишется.
void HidTool::line(FIL& f, bool& ok, const char* fmt, ...) {
    if (!ok) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(line_, sizeof(line_), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    const UINT len = static_cast<UINT>(static_cast<size_t>(n) < sizeof(line_) ? n : sizeof(line_) - 1u);
    UINT put       = 0;
    ok             = f_write(&f, line_, len, &put) == FR_OK && put == len;
}

void HidTool::hex(FIL& f, bool& ok, const char* head, const uint8_t* p, uint32_t n) {
    for (uint32_t off = 0; off < n; off += 16u) {
        char hex[16 * 3 + 1] = {};
        const uint32_t k     = n - off < 16u ? n - off : 16u;
        for (uint32_t i = 0; i < k; ++i) {
            std::snprintf(hex + i * 3u, 4, "%02X ", p[off + i]);
        }
        line(f, ok, "%s %03u: %s\r\n", head, static_cast<unsigned>(off), hex);
    }
}

void HidTool::map_lines(FIL& f, bool& ok, const hid::ReportMap& map) {
    static const char* const kAxisName[] = {"X", "Y", "Z", "Rx", "Ry", "Rz", "Slider", "Dial", "Wheel"};
    static_assert(sizeof(kAxisName) / sizeof(kAxisName[0]) == hid::kAxisCount, "a name for every axis");
    for (uint8_t i = 0; i < hid::kAxisCount; ++i) {
        const hid::Field& a = map.axis[i];
        if (!a.present()) continue;
        line(f, ok, "  axis %s: report %u, bit %u, width %u, range %ld..%ld\r\n", kAxisName[i], a.report_id, a.bit_offset, a.bit_size,
             static_cast<long>(a.logical_min), static_cast<long>(a.logical_max));
    }
    if (map.hat.present()) {
        line(f, ok, "  hat: report %u, bit %u, width %u, range %ld..%ld\r\n", map.hat.report_id, map.hat.bit_offset, map.hat.bit_size,
             static_cast<long>(map.hat.logical_min), static_cast<long>(map.hat.logical_max));
    }
    for (uint8_t i = 0; i < map.button_count; ++i) {
        line(f, ok, "  button %u: report %u, bit %u\r\n", i + 1u, map.button[i].report_id, map.button[i].bit_offset);
    }
    const hid::KeyboardMap& k = map.keyboard;
    if (k.present() || k.modifier_count != 0) {
        line(f, ok, "  keyboard: report %u, modifiers %u, slots %u x %u bits from bit %u\r\n", k.report_id, k.modifier_count, k.slot_count, k.slot_bit_size,
             k.slot_bit_offset);
    }
}

SOUNDSINTH_NOINLINE bool HidTool::save() {
    if (!storage::volume_attach(storage::kVolumeCard, &b_.fs)) return false;
    FIL& f = b_.file;
    if (f_open(&f, kHidFile, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK) return false;
    bool ok = true;
    line(f, ok, "PI-CARD MUSICA %s, USB HID check\r\n\r\n", SOUNDSINTH_VERSION_STR);
    platform::UsbDevice dev[kUsbShownMax];
    const uint32_t nd = platform::usb_host_devices(dev, kUsbShownMax);
    for (uint32_t i = 0; i < nd; ++i) {
        line(f, ok, "device %u: %04X:%04X, speed %s, roles 0x%02X\r\n", dev[i].addr, dev[i].vid, dev[i].pid,
             dev[i].speed == 1   ? "low"
             : dev[i].speed == 2 ? "high"
                                 : "full",
             dev[i].roles);
    }
    platform::UsbHidItf(&itf)[kHidRows] = itf_;
    const uint32_t n                    = platform::usb_host_hid(itf, kHidRows);
    for (uint32_t i = 0; i < n; ++i) {
        const platform::UsbHidItf& d = itf[i];
        const char* role             = d.role == platform::kUsbRoleMouse      ? "mouse"
                                       : d.role == platform::kUsbRoleKeyboard ? "keyboard"
                                       : d.role == platform::kUsbRoleGamepad  ? "gamepad"
                                                                              : "not taken";
        line(f, ok, "\r\ninterface %u of device %u (%04X:%04X): %s, interface protocol %u, works in %s protocol\r\n", d.idx, d.addr, d.vid, d.pid, role,
             d.itf_protocol, d.boot ? "boot" : "report");
        line(f, ok, "top usage %04X:%04X, report by descriptor %u B, reports received %lu\r\n", d.top_page, d.top_usage, d.need,
             static_cast<unsigned long>(d.reports));
        const uint16_t kept = d.desc_len < platform::kUsbHidDescKeep ? d.desc_len : platform::kUsbHidDescKeep;
        line(f, ok, "descriptor %u B%s:\r\n", d.desc_len, kept < d.desc_len ? " (start only)" : "");
        hex(f, ok, "  dsc", d.desc, kept);
        hid::ReportMap map;
        if (hid_map(d, map)) {
            line(f, ok, "map%s:\r\n", d.boot && (d.role == platform::kUsbRoleMouse || d.last_len < d.need) ? " (boot layout)" : "");
            map_lines(f, ok, map);
        } else {
            line(f, ok, "map: not built\r\n");
        }
        const uint16_t len = d.last_len < platform::kUsbHidReportKeep ? d.last_len : platform::kUsbHidReportKeep;
        line(f, ok, "last report %u B:\r\n", d.last_len);
        hex(f, ok, "  rep", d.last, len);
        HidRow r;
        hid_decode(d, r);
        if (r.decoded) line(f, ok, "decoded: x %ld, y %ld, buttons 0x%04X\r\n", static_cast<long>(r.x), static_cast<long>(r.y), r.buttons);
    }
    const bool closed = f_close(&f) == FR_OK;
    return ok && closed;
}

void HidTool::open(ToolScreen& scr) {
    view_.save = HidSave::None;
    render(scr, false);
}

void HidTool::key(ToolScreen& scr, uint8_t k) {
    if (k != kToolKeyEnter) return;
    view_.save = save() ? HidSave::Saved : HidSave::Failed;
    render(scr, false);
    scr.publish();
}

// Отчёты идут сотнями в секунду: перерисовка только когда пришло новое.
bool HidTool::redraw(ToolScreen& scr) {
    return render(scr, true);
}

} // namespace setup::tools