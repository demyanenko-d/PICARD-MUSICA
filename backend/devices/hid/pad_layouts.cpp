// SPDX-License-Identifier: MIT
#include "devices/hid/pad_layouts.h"

#include <iterator>

#include "util/le_bytes.h"

namespace devices::hid {
namespace {

// Отчёт kPadMap (сюда переводится и пакет Xbox): шляпка, кнопки 16
// разрядов, четыре оси стиков по 16, курки Z и Rz байтом.
constexpr uint8_t kPadHatByte     = 0;
constexpr uint8_t kPadButtonsByte = 1;
constexpr uint8_t kPadSticksByte  = 3;
constexpr uint8_t kPadZByte       = 11;
constexpr uint8_t kPadRzByte      = 12;
static_assert(kPadRzByte + 1 == kPadReportBytes, "the report ends with Rz");

constexpr Field axis_field(uint8_t report_id, uint16_t bit, uint8_t size, int32_t lo, int32_t hi) {
    Field f{};
    f.report_id   = report_id;
    f.bit_size    = size;
    f.bit_offset  = bit;
    f.logical_min = lo;
    f.logical_max = hi;
    return f;
}

constexpr Field axis8(uint8_t report_id, uint16_t bit) {
    return axis_field(report_id, bit, 8, 0, 255);
}

// Кнопки по разрядам, в общем порядке раскладок.
template <uint8_t N>
constexpr void put_buttons(ReportMap& m, uint8_t report_id, const uint16_t (&bits)[N]) {
    static_assert(N <= kMaxButtons, "button list fits the map");
    m.button_count = N;
    for (uint8_t i = 0; i < N; ++i) {
        m.button[i].report_id  = report_id;
        m.button[i].bit_offset = bits[i];
    }
    m.uses_report_ids = report_id != 0;
}

// DragonRise 0079:0011 (DVTech JS19 и похожие, дескриптор 101 Б):
// объявлены оси X, X, X, X, Y по байту, а настоящие оси - байты 3 и 4;
// байты 0-2 и тетрада за осями не используются. Десять кнопок с разряда 44.
constexpr uint16_t kDragonRiseButtons[] = {44, 45, 46, 47, 48, 49, 50, 51, 52, 53};
constexpr ReportMap dragonrise_map() {
    ReportMap m{};
    m.field(Axis::X) = axis8(0, 24);
    m.field(Axis::Y) = axis8(0, 32);
    put_buttons(m, 0, kDragonRiseButtons);
    return m;
}

// DualShock 4 по USB, отчёт 1; смещения - от байта за номером. Стики -
// байты 0-3, шляпка - младшая тетрада байта 4, кнопки - старшая тетрада
// байта 4 и байты 5-6, курки - байты 7 и 8.
constexpr uint8_t kPsReport      = 1;
constexpr uint16_t kDs4Buttons[] = {37, 38, 36, 39, 40, 41, 44, 45, 46, 47, 48, 42, 43};
constexpr ReportMap ds4_map() {
    ReportMap m{};
    m.field(Axis::X)  = axis8(kPsReport, 0);
    m.field(Axis::Y)  = axis8(kPsReport, 8);
    m.field(Axis::Rx) = axis8(kPsReport, 16);
    m.field(Axis::Ry) = axis8(kPsReport, 24);
    m.field(Axis::Z)  = axis8(kPsReport, 56);
    m.field(Axis::Rz) = axis8(kPsReport, 64);
    m.hat             = axis_field(kPsReport, 32, 4, 0, 7);
    put_buttons(m, kPsReport, kDs4Buttons);
    return m;
}

// Порядок разрядов крестовины: вверх, вправо, вниз,
// влево - и вниз, вверх, вправо, влево.
constexpr int32_t kDpadUrdl = 0 | (1 << 2) | (2 << 4) | (3 << 6);
constexpr int32_t kDpadDurl = 2 | (0 << 2) | (1 << 4) | (3 << 6);

// Switch Pro 057e:2009 по USB, отчёт 0x30, байты - от байта за номером:
// дескриптор описывает другую раскладку, по нему счётчик времени в байте 0
// читается кнопками. Байт 1 - батарея; 2 - Y, X, B, A, SR, SL, R, ZR; 3 -
// минус, плюс, правый и левый стик, Home, Capture; 4 - крестовина вниз,
// вверх, вправо, влево, SR, SL, L, ZL. Стики по 12 бит с байтов 5 и 8, ось
// Y вверх растёт.
constexpr uint8_t kSwitchReport     = 0x30;
constexpr uint16_t kSwitchButtons[] = {18, 19, 16, 17, 38, 22, 39, 23, 24, 25, 27, 26, 28, 29};
constexpr ReportMap switch_pro_map() {
    ReportMap m{};
    m.field(Axis::X)  = axis_field(kSwitchReport, 40, 12, 0, 4095);
    m.field(Axis::Y)  = axis_field(kSwitchReport, 52, 12, 4095, 0);
    m.field(Axis::Rx) = axis_field(kSwitchReport, 64, 12, 0, 4095);
    m.field(Axis::Ry) = axis_field(kSwitchReport, 76, 12, 4095, 0);
    m.hat             = axis_field(kSwitchReport, 32, 4, kDpadDurl, -1);
    put_buttons(m, kSwitchReport, kSwitchButtons);
    return m;
}

// DualShock 3 по USB, отчёт 1 (054c:0268):
// дескриптор объявляет крестовину кнопками, по нему она даёт "огонь". Байт 1 -
// выбор, L3, R3, старт, затем крестовина вверх, вправо, вниз, влево;
// байт 2 - L2, R2, L1, R1, треугольник, круг, крест, квадрат; байт 3 -
// главная; стики - байты 5-8.
constexpr uint16_t kDs3Buttons[] = {22, 21, 23, 20, 18, 19, 8, 11, 9, 10, 24, 16, 17};
constexpr ReportMap ds3_map() {
    ReportMap m{};
    m.field(Axis::X)  = axis8(kPsReport, 40);
    m.field(Axis::Y)  = axis8(kPsReport, 48);
    m.field(Axis::Rx) = axis8(kPsReport, 56);
    m.field(Axis::Ry) = axis8(kPsReport, 64);
    m.hat             = axis_field(kPsReport, 12, 4, kDpadUrdl, -1); // разряды крестовины
    put_buttons(m, kPsReport, kDs3Buttons);
    return m;
}

// DualSense по USB, отчёт 1: стики и курки - байты 0-5, байт 6 - счётчик,
// шляпка - младшая тетрада байта 7, кнопки - старшая тетрада байта 7 и
// байты 8-9.
constexpr uint16_t kDualSenseButtons[] = {61, 62, 60, 63, 64, 65, 68, 69, 70, 71, 72, 66, 67};
constexpr ReportMap dualsense_map() {
    ReportMap m{};
    m.field(Axis::X)  = axis8(kPsReport, 0);
    m.field(Axis::Y)  = axis8(kPsReport, 8);
    m.field(Axis::Rx) = axis8(kPsReport, 16);
    m.field(Axis::Ry) = axis8(kPsReport, 24);
    m.field(Axis::Z)  = axis8(kPsReport, 32);
    m.field(Axis::Rz) = axis8(kPsReport, 40);
    m.hat             = axis_field(kPsReport, 56, 4, 0, 7);
    put_buttons(m, kPsReport, kDualSenseButtons);
    return m;
}

// Отчёт перевода Xbox: одиннадцать кнопок с разряда 8.
constexpr uint16_t kPadButtons[] = {8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18};
constexpr ReportMap pad_map() {
    ReportMap m{};
    m.hat             = axis_field(0, kPadHatByte * 8, 4, 0, 7);
    m.field(Axis::X)  = axis_field(0, kPadSticksByte * 8, 16, -32768, 32767);
    m.field(Axis::Y)  = axis_field(0, (kPadSticksByte + 2) * 8, 16, -32768, 32767);
    m.field(Axis::Rx) = axis_field(0, (kPadSticksByte + 4) * 8, 16, -32768, 32767);
    m.field(Axis::Ry) = axis_field(0, (kPadSticksByte + 6) * 8, 16, -32768, 32767);
    m.field(Axis::Z)  = axis8(0, kPadZByte * 8);
    m.field(Axis::Rz) = axis8(0, kPadRzByte * 8);
    put_buttons(m, 0, kPadButtons);
    return m;
}

constexpr ReportMap kDragonRise = dragonrise_map();
constexpr ReportMap kDs3        = ds3_map();
constexpr ReportMap kDs4        = ds4_map();
constexpr ReportMap kDualSense  = dualsense_map();
constexpr ReportMap kSwitchPro  = switch_pro_map();

struct Fixed {
    uint16_t vid;
    uint16_t pid;
    uint16_t desc_len; // 0 - любая
    const ReportMap* map;
    PadKind kind;
};
constexpr uint16_t kSony          = 0x054c;
constexpr uint16_t kVidDragonRise = 0x0079;
constexpr uint16_t kVidNintendo   = 0x057e;
constexpr Fixed kFixed[]          = {
    {kVidDragonRise, 0x0011, 101, &kDragonRise, PadKind::Hid},  // DragonRise, оси не там, где объявлены
    {kSony, 0x0268, 0, &kDs3, PadKind::Ds3},                    // DualShock 3, крестовина кнопками
    {kSony, 0x05c4, 0, &kDs4, PadKind::Ds4},                    // DualShock 4
    {kSony, 0x09cc, 0, &kDs4, PadKind::Ds4},                    // DualShock 4, вторая ревизия
    {kSony, 0x0ba0, 0, &kDs4, PadKind::Ds4},                    // приёмник DualShock 4
    {kSony, 0x0ce6, 0, &kDualSense, PadKind::DualSense},        // DualSense
    {kSony, 0x0df2, 0, &kDualSense, PadKind::DualSense},        // DualSense Edge
    {kVidNintendo, 0x2009, 0, &kSwitchPro, PadKind::SwitchPro}, // Switch Pro, отчёт 0x30 не по дескриптору
};

// Имена кнопок по порядку раскладок выше, по видам PadKind.
struct Names {
    const char* kind;
    const char* const* button;
    uint8_t buttons;
    const char* trigger[2]; // Z и Rz
};
constexpr const char* kXboxButtons[] = {"A", "B", "X", "Y", "LB", "RB", "BACK", "START", "LS", "RS", "GUIDE"};
constexpr const char* kDs3Names[]    = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1", "SELECT", "START", "L3", "R3", "PS", "L2", "R2"};
constexpr const char* kDs4Names[]    = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1", "SHARE", "OPTIONS", "L3", "R3", "PS", "L2", "R2"};
constexpr const char* kSenseNames[]  = {"CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1", "CREATE", "OPTIONS", "L3", "R3", "PS", "L2", "R2"};
constexpr const char* kSwitchNames[] = {"B", "A", "Y", "X", "L", "R", "ZL", "ZR", "MINUS", "PLUS", "LS", "RS", "HOME", "CAPTURE"};
static_assert(std::size(kXboxButtons) == std::size(kPadButtons), "a name for every Xbox button");
static_assert(std::size(kDs3Names) == std::size(kDs3Buttons), "a name for every DS3 button");
static_assert(std::size(kDs4Names) == std::size(kDs4Buttons), "a name for every DS4 button");
static_assert(std::size(kSenseNames) == std::size(kDualSenseButtons), "a name for every DualSense button");
static_assert(std::size(kSwitchNames) == std::size(kSwitchButtons), "a name for every Switch button");
// Кнопок в пакете Xbox - по именам; разметка XboxLayout::buttons той же длины.
constexpr uint8_t kXboxButtonCount = std::size(kXboxButtons);
constexpr Names kNames[]           = {
    {"GAMEPAD", nullptr, 0, {nullptr, nullptr}},
    {"XBOX", kXboxButtons, kXboxButtonCount, {"LT", "RT"}},
    {"DS3", kDs3Names, std::size(kDs3Names), {nullptr, nullptr}},
    {"DS4", kDs4Names, std::size(kDs4Names), {"L2", "R2"}},
    {"DUALSENSE", kSenseNames, std::size(kSenseNames), {"L2", "R2"}},
    {"SWITCH PRO", kSwitchNames, std::size(kSwitchNames), {nullptr, nullptr}},
};
static_assert(std::size(kNames) == static_cast<uint8_t>(PadKind::SwitchPro) + 1u, "names for every kind");

// Пакет Xbox: где что лежит. Разряд 8 - кнопки в пакете нет.
struct Bit {
    uint8_t byte;
    uint8_t bit;
};
struct XboxLayout {
    uint8_t type;    // байт 0 пакета с кнопками
    uint8_t min_len; // до последнего байта стиков
    uint8_t dpad;    // байт крестовины: вверх 1, вниз 2, влево 4, вправо 8
    Bit buttons[kXboxButtonCount];
    uint8_t lt;
    uint8_t rt;
    bool wide_triggers; // курки по 16 разрядов (0..1023), а не байтом
    uint8_t sticks;     // LX, LY, RX, RY по 16 разрядов, вверх положителен
};
// Xbox 360 по проводу: пакет 0x00 длиной 20.
constexpr XboxLayout k360 = {
    0x00, 14, 2, {{3, 4}, {3, 5}, {3, 6}, {3, 7}, {3, 0}, {3, 1}, {2, 5}, {2, 4}, {2, 6}, {2, 7}, {3, 2}}, 4, 5, false, 6,
};
// Xbox One и Series (GIP): пакет 0x20. Кнопка Xbox идёт своим пакетом 0x07
// и здесь не читается.
constexpr XboxLayout kOne = {
    0x20, 18, 5, {{4, 4}, {4, 5}, {4, 6}, {4, 7}, {5, 4}, {5, 5}, {4, 3}, {4, 2}, {5, 6}, {5, 7}, {0, 8}}, 6, 8, true, 10,
};

// Крестовина разрядами в шляпку. Противоположные разом гасят друг друга.
uint8_t dpad_hat(uint8_t d) {
    constexpr uint8_t kHat[3][3] = {
        {7, 0, 1}, // вверх: влево, прямо, вправо
        {6, 8, 2},
        {5, 4, 3},
    };
    const int32_t dx = ((d >> 3) & 1) - ((d >> 2) & 1);
    const int32_t dy = ((d >> 1) & 1) - (d & 1);
    return kHat[dy + 1][dx + 1];
}

using util::le16;

uint8_t trigger(const uint8_t* in, uint8_t at, bool wide) {
    if (!wide) return in[at];
    const uint16_t v = le16(in + at) >> 2;
    return static_cast<uint8_t>(v > 255u ? 255u : v);
}

} // namespace

constexpr ReportMap kPadMap = pad_map();

PadKind pad_kind(uint16_t vid, uint16_t pid) {
    for (const Fixed& f : kFixed) {
        if (f.vid == vid && f.pid == pid) return f.kind;
    }
    return PadKind::Hid;
}

PadStartReport pad_start_report(PadKind kind) {
    if (kind == PadKind::Ds3) return {0xf2, 17};
    return {0, 0};
}

const char* pad_kind_name(PadKind kind) {
    return kNames[static_cast<uint8_t>(kind)].kind;
}

const char* pad_button_name(PadKind kind, uint8_t i) {
    const Names& n = kNames[static_cast<uint8_t>(kind)];
    return i < n.buttons ? n.button[i] : nullptr;
}

const char* pad_trigger_name(PadKind kind, bool right) {
    return kNames[static_cast<uint8_t>(kind)].trigger[right ? 1 : 0];
}

const ReportMap* fixed_map(uint16_t vid, uint16_t pid, uint16_t desc_len) {
    for (const Fixed& f : kFixed) {
        if (f.vid == vid && f.pid == pid && (f.desc_len == 0 || f.desc_len == desc_len)) return f.map;
    }
    return nullptr;
}

bool xbox_to_pad(XboxProto proto, const uint8_t* in, uint16_t len, uint8_t (&out)[kPadReportBytes]) {
    const XboxLayout& l = proto == XboxProto::X360 ? k360 : kOne;
    if (in == nullptr || len < l.min_len || in[0] != l.type) return false;
    out[kPadHatByte] = dpad_hat(static_cast<uint8_t>(in[l.dpad] & 0x0fu));
    uint16_t b       = 0;
    for (uint8_t i = 0; i < kXboxButtonCount; ++i) {
        const Bit& k = l.buttons[i];
        if (k.bit < 8 && ((in[k.byte] >> k.bit) & 1u) != 0) b = static_cast<uint16_t>(b | (1u << i));
    }
    out[kPadButtonsByte]     = static_cast<uint8_t>(b);
    out[kPadButtonsByte + 1] = static_cast<uint8_t>(b >> 8);
    for (uint8_t a = 0; a < 4; ++a) {
        uint16_t v = le16(in + l.sticks + 2 * a);
        // Y у Xbox вверх положителен, в HID - вниз. Инверсия разрядов
        // переводит -32768..32767 в 32767..-32768 без переполнения.
        if ((a & 1u) != 0) v = static_cast<uint16_t>(~v);
        out[kPadSticksByte + 2 * a]     = static_cast<uint8_t>(v);
        out[kPadSticksByte + 2 * a + 1] = static_cast<uint8_t>(v >> 8);
    }
    out[kPadZByte]  = trigger(in, l.lt, l.wide_triggers);
    out[kPadRzByte] = trigger(in, l.rt, l.wide_triggers);
    return true;
}

} // namespace devices::hid
