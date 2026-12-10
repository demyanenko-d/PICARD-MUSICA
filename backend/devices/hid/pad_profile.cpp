// SPDX-License-Identifier: MIT
#include "devices/hid/pad_profile.h"

#include <cstddef>

#include "devices/hid/joystick.h"
#include "devices/hid/mouse.h"
#include "devices/hid/pad_file.h"

namespace devices::hid {
namespace {

static_assert(kPadSlots == kJoyPadSources && kPadSlots == kKeyboardPadSources, "one source per slot on both ports");

constexpr uint8_t kRight = 0;
constexpr uint8_t kLeft  = 1;
constexpr uint8_t kDown  = 2;
constexpr uint8_t kUp    = 3;
constexpr uint8_t kFire  = 4;
static_assert((1u << kFire) == kJoyFire && (1u << kUp) == kJoyUp, "Kempston bit numbers");

constexpr PadProfile default_profile() {
    PadProfile p{};
    for (uint8_t b = 0; b < 4; ++b) {
        p.target[kPadButtonFirst + b][0] = target_joy(static_cast<uint8_t>(kFire + b));
    }
    p.target[kPadHatFirst + 0][0]                 = target_joy(kUp);
    p.target[kPadHatFirst + 1][0]                 = target_joy(kRight);
    p.target[kPadHatFirst + 2][0]                 = target_joy(kDown);
    p.target[kPadHatFirst + 3][0]                 = target_joy(kLeft);
    p.target[pad_axis_control(Axis::X, false)][0] = target_joy(kLeft);
    p.target[pad_axis_control(Axis::X, true)][0]  = target_joy(kRight);
    p.target[pad_axis_control(Axis::Y, false)][0] = target_joy(kUp);
    p.target[pad_axis_control(Axis::Y, true)][0]  = target_joy(kDown);
    return p;
}

// Половина оси: середина из логических границ, мёртвая зона - их восьмая
// часть. Поэтому правило одно на ось любой разрядности. 1 - к минимуму,
// 2 - к максимуму. depth - отклонение за мёртвой зоной, 0..255.
uint8_t axis_half(const Field& f, int32_t value, uint8_t& depth) {
    depth = 0;
    if (!f.present() || f.logical_max == f.logical_min) return 0;
    // Перевёрнутая ось - половины местами.
    const bool rev       = f.reversed();
    const int32_t lo     = rev ? f.logical_max : f.logical_min;
    const int32_t hi     = rev ? f.logical_min : f.logical_max;
    const int32_t centre = lo + (hi - lo) / 2;
    const int32_t dead   = (hi - lo) / 8;
    if (value >= centre - dead && value <= centre + dead) return 0;
    const auto span = static_cast<uint32_t>((hi - lo) / 2 - dead);
    const auto off  = static_cast<uint32_t>((value < centre ? centre - value : value - centre) - dead);
    depth           = static_cast<uint8_t>(span == 0 || off >= span ? 255u : uint64_t{off} * 255u / span);
    if (value < centre) return rev ? 2 : 1;
    return rev ? 1 : 2;
}

// Мышь гнезда: скорости из последнего отчёта и накопленные доли.
struct MouseState {
    int16_t vx;
    int16_t vy;
    int16_t wheel;
    uint8_t buttons;
    bool wheel_on;      // колесо крутится: первый щелчок уже дан
    int32_t wheel_wait; // до повтора колеса, мкс
    int32_t ax;         // накопленное, точка * мкс
    int32_t ay;
    int32_t aw;
    uint32_t last_us;
};
constexpr int32_t kUsPerSecond                   = 1000000;
constexpr uint32_t kTickCapUs                    = 50000;  // дольше - пауза, а не ход
constexpr int32_t kWheelDelayUs                  = 400000; // повтор колеса после первого щелчка
constexpr int32_t kWheelRate                     = 10;     // щелчков в секунду при полном отклонении
constexpr uint16_t kMouseSpeeds[kPadMouseSpeeds] = {40, 60, 90, 130, 200, 300, 450, 650};

int32_t mouse_step(int32_t& acc, int16_t v, uint32_t dt) {
    if (v == 0) {
        acc = 0;
        return 0;
    }
    acc             += v * static_cast<int32_t>(dt);
    const int32_t n  = acc / kUsPerSecond;
    acc             -= n * kUsPerSecond;
    return n;
}

int8_t clamp_i8(int32_t v) {
    return static_cast<int8_t>(v > 127 ? 127 : (v < -128 ? -128 : v));
}
int16_t clamp_i16(int32_t v) {
    return static_cast<int16_t>(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
}

// Шляпка: восемь положений по часовой стрелке от "вверх", всё прочее -
// покой. Логический минимум сдвигает отсчёт: у одних геймпадов он ноль, у
// других единица. Разряды - вверх, вправо, вниз, влево.
constexpr uint8_t kHatDirs[8] = {0x1, 0x3, 0x2, 0x6, 0x4, 0xc, 0x8, 0x9};
uint8_t hat_dirs(const Field& f, int32_t value) {
    if (f.dpad_bits()) {
        uint8_t dirs = 0;
        for (uint8_t i = 0; i < 4; ++i) {
            if ((value >> i & 1) != 0) dirs = static_cast<uint8_t>(dirs | 1u << (f.logical_min >> (2 * i) & 3));
        }
        return dirs;
    }
    const int32_t dir = value - f.logical_min;
    return dir >= 0 && dir < 8 ? kHatDirs[dir] : 0;
}

struct Slot {
    uint8_t dev                                = 0; // 0 - свободно
    uint8_t selected                           = 0;
    const PadProfile (*profiles)[kPadProfiles] = nullptr;
    const PadSystem* system                    = nullptr;
    const PadModifier* modifier                = nullptr;
    PadSystemState sys;
    MouseState mouse;
};
Slot s_slot[kPadSlots];
volatile bool s_muted = false;

} // namespace

constexpr PadProfile kDefaultPadProfile = default_profile();

bool pad_controls(const ReportMap& map, const uint8_t* report, uint16_t len, PadControls& out, uint8_t* depth) {
    out = 0;
    if (report == nullptr) return false;
    bool seen = false;
    int32_t v = 0;
    for (uint8_t a = 0; a < kPadAxes; ++a) {
        Field f = map.axis[a];
        if (!report_field_read(f, report, len, v)) continue;
        seen         = true;
        uint8_t d    = 0;
        uint8_t half = axis_half(f, v, d);
        // Повторы X и Y: отклонение любого из них, глубина - наибольшая.
        if (a < 2) {
            const AxisRepeats& r = map.repeat[a];
            for (uint8_t i = 0; i < r.count; ++i) {
                f.bit_offset = r.bit_offset[i];
                uint8_t dr   = 0;
                if (report_field_read(f, report, len, v)) half = static_cast<uint8_t>(half | axis_half(f, v, dr));
                if (dr > d) d = dr;
            }
        }
        if (depth != nullptr) depth[2 * a] = depth[2 * a + 1] = d;
        if ((half & 1u) != 0) out |= PadControls{1} << pad_axis_control(static_cast<Axis>(a), false);
        if ((half & 2u) != 0) out |= PadControls{1} << pad_axis_control(static_cast<Axis>(a), true);
    }
    if (report_field_read(map.hat, report, len, v)) {
        seen  = true;
        out  |= PadControls{hat_dirs(map.hat, v)} << kPadHatFirst;
    }
    // Нажатая кнопка - тоже признак своего отчёта: у карты без осей иначе
    // его не узнать.
    for (uint8_t i = 0; i < map.button_count; ++i) {
        if (!report_button_read(map.button[i], report, len)) continue;
        out  |= PadControls{1} << (kPadButtonFirst + i);
        seen  = true;
    }
    return seen;
}

PadControls pad_present(const ReportMap& map) {
    PadControls c = 0;
    for (uint8_t i = 0; i < map.button_count; ++i) {
        c |= PadControls{1} << (kPadButtonFirst + i);
    }
    if (map.hat.present()) c |= PadControls{0xf} << kPadHatFirst;
    for (uint8_t a = 0; a < kPadAxes; ++a) {
        if (map.axis[a].present()) c |= PadControls{3} << pad_axis_control(static_cast<Axis>(a), false);
    }
    return c;
}

uint16_t pad_mouse_speed(const PadProfile& p) {
    const uint8_t v = p.mouse_speed;
    return kMouseSpeeds[v >= 2 && v < 2 + kPadMouseSpeeds ? v - 2 : kPadMouseSpeedDefault - 1];
}

PadOutput pad_apply(const PadProfile& p, PadControls controls, const uint8_t* depth, const uint8_t (*shift)[kPadTargets], PadControls shifted) {
    PadOutput o;
    const int32_t speed = pad_mouse_speed(p);
    int32_t mx = 0, my = 0, mw = 0;
    for (uint8_t c = 0; c < kPadControls && controls != 0; ++c, controls >>= 1) {
        if ((controls & 1u) == 0) continue;
        // Половина оси - по отклонению, кнопка - полностью.
        const int32_t d  = depth != nullptr && c >= kPadAxisFirst ? depth[c - kPadAxisFirst] : 255;
        const bool layer = shift != nullptr && (shifted >> c & 1u) != 0 && (shift[c][0] | shift[c][1]) != kTargetNone;
        for (const uint8_t t : layer ? shift[c] : p.target[c]) {
            if (t >= kTargetJoyFirst && t < kTargetJoyFirst + 8u) {
                o.joy = static_cast<uint8_t>(o.joy | (1u << (t - kTargetJoyFirst)));
            } else if (t >= kTargetKeyFirst && t <= kTargetKeyLast) {
                const uint8_t k                  = static_cast<uint8_t>(t - kTargetKeyFirst);
                o.rows[k / kKeyboardKeysPerRow] |= static_cast<uint8_t>(1u << (k % kKeyboardKeysPerRow));
            } else if (t >= kTargetMouseFirst && t <= kTargetMouseLast) {
                const int32_t v = speed * d / 255;
                const int32_t w = kWheelRate * d / 255 > 0 ? kWheelRate * d / 255 : 1;
                switch (static_cast<PadMouse>(t - kTargetMouseFirst)) {
                    case PadMouse::Up:
                        my += v;
                        break;
                    case PadMouse::Down:
                        my -= v;
                        break;
                    case PadMouse::Left:
                        mx -= v;
                        break;
                    case PadMouse::Right:
                        mx += v;
                        break;
                    case PadMouse::ButtonL:
                        o.mouse_buttons |= kMouseButtonLeft;
                        break;
                    case PadMouse::ButtonR:
                        o.mouse_buttons |= kMouseButtonRight;
                        break;
                    case PadMouse::ButtonM:
                        o.mouse_buttons |= kMouseButtonMiddle;
                        break;
                    case PadMouse::WheelUp:
                        mw += w;
                        break;
                    case PadMouse::WheelDown:
                        mw -= w;
                        break;
                }
            }
        }
    }
    o.mouse_x = clamp_i16(mx);
    o.mouse_y = clamp_i16(my);
    o.wheel   = clamp_i16(mw);
    // Разряды 5..7 Kempston идут, когда назначены; ширину 5/8 профиль не
    // хранит.
    return o;
}

PadControls pad_system_step(const PadSystem* sys, uint8_t modifier, PadControls now, PadSystemState& st, uint8_t& action) {
    action                 = kPadActions;
    const PadControls rose = now & st.released;
    PadControls out        = now;
    if (sys != nullptr && sys->button != 0 && sys->button <= kPadControls) {
        const PadControls key = PadControls{1} << (sys->button - 1u);
        if ((now & key) != 0) {
            for (uint8_t a = 0; a < kPadActions && action == kPadActions; ++a) {
                const uint8_t c = sys->combo[a];
                if (c != 0 && c <= kPadControls && (rose >> (c - 1u) & 1u) != 0) action = a;
            }
            st.muted |= now;
        }
        st.muted &= now;
        out      &= ~key & ~st.muted;
    }
    if (modifier != 0 && modifier <= kPadControls) {
        const PadControls key = PadControls{1} << (modifier - 1u);
        if ((now & key) != 0) st.shifted |= rose;
        out &= ~key;
    }
    st.shifted  &= out;
    st.released  = ~now;
    return out;
}

bool pad_gamepad_settle(ReportMap& map, const uint8_t* report, uint16_t len) {
    if (!map.repeats_unsettled) return false;
    int32_t v = 0;
    for (uint8_t a = 0; a < 2; ++a) {
        // Отчёт не того номера или короткий: ждать своего.
        if (map.repeat[a].count != 0 && !report_field_read(map.axis[a], report, len, v)) return false;
    }
    for (uint8_t a = 0; a < 2; ++a) {
        Field& f       = map.axis[a];
        AxisRepeats& r = map.repeat[a];
        if (r.count == 0) continue;
        uint16_t keep[1 + kMaxAxisRepeats];
        uint8_t n   = 0;
        Field probe = f;
        for (uint8_t i = 0; i <= r.count; ++i) {
            probe.bit_offset = i == 0 ? f.bit_offset : r.bit_offset[i - 1];
            uint8_t d        = 0;
            if (report_field_read(probe, report, len, v) && axis_half(probe, v, d) == 0) keep[n++] = probe.bit_offset;
        }
        r = AxisRepeats{};
        if (n == 0) continue;
        f.bit_offset = keep[0];
        for (uint8_t i = 1; i < n; ++i) {
            r.bit_offset[r.count++] = keep[i];
        }
    }
    map.repeats_unsettled = false;
    return true;
}

uint8_t pad_slot_take(uint8_t dev) {
    for (uint8_t i = 0; i < kPadSlots && dev != 0; ++i) {
        if (s_slot[i].dev != 0) continue;
        s_slot[i]     = Slot{};
        s_slot[i].dev = dev;
        return i;
    }
    return kPadNoSlot;
}

uint8_t pad_slot_dev(uint8_t slot) {
    return slot < kPadSlots ? s_slot[slot].dev : 0;
}

void pad_slot_give(uint8_t slot) {
    if (slot >= kPadSlots) return;
    s_slot[slot] = Slot{};
    joystick_set_pad(slot, 0);
    const uint8_t none[kKeyboardRows] = {};
    keyboard_set_pad_rows(slot, none);
    mouse_set_pad_buttons(static_cast<uint8_t>(s_slot[0].mouse.buttons | s_slot[1].mouse.buttons));
}

void pad_slot_bind(uint8_t slot, const PadProfile (*profiles)[kPadProfiles], const PadSystem* system, const PadModifier* modifier) {
    if (slot >= kPadSlots) return;
    s_slot[slot].profiles = profiles;
    s_slot[slot].system   = system;
    s_slot[slot].modifier = modifier;
}

void pad_slot_select(uint8_t slot, uint8_t profile) {
    if (slot < kPadSlots && profile < kPadProfiles) s_slot[slot].selected = profile;
}

uint8_t pad_slot_selected(uint8_t slot) {
    return slot < kPadSlots ? s_slot[slot].selected : 0;
}

const PadProfile& pad_slot_profile(uint8_t slot) {
    if (slot >= kPadSlots || s_slot[slot].profiles == nullptr) return kDefaultPadProfile;
    return (*s_slot[slot].profiles)[s_slot[slot].selected];
}

const PadEntry* pad_entry_find(const PadEntry* entries, uint16_t vid, uint16_t pid, uint32_t serial_crc) {
    if (entries == nullptr || (vid == 0 && pid == 0)) return nullptr;
    const auto u16             = [](const uint8_t(&b)[2]) { return static_cast<uint16_t>(b[0] | (b[1] << 8)); };
    const auto u32             = [](const uint8_t(&b)[4]) { return b[0] | (uint32_t{b[1]} << 8) | (uint32_t{b[2]} << 16) | (uint32_t{b[3]} << 24); };
    const PadEntry* same_model = nullptr;
    for (uint8_t i = 0; i < kPadEntries; ++i) {
        const PadEntry& e = entries[i];
        if (u16(e.vid) != vid || u16(e.pid) != pid) continue;
        if (u32(e.serial_crc) == serial_crc) return &e;
        if (same_model == nullptr) same_model = &e;
    }
    return same_model;
}

namespace {
const PadStore* s_store = nullptr;
uint32_t s_store_bytes  = 0;
} // namespace

void pad_store_set(const uint8_t* store, uint32_t bytes) {
    s_store       = reinterpret_cast<const PadStore*>(store);
    s_store_bytes = store != nullptr ? bytes : 0;
}

bool pad_slot_bind_stored(uint8_t slot, uint16_t vid, uint16_t pid, uint32_t serial_crc, PadKind kind) {
    const PadEntry* e = pad_entry_find(s_store != nullptr ? s_store->entry : nullptr, vid, pid, serial_crc);
    // Не записан - встроенный пресет вида, если он есть.
    if (const PadSet* p = e == nullptr ? pad_preset(kind) : nullptr; p != nullptr) {
        pad_slot_bind(slot, &p->profile, &p->system, &p->modifier);
        return false;
    }
    // Короткая запись: без системных кнопок или без модификаторов.
    const bool with_system   = e != nullptr && s_store_bytes >= offsetof(PadStore, modifier);
    const bool with_modifier = e != nullptr && s_store_bytes == sizeof(PadStore);
    pad_slot_bind(slot, e != nullptr ? &e->profile : nullptr, with_system ? &s_store->system[e - s_store->entry] : nullptr,
                  with_modifier ? &s_store->modifier[e - s_store->entry] : nullptr);
    return e != nullptr;
}

void pad_gamepad(uint8_t slot, const ReportMap& map, const uint8_t* report, uint16_t len) {
    if (slot >= kPadSlots) return;
    PadControls c = 0;
    // Отчёт не того номера: ни одно поле не прочиталось, состояние прежнее.
    uint8_t depth[2 * kPadAxes];
    if (!pad_controls(map, report, len, c, depth)) return;
    Slot& s                = s_slot[slot];
    const PadModifier* mod = s.profiles != nullptr ? s.modifier : nullptr;
    uint8_t action         = kPadActions;
    c                      = pad_system_step(s.system, mod != nullptr ? mod->button : 0, c, s.sys, action);
    // Заглушено - шаг системной идёт, чтобы после редактора зажатое не
    // сработало фронтом, но ни действий, ни нажатий нет.
    const bool muted = s_muted;
    if (action != kPadActions && !muted) pad_action(slot, static_cast<PadAction>(action));
    const PadOutput o = muted ? PadOutput{} : pad_apply(pad_slot_profile(slot), c, depth, mod != nullptr ? mod->target[s.selected] : nullptr, s.sys.shifted);
    joystick_set_pad(slot, o.joy);
    keyboard_set_pad_rows(slot, o.rows);
    MouseState& m = s_slot[slot].mouse;
    m.vx          = o.mouse_x;
    m.vy          = o.mouse_y;
    m.wheel       = o.wheel;
    m.buttons     = o.mouse_buttons;
    // Порт мыши - с первым действием мыши: без USB-мыши он снят. Только при
    // USB_MOUSE: иначе порт может быть у своей мыши машины.
    if ((o.mouse_x | o.mouse_y | o.wheel | o.mouse_buttons) != 0 && !mouse_attached() && mouse_allowed()) mouse_attach();
    mouse_set_pad_buttons(static_cast<uint8_t>(s_slot[0].mouse.buttons | s_slot[1].mouse.buttons));
}

void pad_gamepad_mute(bool on) {
    // Включение: зажатое в этот миг отпустить сразу - геймпад Xbox при
    // неподвижном стике отчётов не шлёт, и следующего могло не быть.
    if (on && !s_muted) pad_gamepad_release_all();
    s_muted = on;
}

void pad_gamepad_tick(uint32_t now_us) {
    int32_t dx = 0, dy = 0, dw = 0;
    for (Slot& s : s_slot) {
        MouseState& m = s.mouse;
        uint32_t dt   = now_us - m.last_us;
        m.last_us     = now_us;
        if (dt > kTickCapUs) dt = kTickCapUs;
        dx += mouse_step(m.ax, m.vx, dt);
        dy += mouse_step(m.ay, m.vy, dt);
        // Колесо: щелчок сразу, повтор после паузы.
        if (m.wheel == 0) {
            m.wheel_on = false;
            m.aw       = 0;
        } else if (!m.wheel_on) {
            m.wheel_on    = true;
            m.wheel_wait  = kWheelDelayUs;
            dw           += m.wheel > 0 ? 1 : -1;
        } else if (m.wheel_wait > 0) {
            m.wheel_wait -= static_cast<int32_t>(dt);
        } else {
            dw += mouse_step(m.aw, m.wheel, dt);
        }
    }
    if ((dx | dy) != 0) mouse_move(clamp_i8(dx), clamp_i8(dy));
    if (dw != 0) mouse_wheel(clamp_i8(dw));
}

void pad_gamepad_release_all() {
    const uint8_t none[kKeyboardRows] = {};
    for (uint8_t i = 0; i < kPadSlots; ++i) {
        joystick_set_pad(i, 0);
        keyboard_set_pad_rows(i, none);
        s_slot[i].mouse = MouseState{};
    }
    mouse_set_pad_buttons(0);
}

} // namespace devices::hid
