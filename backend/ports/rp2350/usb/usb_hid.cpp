// SPDX-License-Identifier: MIT
// Класс HID хоста USB: роли интерфейсов, карты полей и раздача отчётов
// клавиатуре, мыши и геймпаду.
//
// Что означает отчёт, решают устройства (devices/hid) - они платформы не
// касаются и проверяются на ПК. Отсюда уходят только принятые байты.

#include <cinttypes>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <new>

#include "hardware/sync.h"
#include "tusb.h"
#include "host/soundsinth_diag.h"

#include "platform/boot_mode.h"
#include "platform/log.h"
#include "platform/mono_time.h"
#include "platform/usb_host.h"

#include "devices/hid/joystick.h"
#include "devices/hid/keyboard.h"
#include "devices/hid/mouse.h"
#include "devices/hid/pad_layouts.h"
#include "devices/hid/pad_profile.h"
#include "devices/hid/report_map.h"
#include "devices/hid/usb_map.h"

#include "usb/usb_internal.h"

namespace rp2350::usb {

HidStats g_hid;

namespace {

using Role = devices::hid::HidRole;

// Состояние интерфейса HID по idx обратных вызовов: idx - номер в общем
// массиве интерфейсов HID стека (CFG_TUH_HID на все устройства), а не номер
// интерфейса в устройстве. Подключение начинает его с Itf{}, отключение
// взятого интерфейса возвращает к Itf{}: следующее устройство на том же idx
// чужого не получит. За ними - соединения Bluetooth.
constexpr uint8_t kUsbItfs  = CFG_TUH_HID;
constexpr uint8_t kItfCount = kUsbItfs + kHidRemotes;
// Адрес соединения Bluetooth в itf.dev: у USB адреса до 127.
constexpr uint8_t kRemoteDev = 0xe0;
static_assert(kItfCount <= devices::hid::kMouseSources, "every HID interface has its own mouse buttons");

struct Itf {
    // Прошлый отчёт: у клавиатуры модификаторы и шесть кодов, у геймпада
    // первые 8 байт. Печатается только отличный от него: иначе в журнал идёт
    // и автоповтор, а он идёт, пока клавишу держат.
    uint8_t last[8];
    // Длина отчёта по дескриптору. Хост TinyUSB переводит загрузочную
    // клавиатуру в загрузочный протокол, мышь - в протокол отчётов
    // (SET_PROTOCOL при подключении). Принявшая клавиатура шлёт короткий отчёт
    // без номера, а карта снята с дескриптора: отчёт короче этой длины
    // читается загрузочной раскладкой.
    uint16_t desc_report_bytes;
    // Роль запоминается при подключении: в отчёте её нет, а спрашивать стек
    // на каждом отчёте - лишние обращения в горячем месте.
    Role role;
    uint8_t dev;      // адрес устройства: повтору заказа нужна пара
    uint8_t pad_slot; // слот геймпада, kPadNoSlot - третий; читается только у роли Gamepad
    // Клавиатура несёт и мышь (составное устройство): считается и мышью в
    // счёте роли Mouse.
    bool kbd_mouse : 1;
    bool first_report : 1;  // первый отчёт напечатан
    bool boot_protocol : 1; // интерфейс в загрузочном протоколе
    // Отчёты мыши не читаются: она без годного дескриптора и ещё не в
    // загрузочном протоколе.
    bool reports_held : 1;
};
Itf s_itf[kItfCount];

// Бит kUsbRole* роли: биты идут в порядке HidRole с Keyboard.
uint8_t role_bit(Role r) {
    static_assert(platform::kUsbRoleKeyboard == 1u << (static_cast<uint8_t>(Role::Keyboard) - 1u), "role bits follow HidRole");
    static_assert(platform::kUsbRoleMouse == 1u << (static_cast<uint8_t>(Role::Mouse) - 1u), "role bits follow HidRole");
    static_assert(platform::kUsbRoleGamepad == 1u << (static_cast<uint8_t>(Role::Gamepad) - 1u), "role bits follow HidRole");
    return r == Role::None ? 0u : static_cast<uint8_t>(1u << (static_cast<uint8_t>(r) - 1u));
}

const char* role_name(Role r) {
    static const char* const kName[] = {"device", "keyboard", "mouse", "gamepad"};
    static_assert(std::size(kName) == std::size(HidStats{}.by_role), "a name for every role");
    return kName[static_cast<uint8_t>(r)];
}

// Мышь отпущена (интерфейс мыши или мышь клавиатуры): кнопка, зажатая при
// выдёргивании, не висит до отчёта другой мыши; порт - с последней.
void mouse_release(uint8_t idx) {
    --role_count(Role::Mouse);
    devices::hid::mouse_set_buttons(devices::hid::kMouseButtonsIdle, idx);
    if (role_count(Role::Mouse) == 0) devices::hid::mouse_detach();
}

// --- Что видно в журнале ---
//
// Подключение ничего не доказывает: устройство могло перечислиться и
// замолчать. Поэтому печатается первый отчёт каждого интерфейса, первые 32
// изменения геймпада и мышь раз в 0.5 с.

// Карта полей интерфейса: что нашлось в его дескрипторе. Снимается один
// раз при подключении, дальше по ней разбирается каждый отчёт. По карте
// на интерфейс (kItfCount), блок от hid_maps_attach (PSRAM, в конфигураторе - арена).
devices::hid::ReportMap* s_map = nullptr;

// Для утилиты USB HID TEST - блок в начале арены, только при загрузке в setup;
// рабочей прошивке он не нужен и памяти не стоит.
struct HidDiag {
    bool live;
    uint8_t itf_protocol;
    uint16_t top_page;
    uint16_t top_usage;
    uint16_t desc_len;
    uint8_t desc[platform::kUsbHidDescKeep];
    uint16_t last_len;
    uint8_t last[platform::kUsbHidReportKeep];
    uint32_t reports;
};
HidDiag* s_diag = nullptr;

// Клавиатуре в загрузочном протоколе хватает пустой карты: без неё
// usb_map_keyboard читает загрузочный отчёт сам.
constexpr devices::hid::ReportMap kNoMap{};

} // namespace

static_assert(sizeof(devices::hid::ReportMap) * kItfCount <= kMapsBytes, "the HID maps fit their block");

void hid_maps_attach(void* mem) {
    if (mem == nullptr) return;
    s_map = static_cast<devices::hid::ReportMap*>(mem);
    for (uint32_t i = 0; i < kItfCount; ++i) {
        new (&s_map[i]) devices::hid::ReportMap{};
    }
}

// Блок геймпадов в начале, копии интерфейсов за ним.
static_assert(kPadDiagBytes + sizeof(HidDiag) * kUsbItfs <= kHidDiagBytes, "the HID TEST copies fit their block");

void hid_diag_attach(void* mem) {
    if (mem == nullptr) return;
    std::memset(mem, 0, kHidDiagBytes);
    pad_diag_attach(mem);
    s_diag = reinterpret_cast<HidDiag*>(static_cast<uint8_t*>(mem) + kPadDiagBytes);
}

namespace {

// Мышь: накопленное между строками и время прошлой.
int32_t s_mouse_dx          = 0;
int32_t s_mouse_dy          = 0;
uint16_t s_mouse_reports    = 0;
uint16_t s_mouse_foreign    = 0; // отчёты с чужим номером: осей в них нет
uint8_t s_mouse_buttons     = 0;
uint32_t s_mouse_prev_us    = 0;
uint32_t s_mouse_gap_max_us = 0;
uint32_t s_mouse_logged_us  = 0;
// Колесо: щелчки вверх и вниз, отчёты с ними, наименьший разрыв между ними.
uint8_t s_wheel_up                = 0;
uint8_t s_wheel_down              = 0;
uint8_t s_wheel_reports           = 0;
uint8_t s_wheel_gap_min_ms        = UINT8_MAX;
uint32_t s_wheel_prev_us          = 0;
constexpr uint32_t kMousePeriodUs = 500u * 1000u;

void log_raw(const char* what, uint8_t dev_addr, uint8_t idx, const uint8_t* report, uint16_t len) {
    // Буфер журнала 192 байта, поэтому не больше шестнадцати байт отчёта:
    // длиннее у загрузочных протоколов не бывает, а у джойстика хватает и
    // этого, чтобы увидеть раскладку.
    char hex[3 * 16 + 1];
    hex_bytes(hex, sizeof(hex), report, len);
    debug_logf("usb: first report %s %u/%u, %u B: %s\n", what, dev_addr, idx, len, hex);
}

// Отчёт геймпада, отличный от прошлого, - целиком, не больше kPadLogMax
// строк с загрузки: по ним видно, где у геймпада оси и кнопки, и доходят ли
// нажатия вообще.
constexpr uint8_t kPadLogMax = 32;
uint8_t s_pad_logged         = 0;

// Первые 8 байт отчёта отличаются от прошлых - запомнить, вернуть true.
bool report_changed(uint8_t (&last)[8], const uint8_t* report, uint16_t len) {
    const uint16_t n = len < sizeof(last) ? len : sizeof(last);
    if (std::memcmp(last, report, n) == 0) return false;
    std::memcpy(last, report, n);
    return true;
}

void log_pad_change(uint8_t dev_addr, uint8_t idx, const uint8_t* report, uint16_t len) {
    if (s_pad_logged >= kPadLogMax || !report_changed(s_itf[idx].last, report, len)) return;
    ++s_pad_logged;
    char hex[3 * 16 + 1];
    hex_bytes(hex, sizeof(hex), report, len);
    debug_logf("usb: gamepad report %u/%u, %u B: %s\n", dev_addr, idx, len, hex);
}

// Отчёт клавиатуры не о клавишах (мультимедиа, питание), не больше
// kMediaLogMax строк с загрузки: чем отвечает верхний ряд у этой модели.
constexpr uint8_t kMediaLogMax = 48;
uint8_t s_media_logged         = 0;

void log_media(const devices::hid::ReportMap& map, uint8_t dev_addr, uint8_t idx, const uint8_t* report, uint16_t len) {
    if (!map.uses_report_ids || len == 0 || report[0] == map.keyboard.report_id || s_media_logged >= kMediaLogMax) return;
    if (!report_changed(s_itf[idx].last, report, len)) return;
    ++s_media_logged;
    char hex[3 * 16 + 1];
    hex_bytes(hex, sizeof(hex), report, len);
    debug_logf("usb: keyboard %u/%u other report, %u B: %s\n", dev_addr, idx, len, hex);
}

// Строка на каждое нажатие и отпускание: для разбора раскладки. Обычно
// выключено - при наборе строки переполняют кольцо журнала.
constexpr bool kLogKeys = false;

void log_keyboard(uint8_t dev_addr, uint8_t idx, const uint8_t* report, uint16_t len) {
    if (len < 8 || !report_changed(s_itf[idx].last, report, len)) return; // автоповтор: состояние то же

    uint8_t codes[6];
    uint8_t n = 0;
    for (uint8_t i = 2; i < 8; ++i) {
        if (report[i] != 0) codes[n++] = report[i];
    }
    char keys[3 * 6 + 1];
    hex_bytes(keys, sizeof(keys), codes, n);
    if (n == 0 && report[0] == 0) {
        debug_logf("usb: keyboard %u/%u - all released\n", dev_addr, idx);
        return;
    }
    debug_logf("usb: keyboard %u/%u: modifiers 0x%02X, codes %s\n", dev_addr, idx, report[0], n ? keys : "none");
}

// Поля берутся по карте: у отчёта с номером первый байт - номер, и
// загрузочные смещения к нему неприменимы.
void log_mouse(const devices::hid::ReportMap& map, const uint8_t* report, uint16_t len) {
    int32_t dx       = 0;
    int32_t dy       = 0;
    const bool got_x = devices::hid::report_field_read(map.field(devices::hid::Axis::X), report, len, dx);
    const bool got_y = devices::hid::report_field_read(map.field(devices::hid::Axis::Y), report, len, dy);
    if (got_x) s_mouse_dx += dx;
    if (got_y) s_mouse_dy += dy;
    // Отчёт не того номера - он не про мышь.
    if (!got_x && !got_y) ++s_mouse_foreign;
    uint8_t b = 0;
    for (uint8_t i = 0; i < map.button_count && i < 8u; ++i) {
        if (devices::hid::report_button_read(map.button[i], report, len)) b |= static_cast<uint8_t>(1u << i);
    }
    s_mouse_buttons = b;
    ++s_mouse_reports;

    // Наибольший разрыв между отчётами: мышь шлёт раз в 8 мс, заметно больший
    // разрыв - потерянные отчёты.
    const uint32_t now = platform::mono_us();
    if (s_mouse_prev_us != 0) {
        const uint32_t gap = now - s_mouse_prev_us;
        if (gap > s_mouse_gap_max_us) s_mouse_gap_max_us = gap;
    }
    s_mouse_prev_us = now;

    int32_t wheel = 0;
    if (devices::hid::report_field_read(map.field(devices::hid::Axis::Wheel), report, len, wheel) && wheel != 0) {
        uint8_t& clicks = wheel > 0 ? s_wheel_up : s_wheel_down;
        clicks          = static_cast<uint8_t>(clicks + (wheel > 0 ? wheel : -wheel));
        ++s_wheel_reports;
        const uint32_t gap_ms = (now - s_wheel_prev_us) / 1000u;
        if (gap_ms < s_wheel_gap_min_ms) s_wheel_gap_min_ms = static_cast<uint8_t>(gap_ms);
        s_wheel_prev_us = now;
    }

    if (!platform::period_elapsed(s_mouse_logged_us, now, kMousePeriodUs)) return;
    debug_logf("usb: mouse - reports %u (foreign %u), delta %+" PRId32 " %+" PRId32 ", buttons 0x%02X, ZX x=%u y=%u b=0x%02X\n", s_mouse_reports,
               s_mouse_foreign, s_mouse_dx, s_mouse_dy, s_mouse_buttons, devices::hid::mouse_page()[devices::hid::kMouseHiX],
               devices::hid::mouse_page()[devices::hid::kMouseHiY], devices::hid::mouse_page()[devices::hid::kMouseHiButtons]);
    debug_logf("usb: mouse - longest gap between reports %" PRIu32 " us\n", s_mouse_gap_max_us);
    if (s_wheel_reports != 0) {
        debug_logf("usb: mouse - wheel up %u, down %u in %u reports, shortest gap %u ms, port 0x%02X\n", s_wheel_up, s_wheel_down, s_wheel_reports,
                   s_wheel_gap_min_ms, devices::hid::mouse_page()[devices::hid::kMouseHiButtons]);
        s_wheel_up         = 0;
        s_wheel_down       = 0;
        s_wheel_reports    = 0;
        s_wheel_gap_min_ms = UINT8_MAX;
    }
    s_mouse_gap_max_us = 0;
    s_mouse_reports    = 0;
    s_mouse_foreign    = 0;
    s_mouse_dx         = 0;
    s_mouse_dy         = 0;
}

// Разобранная карта: где у устройства оси и кнопки. Один раз, при
// подключении.
void dump_report_map(const devices::hid::ReportMap& map) {
    static const char* const kAxisName[] = {"X", "Y", "Z", "Rx", "Ry", "Rz", "Slider", "Dial", "Wheel"};
    // Имя на каждую ось: без этого лишняя ось читает за концом массива.
    static_assert(std::size(kAxisName) == devices::hid::kAxisCount, "a name for every axis");
    for (uint8_t i = 0; i < devices::hid::kAxisCount; ++i) {
        const devices::hid::Field& f = map.axis[i];
        if (!f.present()) continue;
        debug_logf("usb:   axis %s - report %u, bit %u, width %u, range %" PRId32 "..%" PRId32 "\n", kAxisName[i], f.report_id, f.bit_offset, f.bit_size,
                   f.logical_min, f.logical_max);
        if (i < std::size(map.repeat) && map.repeat[i].count != 0) {
            const devices::hid::AxisRepeats& r = map.repeat[i];
            static_assert(devices::hid::kMaxAxisRepeats == 3, "the line below prints three repeats");
            debug_logf("usb:   axis %s repeats %u - bits %u %u %u\n", kAxisName[i], r.count, r.bit_offset[0], r.bit_offset[1], r.bit_offset[2]);
        }
    }
    if (map.hat.present()) {
        debug_logf("usb:   hat - report %u, bit %u, width %u, range %" PRId32 "..%" PRId32 "\n", map.hat.report_id, map.hat.bit_offset, map.hat.bit_size,
                   map.hat.logical_min, map.hat.logical_max);
    }
    if (map.button_count == 0) return;
    // Все кнопки одной строкой: номер отчёта у них общий почти всегда.
    // Разряд отчёта - до 4 цифр и пробел.
    char bits[devices::hid::kMaxButtons * 5u + 1u];
    bits[0]    = '\0';
    uint32_t n = 0;
    for (uint8_t i = 0; i < map.button_count; ++i) {
        n += static_cast<uint32_t>(std::snprintf(bits + n, sizeof(bits) - n, " %u", static_cast<unsigned>(map.button[i].bit_offset % 10000u)));
    }
    debug_logf("usb:   buttons %u - report %u, bits%s\n", map.button_count, map.button[0].report_id, bits);
}

// --- Сторожевой повтор заказа отчётов ---
//
// Каждый следующий отчёт заказывается из обработчика принятого, и заказ
// может не пройти: конечная точка бывает занята. Один непрошедший заказ -
// и интерфейс молчит до переподключения, а матрица так и держит то, что
// пришло последним. Отсюда залипание клавиши, и лечится оно только
// повторным заказом.
//
// Признак - конечная точка свободна: значит отчёта никто не ждёт. Проверка
// задачей модуля раз в 2 мс, поэтому пропажа живёт не дольше 2 мс, а не до
// переподключения.

// Геймпад опознан и молчит: устройство не шлёт или заказ отчёта висит у
// нас. Раз в секунду, если отчёта с интерфейса геймпада нет дольше секунды,
// - снимок его точки IN для журнала. Пишет только Core1, seq растёт после
// записи.
struct PadQuiet {
    uint32_t seq;
    uint8_t dev;
    uint8_t idx;
    bool busy; // заказ отчёта стоит в стеке
    uint32_t quiet_ms;
    uint32_t ep[3]; // soundsinth_hcd_int_in_state, раскладка - в host/soundsinth_diag.h
};
PadQuiet s_pad_quiet;
uint32_t s_report_us[kItfCount]; // последний отчёт интерфейса

constexpr uint32_t kPadQuietUs = 1000000; // и период проверки, и порог молчания

void pad_quiet_watch(uint32_t now) {
    static uint32_t s_last_us = 0;
    if (!platform::period_elapsed(s_last_us, now, kPadQuietUs)) return;
    for (uint8_t idx = 0; idx < kUsbItfs; ++idx) {
        const uint32_t quiet = now - s_report_us[idx];
        if (s_itf[idx].role != Role::Gamepad || quiet < kPadQuietUs) continue;
        PadQuiet& p = s_pad_quiet;
        p.dev       = s_itf[idx].dev;
        p.idx       = idx;
        p.busy      = !tuh_hid_receive_ready(s_itf[idx].dev, idx);
        p.quiet_ms  = quiet / 1000u;
        if (!soundsinth_hcd_int_in_state(s_itf[idx].dev, p.ep)) p.ep[0] = p.ep[1] = p.ep[2] = 0;
        __dmb();
        p.seq = p.seq + 1;
        return;
    }
}

void hid_tick(uint32_t now) {
    pad_quiet_watch(now);
    devices::hid::usb_map_mouse_tick();
#pragma GCC unroll 1
    for (uint8_t idx = 0; idx < kUsbItfs; ++idx) {
        if (s_itf[idx].role == Role::None) continue;
        if (!tuh_hid_receive_ready(s_itf[idx].dev, idx)) continue;
        if (tuh_hid_receive_report(s_itf[idx].dev, idx)) ++g_rearms;
    }
}

// Без карт хост не поднимается: отчёты читать нечем.
bool hid_stack_up() {
    if (s_map == nullptr) {
        debug_log("usb: no memory for the HID maps, the host is not started\n");
        return false;
    }
    for (Itf& itf : s_itf) {
        itf = Itf{};
    }
    g_hid = HidStats{};
    return true;
}

uint8_t hid_roles(uint8_t addr) {
    uint8_t roles = 0;
    for (uint8_t i = 0; i < kItfCount; ++i) {
        if (s_itf[i].dev == addr) roles |= role_bit(s_itf[i].role);
    }
    return roles;
}

void hid_log_health() {
    // Прирост важнее суммы: по нему видно, идёт поток или устройство
    // подключено и молчит. Перезапуск стека обнуляет счётчики: сумма меньше
    // прошлой - прирост с нуля.
    static uint32_t s_reported = 0;
    const HidStats& s          = g_hid;
    const uint32_t delta       = s.reports >= s_reported ? s.reports - s_reported : s.reports;
    s_reported                 = s.reports;
    debug_logf("usb: keyboards %u, mice %u, gamepads %u | reports %" PRIu32 " (+%" PRIu32 "), from gamepads %" PRIu32 "\n", role_count(Role::Keyboard),
               role_count(Role::Mouse), role_count(Role::Gamepad), s.reports, delta, s.pad_reports);
    // Отказы HID, две строки - вместе не входят в буфер debug_logf. Передачи
    // отчётов не SUCCESS (result: 1 failed, 2 stalled, 3 timeout) и пустые,
    // снятые STALL точки отчётов; отказы запроса дескриптора отчётов, слишком
    // длинный дескриптор.
    const soundsinth_hid_diag_t& h = soundsinth_hid_diag;
    if (h.xfer_failed != 0 || h.xfer_empty != 0 || h.halt_cleared != 0) {
        debug_logf("usb: HID transfers failed %" PRIu32 " (last device %u, result %u), empty %" PRIu32 ", halts cleared %" PRIu32 "\n", h.xfer_failed,
                   h.xfer_daddr, h.xfer_result, h.xfer_empty, h.halt_cleared);
    }
    if (h.cfg_failed != 0 || h.cfg_given_up != 0 || h.desc_too_large != 0) {
        debug_logf("usb: HID config requests failed %u (last device %u, interface %u, request %02X, result %u), mounted without descriptor %u, "
                   "descriptor too large %u B\n",
                   h.cfg_failed, h.cfg_daddr, h.cfg_itf, h.cfg_request, h.cfg_result, h.cfg_given_up, h.desc_too_large);
    }
    {
        static uint32_t s_quiet_seen = 0;
        const PadQuiet& p            = s_pad_quiet;
        if (p.seq != s_quiet_seen) {
            s_quiet_seen = p.seq;
            // Точка опрашивается через EPX: state 4 - ждёт своего интервала,
            // 1 - на EPX сейчас (тогда buf ctrl - буфер EPX); кадры - SOF_RD.
            debug_logf("usb: gamepad %u/%u quiet %" PRIu32 " ms, request %s | ep %02X state %u pid %u interval %u, epx buf %08" PRIX32
                       ", polled at frame %u, now %u\n",
                       p.dev, p.idx, p.quiet_ms, p.busy ? "pending" : "none", static_cast<unsigned>(p.ep[0] & 0xffu),
                       static_cast<unsigned>((p.ep[0] >> 8) & 0xffu), static_cast<unsigned>((p.ep[0] >> 16) & 0xffu), static_cast<unsigned>(p.ep[0] >> 24),
                       p.ep[1], static_cast<unsigned>(p.ep[2] & 0xffffu), static_cast<unsigned>(p.ep[2] >> 16));
        }
    }
    devices::hid::usb_map_log_health();
}

// Отчёт настройки геймпада (pad_start_report): содержимое ответа не нужно,
// буфер живёт до конца обмена.
uint8_t s_pad_start[devices::hid::kPadStartReportMax];

// Из ожидаемых - только клавиатура. Мышь и джойстик не входят: их
// отсутствие ничего не ломает, а повтор из-за неподключенной мыши стоил бы
// перечисления на каждой загрузке.
bool hid_expected_missing() {
    return keyboard_expected() && role_count(Role::Keyboard) == 0;
}

// Хоть одно устройство HID вернулось (геймпад Xbox считается здесь же) -
// концентратор отработал. Перезапуск рвёт вернувшиеся, и устройства за
// концентратором после него по замеру не опознаются ещё десятки секунд.
bool hid_in_use() {
    return role_count(Role::Keyboard) + role_count(Role::Mouse) + role_count(Role::Gamepad) != 0u;
}

// --- Подключение интерфейса по шагам ---

// Роль берётся или нет по настройкам. Взята - счёт роли, порт устройства и
// itf.role; не взята - false, интерфейс молчит до отключения.
bool role_take(Itf& itf, uint8_t idx, Role role, uint16_t vid, uint16_t pid) {
    const uint8_t dev_addr = itf.dev;
    if (role == Role::Keyboard) {
        // Интерфейс берётся всегда, а на шину клавиатура выходит только по
        // настройке: Win+F12 обязан работать и при выключенной, иначе
        // вернуть её будет нечем. Сигнальные клавиши идут мимо матрицы.
        ++role_count(role);
        if (keyboard_expected() || platform::config_rom_active()) {
            devices::hid::keyboard_attach();
        } else {
            debug_logf("usb: keyboard off the bus by settings, interface %u of device %u taken for the hotkeys only\n", idx, dev_addr);
        }
    } else if (role == Role::Mouse) {
        // В конфигураторе мышь берётся всегда: её видит USB HID TEST.
        if (!devices::hid::mouse_allowed()) {
            debug_logf("usb: mouse disabled by settings, interface %u of device %u not taken\n", idx, dev_addr);
            return false;
        }
        ++role_count(role);
        devices::hid::mouse_attach();
        devices::hid::usb_map_mouse_attached();
    } else {
        if (!devices::hid::joystick_allowed()) {
            debug_logf("usb: gamepad disabled by settings, interface %u of device %u not taken\n", idx, dev_addr);
            return false;
        }
        itf.pad_slot = pad_take(dev_addr, vid, pid);
    }
    itf.role = role;
    return true;
}

enum class MapSource : uint8_t { Table, Parsed, NotParsed };

// Карта полей в s_map[idx]. Дескриптор разбирается здесь и только здесь:
// таблица предметов разборщика велика, а нужна из неё выжимка в полсотни
// байт. Геймпад с битым или слишком большим для разборщика дескриптором
// читается раскладкой из таблицы по VID:PID.
MapSource map_build(Itf& itf, uint8_t idx, uint8_t proto, uint16_t vid, uint16_t pid, const uint8_t* desc, uint16_t desc_len) {
    devices::hid::ReportMap& map         = s_map[idx];
    const devices::hid::ReportMap* fixed = itf.role == Role::Gamepad ? devices::hid::fixed_map(vid, pid, desc_len) : nullptr;
    // Раскладки таблицы сняты по USB: по Bluetooth сначала дескриптор.
    MapSource src = MapSource::NotParsed;
    if ((fixed == nullptr || idx >= kUsbItfs) && devices::hid::report_map_build(desc, desc_len, map)) src = MapSource::Parsed;
    if (src == MapSource::NotParsed && fixed != nullptr) {
        map = *fixed;
        src = MapSource::Table;
    }
    if (itf.role == Role::Mouse && !map.field(devices::hid::Axis::X).present()) {
        // Дескриптор не разобрался или осей в нём нет: раскладка
        // загрузочной мыши задана спецификацией, ею и пользуемся. Мышь при
        // перечислении ушла в протокол отчётов - её надо вернуть в
        // загрузочный, иначе раскладка не та.
        map = devices::hid::kBootMouseMap;
        if (!itf.boot_protocol) {
            // До ответа отчёты не читаются: в протоколе отчётов раскладка не та.
            itf.reports_held     = true;
            const bool requested = proto == HID_ITF_PROTOCOL_MOUSE && tuh_hid_set_protocol(itf.dev, idx, HID_PROTOCOL_BOOT);
            debug_logf("usb: mouse %u/%u without a usable descriptor: %s\n", itf.dev, idx,
                       requested ? "boot protocol requested" : "no boot protocol, reports ignored");
        }
    }
    itf.desc_report_bytes = devices::hid::report_map_bytes(map);
    return src;
}

void log_mount(const Itf& itf, uint8_t idx, MapSource src, const uint8_t* desc, uint16_t desc_len) {
    const devices::hid::ReportMap& map = s_map[idx];
    debug_logf("usb: %s on device %u, interface %u, t=%" PRIu32 " ms\n", role_name(itf.role), itf.dev, idx, platform::mono_ms());
    // Код отказа разборщика рядом со словом: переполнение его таблиц
    // (коллекций, номеров отчёта, назначений) лечится не так, как незнакомая
    // страница.
    debug_logf("usb: descriptor %u B %s (code %u) | axes %u, hat %u, buttons %u, report ids %u | protocol %s, report %u B\n", desc_len,
               src == MapSource::Table    ? "replaced by the table layout"
               : src == MapSource::Parsed ? "parsed"
                                          : "NOT PARSED",
               src == MapSource::Table ? 0u : devices::hid::report_map_last_error(), map.has_axes() ? 1u : 0u, map.hat.present() ? 1u : 0u, map.button_count,
               map.uses_report_ids ? 1u : 0u, itf.boot_protocol ? "boot" : "report", itf.desc_report_bytes);
    dump_descriptor(desc, desc_len);
    dump_report_map(map);
}

// Первый заказ отчёта: дальше каждый следующий заказывается из обработчика
// принятого, иначе поток прекратится после первого. Пульту, который молчит
// до отчёта настройки (DualShock 3), - этот отчёт.
void itf_start(uint8_t dev_addr, uint8_t idx, uint16_t vid, uint16_t pid) {
    if (!tuh_hid_receive_report(dev_addr, idx)) {
        debug_logf("usb: report from device %u not armed\n", dev_addr);
    }
    const devices::hid::PadStartReport start = devices::hid::pad_start_report(devices::hid::pad_kind(vid, pid));
    if (start.len != 0 && !tuh_hid_get_report(dev_addr, idx, start.id, HID_REPORT_TYPE_FEATURE, s_pad_start, start.len)) {
        debug_logf("usb: pad on device %u: start request not sent\n", dev_addr);
    }
}

// Интерфейс с дескриптором: роль, карта, порт устройства. itf заполнен
// подключившим. false - не взят.
bool itf_open(uint8_t idx, uint8_t proto, uint16_t vid, uint16_t pid, const uint8_t* desc, uint16_t desc_len) {
    Itf& itf           = s_itf[idx];
    uint16_t top_page  = 0;
    uint16_t top_usage = 0;
    const bool top     = devices::hid::report_top_usage(desc, desc_len, top_page, top_usage);
    if (s_diag != nullptr && idx < kUsbItfs) {
        HidDiag& d     = s_diag[idx];
        d              = HidDiag{};
        d.live         = true;
        d.itf_protocol = proto;
        d.top_page     = top_page;
        d.top_usage    = top_usage;
        d.desc_len     = desc_len;
        std::memcpy(d.desc, desc, desc_len < sizeof(d.desc) ? desc_len : sizeof(d.desc));
    }

    // None - чужая страница, не берётся.
    const Role role = devices::hid::hid_role_of(proto, top, top_page, top_usage);
    if (role == Role::None) {
        debug_logf("usb: interface %u of device %u not taken: top usage %04x:%04x\n", idx, itf.dev, top_page, top_usage);
        dump_descriptor(desc, desc_len);
        return false;
    }
    if (!role_take(itf, idx, role, vid, pid)) return false;
    s_report_us[idx]    = platform::mono_us();
    const MapSource src = map_build(itf, idx, proto, vid, pid, desc, desc_len);
    // Клавиатура с мышью в одном интерфейсе (составное устройство в
    // протоколе отчётов): мышь читается из того же потока отчётов, своим
    // номером отчёта. В загрузочном протоколе отчётов мыши у такого
    // интерфейса нет.
    const devices::hid::ReportMap& map = s_map[idx];
    itf.kbd_mouse = role == Role::Keyboard && !itf.boot_protocol && map.field(devices::hid::Axis::X).present() && devices::hid::mouse_allowed();
    if (itf.kbd_mouse) {
        ++role_count(Role::Mouse);
        devices::hid::mouse_attach();
        devices::hid::usb_map_mouse_attached();
        debug_logf("usb: keyboard %u/%u also carries a mouse\n", itf.dev, idx);
    }
    if (role == Role::Gamepad) pad_diag_open(itf.pad_slot, vid, pid, map);
    log_mount(itf, idx, src, desc, desc_len);
    return true;
}

// Отпустить всё: зажатое при отключении осталось бы висеть на шине.
// Оставшиеся устройства той же роли пришлют своё состояние следующим
// отчётом. Порт снимается только с последним держателем роли.
void itf_close(uint8_t idx) {
    Itf& itf = s_itf[idx];
    switch (itf.role) {
        case Role::Keyboard:
            --role_count(Role::Keyboard);
            devices::hid::usb_map_keyboard_release_all();
            if (role_count(Role::Keyboard) == 0) devices::hid::keyboard_detach();
            if (itf.kbd_mouse) mouse_release(idx);
            break;
        case Role::Mouse:
            mouse_release(idx);
            break;
        case Role::Gamepad:
            pad_drop(itf.pad_slot);
            break;
        default:
            return;
    }
    debug_logf("usb: interface %u of device %u detached\n", idx, itf.dev);
    itf = Itf{};
}

} // namespace

// Отчёт интерфейса - устройству его роли. Из обработчиков приёма.
void itf_report(uint8_t idx, const uint8_t* report, uint16_t len) {
    Itf& itf        = s_itf[idx];
    const Role role = itf.role;

    // Первый отчёт печатается целиком: по нему видно, что отчёты доходят от
    // устройства, и сразу показывает раскладку - у джойстиков она
    // своя у каждого.
    if (role != Role::None && !itf.first_report) {
        itf.first_report = true;
        log_raw(role_name(role), itf.dev, idx, report, len);
    }

    if (s_diag != nullptr && idx < kUsbItfs) {
        HidDiag& d = s_diag[idx];
        d.last_len = len;
        std::memcpy(d.last, report, len < sizeof(d.last) ? len : sizeof(d.last));
        ++d.reports;
    }

    // Клавиатура в загрузочном протоколе: отчёт короче дескрипторного - по
    // загрузочной раскладке; принявшая протокол, но шлющая полный отчёт,
    // читается по дескриптору. Мышь - одной картой с подключения: по
    // дескриптору в протоколе отчётов, загрузочной - без дескриптора.
    const bool boot_report             = itf.boot_protocol && len < itf.desc_report_bytes;
    const devices::hid::ReportMap& map = s_map[idx];
    switch (role) {
        case Role::Keyboard:
            devices::hid::usb_map_keyboard(boot_report ? kNoMap : map, report, len);
            if (itf.kbd_mouse) devices::hid::usb_map_mouse(map, report, len, idx);
            log_media(map, itf.dev, idx, report, len);
            if (kLogKeys) log_keyboard(itf.dev, idx, report, len);
            break;
        case Role::Mouse:
            if (itf.reports_held) break;
            devices::hid::usb_map_mouse(map, report, len, idx);
            log_mouse(map, report, len);
            break;
        case Role::Gamepad:
            s_report_us[idx] = platform::mono_us();
            log_pad_change(itf.dev, idx, report, len);
            if (devices::hid::pad_gamepad_settle(s_map[idx], report, len)) {
                debug_logf("usb: gamepad %u/%u axis repeats settled at rest\n", itf.dev, idx);
                dump_report_map(map);
            }
            pad_report(itf.pad_slot, map, report, len);
            break;
        default:
            break;
    }
    ++g_hid.reports;
}

// --- Соединения Bluetooth ---

bool hid_remote_open(uint8_t link, uint8_t proto, uint16_t vid, uint16_t pid, const uint8_t* desc, uint16_t len) {
    if (s_map == nullptr || link >= kHidRemotes) return false;
    const auto idx = static_cast<uint8_t>(kUsbItfs + link);
    s_itf[idx]     = Itf{};
    s_itf[idx].dev = static_cast<uint8_t>(kRemoteDev + link);
    return itf_open(idx, proto, vid, pid, desc, len);
}

void hid_remote_report(uint8_t link, const uint8_t* report, uint16_t len) {
    if (link < kHidRemotes) itf_report(static_cast<uint8_t>(kUsbItfs + link), report, len);
}

void hid_remote_close(uint8_t link) {
    if (link < kHidRemotes) itf_close(static_cast<uint8_t>(kUsbItfs + link));
}

const devices::hid::ReportMap& hid_remote_map(uint8_t link) {
    return s_map[kUsbItfs + link];
}

const UsbModule kHidModule = {"HID", hid_stack_up, hid_tick, hid_roles, hid_expected_missing, hid_in_use, hid_log_health};

// --- Обратные вызовы TinyUSB ---
//
// Зовутся из tuh_task, то есть из цикла Core1, а не из прерывания.

} // namespace rp2350::usb

// Обратные вызовы - в глобальной области: TinyUSB объявляет их там, а
// определение внутри пространства стало бы другой функцией.
using namespace rp2350::usb;

extern "C" {

void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t idx, const uint8_t* desc, uint16_t desc_len) {
    if (idx >= kUsbItfs) return;
    const uint8_t proto = tuh_hid_interface_protocol(dev_addr, idx);
    // С чистого: первый отчёт печатается заново после каждого подключения -
    // воткнули то же устройство, должно быть видно, что оно ожило.
    Itf& itf          = s_itf[idx];
    itf               = Itf{};
    itf.dev           = dev_addr;
    itf.boot_protocol = tuh_hid_get_protocol(dev_addr, idx) == HID_PROTOCOL_BOOT;
    uint16_t vid      = 0;
    uint16_t pid      = 0;
    tuh_vid_pid_get(dev_addr, &vid, &pid);
    if (itf_open(idx, proto, vid, pid, desc, desc_len)) itf_start(dev_addr, idx, vid, pid);
}

void tuh_hid_get_report_complete_cb(uint8_t dev_addr, [[maybe_unused]] uint8_t idx, uint8_t report_id, [[maybe_unused]] uint8_t report_type, uint16_t len) {
    // Отчёт Feature просит только запуск геймпада (pad_start_report).
    debug_logf("usb: pad on device %u: start report %02x %s\n", dev_addr, report_id, len != 0 ? "done" : "FAILED");
}

void tuh_hid_umount_cb([[maybe_unused]] uint8_t dev_addr, uint8_t idx) {
    if (idx >= kUsbItfs) return;
    if (s_diag != nullptr) s_diag[idx].live = false;
    itf_close(idx);
}

// Ответ на SET_PROTOCOL, посланный платой (мышь без годного дескриптора):
// загрузочный принят - отчёты читаются загрузочной раскладкой.
void tuh_hid_set_protocol_complete_cb(uint8_t dev_addr, uint8_t idx, uint8_t protocol) {
    if (idx >= kUsbItfs || s_itf[idx].role != Role::Mouse) return;
    Itf& itf          = s_itf[idx];
    itf.boot_protocol = protocol == HID_PROTOCOL_BOOT;
    itf.reports_held  = !itf.boot_protocol;
    debug_logf("usb: mouse %u/%u protocol %s%s\n", dev_addr, idx, itf.boot_protocol ? "boot" : "report", itf.reports_held ? ", reports ignored" : "");
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t idx, const uint8_t* report, uint16_t len) {
    if (idx >= kUsbItfs) return;
    itf_report(idx, report, len);
    // Заказ следующего - здесь: без него устройство замолкает. Не прошёл -
    // подберёт сторожевой виток, поэтому возврат не проверяется.
    tuh_hid_receive_report(dev_addr, idx);
}

} // extern "C"

uint32_t platform::usb_host_hid(UsbHidItf* out, uint32_t max) {
    namespace u = rp2350::usb;
    uint32_t n  = 0;
    if (u::s_diag == nullptr) return 0;
    for (uint8_t i = 0; i < u::kUsbItfs && n < max; ++i) {
        const auto& k = u::s_diag[i];
        if (!k.live) continue;
        UsbHidItf d{};
        d.addr = u::s_itf[i].dev;
        d.idx  = i;
        tuh_vid_pid_get(d.addr, &d.vid, &d.pid);
        d.role         = u::role_bit(u::s_itf[i].role);
        d.itf_protocol = k.itf_protocol;
        d.boot         = u::s_itf[i].boot_protocol;
        d.top_page     = k.top_page;
        d.top_usage    = k.top_usage;
        d.need         = u::s_itf[i].desc_report_bytes;
        d.desc_len     = k.desc_len;
        d.desc         = k.desc;
        d.last_len     = k.last_len;
        d.last         = k.last;
        d.reports      = k.reports;
        out[n++]       = d;
    }
    return n;
}
