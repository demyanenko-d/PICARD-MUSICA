// SPDX-License-Identifier: MIT
// Геймпад на USB - общее у HID и Xbox: слот, профили из флеша,
// серийный номер, данные редактора профилей.

#include <cstring>

#include "tusb.h"

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/usb_host.h"
#include "util/crc32.h"

#include "devices/hid/joystick.h"
#include "devices/hid/pad_layouts.h"
#include "devices/hid/pad_profile.h"
#include "devices/hid/report_map.h"

#include "usb/usb_internal.h"
#include "usb/xbox_host.h"

namespace rp2350::usb {
namespace {

// Геймпад в слоте для редактора профилей - HID и Xbox одинаково. Только в
// setup, в одном блоке с копиями HID.
struct PadDiag {
    uint64_t present;
    uint64_t pressed;
    uint32_t serial_crc;
    uint16_t vid; // 0 и pid 0 - слот пуст
    uint16_t pid;
    devices::hid::PadKind kind;
};
PadDiag* s_pad_diag = nullptr;

uint8_t s_last_joy = 0;

// Вид геймпада в слоте - для пресета (pad_slot_bind_stored).
devices::hid::PadKind s_slot_kind[devices::hid::kPadSlots] = {};

void log_joystick() {
    const uint8_t now = devices::hid::joystick_state();
    if (now == s_last_joy) return;
    s_last_joy = now;
    debug_logf("usb: gamepad 0x%02X%s%s%s%s%s\n", now, (now & devices::hid::kJoyUp) ? " up" : "", (now & devices::hid::kJoyDown) ? " down" : "",
               (now & devices::hid::kJoyLeft) ? " left" : "", (now & devices::hid::kJoyRight) ? " right" : "", (now & devices::hid::kJoyFire) ? " fire" : "");
}

// Профили геймпада из флеша (pad_slot_bind_stored): по VID, PID и CRC32
// серийного номера; номер не прочитан или его нет - ноль.
SOUNDSINTH_NOINLINE void pad_bind(uint8_t slot, uint8_t dev_addr, uint16_t vid, uint16_t pid, uint32_t serial_crc) {
    if (slot == devices::hid::kPadNoSlot) return;
    const bool stored = devices::hid::pad_slot_bind_stored(slot, vid, pid, serial_crc, s_slot_kind[slot]);
    debug_logf("usb: gamepad on device %u: slot %u, %s profiles, profile %u\n", dev_addr, slot + 1u, stored ? "stored" : "default",
               devices::hid::pad_slot_selected(slot) + 1u);
}

// Серийный номер - строка дескриптора, есть не у всех; нужен профилям
// геймпада. Буфер один: заказ, пока идёт чужой, пропускается.
alignas(2) uint8_t s_serial[48];
uint8_t s_serial_addr = 0; // чей заказ в работе, 0 - буфер свободен

void serial_done(tuh_xfer_t* x) {
    s_serial_addr = 0;
    if (x->result != XFER_RESULT_SUCCESS || x->actual_len < 2u) {
        debug_logf("usb: device %u serial not read\n", x->daddr);
        return;
    }
    // Пульт этого устройства узнаётся теперь и по номеру.
    const uint16_t got = x->actual_len < sizeof(s_serial) ? static_cast<uint16_t>(x->actual_len) : static_cast<uint16_t>(sizeof(s_serial));
    const uint32_t crc = util::crc32_update(util::kCrc32Init, s_serial + 2, got - 2u);
    for (uint8_t slot = 0; slot < devices::hid::kPadSlots; ++slot) {
        if (devices::hid::pad_slot_dev(slot) != x->daddr) continue;
        uint16_t vid = 0;
        uint16_t pid = 0;
        tuh_vid_pid_get(x->daddr, &vid, &pid);
        pad_bind(slot, x->daddr, vid, pid, crc);
        if (s_pad_diag != nullptr) s_pad_diag[slot].serial_crc = crc;
    }
    // Строка UTF-16LE после двух байт заголовка; не ASCII - знаком '?'.
    char text[sizeof(s_serial) / 2u];
    uint32_t n = 0;
    for (uint32_t i = 2; i + 1u < x->actual_len && i + 1u < sizeof(s_serial); i += 2u) {
        const uint32_t c = s_serial[i] | (uint32_t{s_serial[i + 1u]} << 8);
        text[n++]        = c >= 0x20u && c < 0x7fu ? static_cast<char>(c) : '?';
    }
    text[n] = '\0';
    debug_logf("usb: device %u serial \"%s\"\n", x->daddr, text);
}

SOUNDSINTH_NOINLINE void serial_ask(uint8_t dev_addr) {
    constexpr uint16_t kLangEnUs = 0x0409;
    if (s_serial_addr == dev_addr) return; // второй интерфейс того же геймпада
    if (s_serial_addr != 0) {
        debug_logf("usb: device %u serial not asked, device %u is answering\n", dev_addr, s_serial_addr);
        return;
    }
    if (!tuh_descriptor_get_serial_string(dev_addr, kLangEnUs, s_serial, sizeof(s_serial), serial_done, 0)) {
        debug_logf("usb: device %u has no serial number\n", dev_addr);
        return;
    }
    s_serial_addr = dev_addr;
}

// Мышь от геймпадов - по времени: геймпад Xbox при неподвижном стике молчит.
void pad_tick(uint32_t now) {
    devices::hid::pad_gamepad_tick(now);
}

} // namespace

const UsbModule kPadModule = {"pad", nullptr, pad_tick, nullptr, nullptr, nullptr, nullptr};

uint8_t pad_take(uint8_t dev_addr, uint16_t vid, uint16_t pid, bool xbox) {
    ++role_count(devices::hid::HidRole::Gamepad);
    devices::hid::joystick_attach();
    const uint8_t slot = devices::hid::pad_slot_take(dev_addr);
    if (slot == devices::hid::kPadNoSlot) {
        debug_logf("usb: gamepad on device %u: two pads already, this one is ignored\n", dev_addr);
        return slot;
    }
    s_slot_kind[slot] = xbox ? devices::hid::PadKind::Xbox : devices::hid::pad_kind(vid, pid);
    pad_bind(slot, dev_addr, vid, pid, 0);
    if (tuh_mounted(dev_addr)) serial_ask(dev_addr); // у Bluetooth строк нет
    return slot;
}

void pad_drop(uint8_t slot) {
    if (slot < devices::hid::kPadSlots && devices::hid::pad_slot_dev(slot) == s_serial_addr) s_serial_addr = 0;
    devices::hid::pad_slot_give(slot);
    if (s_pad_diag != nullptr && slot < devices::hid::kPadSlots) s_pad_diag[slot] = PadDiag{};
    if (--role_count(devices::hid::HidRole::Gamepad) == 0) devices::hid::joystick_detach();
}

void pad_report(uint8_t slot, const devices::hid::ReportMap& map, const uint8_t* report, uint16_t len) {
    ++g_hid.pad_reports;
    devices::hid::pad_gamepad(slot, map, report, len);
    devices::hid::PadControls c = 0;
    if (s_pad_diag != nullptr && slot < devices::hid::kPadSlots && devices::hid::pad_controls(map, report, len, c)) s_pad_diag[slot].pressed = c;
    log_joystick();
}

void pad_diag_open(uint8_t slot, uint16_t vid, uint16_t pid, const devices::hid::ReportMap& map) {
    if (s_pad_diag == nullptr || slot >= devices::hid::kPadSlots) return;
    PadDiag& d = s_pad_diag[slot];
    d          = PadDiag{};
    d.vid      = vid;
    d.pid      = pid;
    d.kind     = s_slot_kind[slot]; // вид поставил pad_take
    d.present  = devices::hid::pad_present(map);
}

static_assert(sizeof(PadDiag) * devices::hid::kPadSlots <= kPadDiagBytes, "the gamepad copies fit their block");

void pad_diag_attach(void* mem) {
    s_pad_diag = static_cast<PadDiag*>(mem);
}

// Геймпад Xbox держит роль так же, как интерфейс HID: порт джойстика
// снимается с последним геймпадом любого рода.
bool xbox_pad_take(uint8_t dev_addr, uint8_t& slot) {
    if (!devices::hid::joystick_allowed()) {
        debug_logf("usb: gamepad disabled by settings, Xbox pad on device %u not taken\n", dev_addr);
        return false;
    }
    uint16_t vid = 0;
    uint16_t pid = 0;
    tuh_vid_pid_get(dev_addr, &vid, &pid);
    slot = pad_take(dev_addr, vid, pid, true);
    pad_diag_open(slot, vid, pid, devices::hid::kPadMap);
    return true;
}

void xbox_pad_report(uint8_t slot, const uint8_t* report, uint16_t len) {
    pad_report(slot, devices::hid::kPadMap, report, len);
    ++g_hid.reports;
}

} // namespace rp2350::usb

uint32_t platform::usb_host_pads(UsbPad* out, uint32_t max) {
    using rp2350::usb::s_pad_diag;
    uint32_t n = 0;
    for (uint8_t i = 0; i < devices::hid::kPadSlots && n < max && s_pad_diag != nullptr; ++i) {
        const auto& d = s_pad_diag[i];
        if (d.vid == 0 && d.pid == 0) continue;
        out[n++] = UsbPad{d.vid, d.pid, d.serial_crc, d.present, d.pressed, static_cast<uint8_t>(d.kind)};
    }
    return n;
}
