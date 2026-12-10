// SPDX-License-Identifier: MIT
// Геймпады мимо дескриптора: раскладки из таблицы по VID:PID (DragonRise
// 0079:0011, DualShock 3, 4, DualSense) и перевод пакетов Xbox 360 и One в
// общий отчёт. Проверяется то, что доходит до порта Kempston.

#include "testing.h"

#include <cstdio>
#include <string>

#include "devices/hid/joystick.h"
#include "devices/hid/keyboard.h"
#include "devices/hid/pad_file.h"
#include "devices/hid/pad_layouts.h"
#include "devices/hid/pad_profile.h"
#include "devices/hid/report_map.h"
#include "devices/hid/usb_map.h"

using namespace devices::hid;

namespace {

uint8_t kempston(const ReportMap& map, const uint8_t* report, uint16_t len) {
    pad_gamepad(0, map, report, len);
    return joystick_state();
}

// Дескриптор геймпада 0079:0011 из журнала платы (101 Б): оси X, X, X, X, Y.
// clang-format off
const uint8_t kDragonRiseDesc[] = {
    0x05, 0x01, 0x09, 0x04, 0xA1, 0x01, 0xA1, 0x02, 0x75, 0x08, 0x95, 0x05, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x35, 0x00, 0x46, 0xFF, 0x00, 0x09, 0x30,
    0x09, 0x30, 0x09, 0x30, 0x09, 0x30, 0x09, 0x31, 0x81, 0x02, 0x75, 0x04, 0x95, 0x01, 0x25, 0x07, 0x46, 0x3B, 0x01, 0x65, 0x14, 0x09, 0x00, 0x81,
    0x42, 0x65, 0x00, 0x75, 0x01, 0x95, 0x0A, 0x25, 0x01, 0x45, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x0A, 0x81, 0x02, 0x06, 0x00, 0xFF, 0x75, 0x01,
    0x95, 0x0A, 0x25, 0x01, 0x45, 0x01, 0x09, 0x01, 0x81, 0x02, 0xC0, 0xA1, 0x02, 0x75, 0x08, 0x95, 0x04, 0x46, 0xFF, 0x00, 0x26, 0xFF, 0x00, 0x09,
    0x02, 0x91, 0x02, 0xC0, 0xC0,
};
// clang-format on
static_assert(sizeof(kDragonRiseDesc) == 101, "descriptor length from the board log");

void table_tests() {
    CHECK(fixed_map(0x0079, 0x0011, 101) != nullptr);
    // Другая длина - другая ревизия, она читается по своему дескриптору.
    CHECK(fixed_map(0x0079, 0x0011, 100) == nullptr);
    CHECK(fixed_map(0x054c, 0x05c4, 507) != nullptr);
    CHECK(fixed_map(0x054c, 0x0ce6, 0) != nullptr);
    CHECK(fixed_map(0x054c, 0x0268, 148) != nullptr);
    CHECK(fixed_map(0x1234, 0x5678, 64) == nullptr);

    // Имена органов для редактора: по виду пульта и порядку раскладки.
    CHECK(pad_kind(0x054c, 0x0268) == PadKind::Ds3);
    CHECK(pad_kind(0x057e, 0x2009) == PadKind::SwitchPro);
    CHECK(pad_kind(0x0079, 0x0011) == PadKind::Hid);
    // Отчёт запуска - только у DualShock 3, и он влезает в буфер порта.
    CHECK_EQ(static_cast<int>(pad_start_report(PadKind::Ds3).id), 0xf2);
    CHECK(pad_start_report(PadKind::Ds3).len != 0 && pad_start_report(PadKind::Ds3).len <= kPadStartReportMax);
    CHECK_EQ(static_cast<int>(pad_start_report(PadKind::Ds4).len), 0);
    CHECK_EQ(static_cast<int>(pad_start_report(PadKind::Hid).len), 0);
    CHECK(std::string(pad_button_name(PadKind::Ds3, 3)) == "TRIANGLE");
    CHECK(std::string(pad_button_name(PadKind::SwitchPro, 0)) == "B");
    CHECK(std::string(pad_button_name(PadKind::Xbox, 10)) == "GUIDE");
    CHECK(pad_button_name(PadKind::Xbox, 11) == nullptr);
    CHECK(pad_button_name(PadKind::Hid, 0) == nullptr);
    CHECK(std::string(pad_trigger_name(PadKind::Xbox, true)) == "RT");
    CHECK(pad_trigger_name(PadKind::Ds3, false) == nullptr);
}

// Отчёты 054c:0268 из журнала платы (49 Б, первые 16 - как в журнале).
void ds3_tests() {
    const ReportMap& map = *fixed_map(0x054c, 0x0268, 148);
    uint8_t r[49]        = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x80, 0x80, 0x80};
    joystick_reset();
    CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    r[2] = 0x40; // крестовина вниз - не огонь
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyDown);
    r[2] = 0x90; // вверх и влево
    CHECK_EQ(kempston(map, r, sizeof(r)), static_cast<uint8_t>(kJoyUp | kJoyLeft));
    r[2] = 0x20;
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyRight);
    r[2] = 0x00;
    r[3] = 0x40; // крест
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyFire);
    r[3] = 0x02; // R2 - по умолчанию пусто: огонь только у кнопок 1..4
    CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    r[3] = 0x00;
    r[6] = 0x00; // левый стик влево
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyLeft);
    pad_gamepad_release_all();
}

void dragonrise_tests() {
    // По дескриптору ось X - байт 0, в покое 0x01: "влево" без касания.
    ReportMap parsed;
    CHECK(report_map_build(kDragonRiseDesc, sizeof(kDragonRiseDesc), parsed));
    const uint8_t rest[8] = {0x01, 0x7F, 0x7F, 0x7F, 0x7F, 0x0F, 0x00, 0x00};
    joystick_reset();
    CHECK_EQ(kempston(parsed, rest, sizeof(rest)), kJoyLeft);

    // Без таблицы: повторы X (байты 1-3) выбираются по отчёту покоя, байт 0
    // у края отброшен. Байты 1 и 2 в журналах не двигаются, настоящий X - 3.
    CHECK_EQ(static_cast<int>(parsed.repeat[0].count), 3);
    CHECK(pad_gamepad_settle(parsed, rest, sizeof(rest)));
    CHECK(!pad_gamepad_settle(parsed, rest, sizeof(rest)));
    CHECK_EQ(parsed.field(Axis::X).bit_offset, 8);
    CHECK_EQ(static_cast<int>(parsed.repeat[0].count), 2);
    CHECK_EQ(kempston(parsed, rest, sizeof(rest)), 0);
    const uint8_t parsed_left_down[8] = {0x01, 0x7F, 0x7F, 0x00, 0xFF, 0x0F, 0x00, 0x00};
    CHECK_EQ(kempston(parsed, parsed_left_down, sizeof(parsed_left_down)), static_cast<uint8_t>(kJoyLeft | kJoyDown));
    const uint8_t parsed_right[8] = {0x01, 0x7F, 0x7F, 0xFF, 0x7F, 0x0F, 0x00, 0x00};
    CHECK_EQ(kempston(parsed, parsed_right, sizeof(parsed_right)), kJoyRight);

    const ReportMap& map = *fixed_map(0x0079, 0x0011, sizeof(kDragonRiseDesc));
    // Кнопки таблицы совпадают с найденными разборщиком.
    CHECK_EQ(static_cast<int>(map.button_count), static_cast<int>(parsed.button_count));
    for (uint8_t i = 0; i < map.button_count; ++i) {
        CHECK_EQ(map.button[i].bit_offset, parsed.button[i].bit_offset);
    }
    CHECK_EQ(kempston(map, rest, sizeof(rest)), 0);
    const uint8_t left_down[8] = {0x01, 0x7F, 0x7F, 0x00, 0xFF, 0x0F, 0x00, 0x00};
    CHECK_EQ(kempston(map, left_down, sizeof(left_down)), static_cast<uint8_t>(kJoyLeft | kJoyDown));
    const uint8_t fire[8] = {0x01, 0x7F, 0x7F, 0x7F, 0x7F, 0x1F, 0x00, 0x00}; // кнопка 1 - разряд 44
    CHECK_EQ(kempston(map, fire, sizeof(fire)), kJoyFire);
    const uint8_t fire10[8] = {0x01, 0x7F, 0x7F, 0x7F, 0x7F, 0x0F, 0x20, 0x00}; // кнопка 10 - разряд 53, пусто
    CHECK_EQ(kempston(map, fire10, sizeof(fire10)), 0);
}

// Оба стика одними назначениями X, Y, X, Y: правят оба, первое вхождение
// не теряется. Стик, зажатый при подключении, отброшен до переподключения.
void twin_stick_tests() {
    // clang-format off
    const uint8_t desc[] = {
        0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x04,
        0x09, 0x30, 0x09, 0x31, 0x09, 0x30, 0x09, 0x31, 0x81, 0x02,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x08, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0xC0,
    };
    // clang-format on
    ReportMap map;
    CHECK(report_map_build(desc, sizeof(desc), map));
    CHECK_EQ(static_cast<int>(map.repeat[0].count), 1);
    CHECK_EQ(static_cast<int>(map.repeat[1].count), 1);
    uint8_t r[5] = {0x80, 0x80, 0x80, 0x80, 0x00};
    CHECK(pad_gamepad_settle(map, r, sizeof(r)));
    joystick_reset();
    CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    r[0] = 0x00; // левый стик влево
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyLeft);
    r[0] = 0x80;
    r[3] = 0xFF; // правый стик вниз
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyDown);

    ReportMap held;
    CHECK(report_map_build(desc, sizeof(desc), held));
    const uint8_t held_rest[5] = {0x00, 0x80, 0x80, 0x80, 0x00}; // левый стик держат влево
    CHECK(pad_gamepad_settle(held, held_rest, sizeof(held_rest)));
    CHECK_EQ(held.field(Axis::X).bit_offset, 16);
    CHECK_EQ(static_cast<int>(held.repeat[0].count), 0);
    CHECK_EQ(kempston(held, held_rest, sizeof(held_rest)), 0);
    pad_gamepad_release_all();
}

// Строка матрицы на порту клавиатуры: ноль - нажата.
uint8_t kbd_row(uint8_t row) {
    return static_cast<uint8_t>(keyboard_page()[static_cast<uint8_t>(~(1u << row))] & 0x1fu);
}

// Профиль: кнопки на клавиши Спектрума и второй огонь, два гнезда
// складываются, отпущенное гнездо гаснет.
void profile_tests() {
    // Покой и одна нажатая кнопка - набор органов.
    ReportMap map;
    // clang-format off
    const uint8_t desc[] = {
        0x05, 0x01, 0x09, 0x05, 0xA1, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x02, 0x09, 0x30, 0x09, 0x31, 0x81, 0x02,
        0x05, 0x09, 0x19, 0x01, 0x29, 0x08, 0x25, 0x01, 0x75, 0x01, 0x95, 0x08, 0x81, 0x02, 0xC0,
    };
    // clang-format on
    CHECK(report_map_build(desc, sizeof(desc), map));
    PadControls c         = 1;
    const uint8_t rest[3] = {0x80, 0x80, 0x00};
    CHECK(pad_controls(map, rest, sizeof(rest), c));
    CHECK(c == 0);
    const uint8_t b2_left[3] = {0x00, 0x80, 0x02};
    CHECK(pad_controls(map, b2_left, sizeof(b2_left), c));
    CHECK(c == ((PadControls{1} << 1) | (PadControls{1} << pad_axis_control(Axis::X, false))));

    PadProfile p   = kDefaultPadProfile;
    p.target[0][0] = target_key(7, 0); // кнопка 1 - SPACE
    p.target[0][1] = target_key(0, 0); // и CAPS SHIFT
    p.target[1][0] = target_joy(5);    // кнопка 2 - второй огонь
    PadOutput o    = pad_apply(p, PadControls{1});
    CHECK_EQ(o.joy, 0);
    CHECK_EQ(o.rows[7], 1);
    CHECK_EQ(o.rows[0], 1);
    // Второй огонь доходит, раз назначен: переключателя ширины нет.
    CHECK_EQ(pad_apply(p, PadControls{2}).joy, kJoyFire2);

    // Профиль по умолчанию: кнопки 1..4 - FIRE..FIRE4, восьмая пуста.
    o = pad_apply(kDefaultPadProfile, (PadControls{1} << 7) | (PadControls{1} << (kPadHatFirst + 3)));
    CHECK_EQ(o.joy, kJoyLeft);
    CHECK_EQ(pad_apply(kDefaultPadProfile, PadControls{0xf}).joy, 0xf0);

    // Два гнезда: клавиша от одного и огонь от другого живут вместе.
    const PadProfile profiles[kPadProfiles] = {p, kDefaultPadProfile, kDefaultPadProfile};
    joystick_reset();
    keyboard_reset();
    const uint8_t a = pad_slot_take(1);
    const uint8_t b = pad_slot_take(1);
    CHECK_EQ(static_cast<int>(a), 0);
    CHECK_EQ(static_cast<int>(b), 1);
    CHECK_EQ(static_cast<int>(pad_slot_take(1)), static_cast<int>(kPadNoSlot));
    pad_slot_bind(a, &profiles);
    const uint8_t b1[3] = {0x80, 0x80, 0x01};
    pad_gamepad(a, map, b1, sizeof(b1));
    pad_gamepad(b, map, b1, sizeof(b1));
    CHECK_EQ(joystick_state(), kJoyFire);
    CHECK_EQ(kbd_row(7), 0x1e);
    // Отпустил первый: клавиша ушла, огонь второго остался.
    pad_gamepad(a, map, rest, sizeof(rest));
    CHECK_EQ(kbd_row(7), 0x1f);
    CHECK_EQ(joystick_state(), kJoyFire);
    // Профиль 2 первого пульта - по умолчанию: кнопка 1 - огонь.
    pad_slot_select(a, 1);
    pad_gamepad(b, map, rest, sizeof(rest));
    pad_gamepad(a, map, b1, sizeof(b1));
    CHECK_EQ(joystick_state(), kJoyFire);
    CHECK_EQ(kbd_row(7), 0x1f);
    pad_slot_select(a, 0);
    pad_gamepad(a, map, b1, sizeof(b1));
    CHECK_EQ(kbd_row(7), 0x1e);
    // Выдернули - зажатое не висит, гнездо свободно.
    pad_slot_give(a);
    CHECK_EQ(kbd_row(7), 0x1f);
    CHECK_EQ(joystick_state(), 0);
    CHECK_EQ(static_cast<int>(pad_slot_take(1)), 0);
    pad_slot_give(0);
    pad_slot_give(1);
}

// Записанный пульт: по номеру точно, иначе по модели.
void entry_tests() {
    PadEntry e[kPadEntries] = {};
    const auto put          = [](PadEntry& x, uint16_t vid, uint16_t pid, uint32_t crc) {
        x.vid[0] = static_cast<uint8_t>(vid);
        x.vid[1] = static_cast<uint8_t>(vid >> 8);
        x.pid[0] = static_cast<uint8_t>(pid);
        x.pid[1] = static_cast<uint8_t>(pid >> 8);
        for (uint8_t i = 0; i < 4; ++i) {
            x.serial_crc[i] = static_cast<uint8_t>(crc >> (8 * i));
        }
    };
    put(e[0], 0x054c, 0x0268, 0x11111111u);
    put(e[1], 0x054c, 0x0268, 0x22222222u);
    put(e[2], 0x0079, 0x0011, 0);
    CHECK(pad_entry_find(e, 0x054c, 0x0268, 0x22222222u) == &e[1]);
    CHECK(pad_entry_find(e, 0x054c, 0x0268, 0) == &e[0]); // номер ещё не прочитан
    CHECK(pad_entry_find(e, 0x054c, 0x0268, 0x33333333u) == &e[0]);
    CHECK(pad_entry_find(e, 0x0079, 0x0011, 0) == &e[2]);
    CHECK(pad_entry_find(e, 0x045e, 0x028e, 0) == nullptr);
    CHECK(pad_entry_find(e, 0, 0, 0) == nullptr); // пустые места не находятся
    CHECK(pad_entry_find(nullptr, 0x054c, 0x0268, 0) == nullptr);

    // Привязка из хранилища, которое ставит применение настроек.
    static PadStore store = {};
    store.entry[2]        = e[2];
    const uint8_t slot    = pad_slot_take(1);
    CHECK(slot != kPadNoSlot);
    pad_store_set(nullptr, 0);
    CHECK(!pad_slot_bind_stored(slot, 0x0079, 0x0011, 0, PadKind::Hid));
    pad_store_set(reinterpret_cast<const uint8_t*>(&store), sizeof(store));
    CHECK(pad_slot_bind_stored(slot, 0x0079, 0x0011, 0, PadKind::Hid));
    CHECK(!pad_slot_bind_stored(slot, 0x045e, 0x028e, 0, PadKind::Hid));
    CHECK(&pad_slot_profile(slot) == &kDefaultPadProfile);
    // Xbox без записи - встроенный пресет, вид от драйвера, не от VID:PID.
    CHECK(!pad_slot_bind_stored(slot, 0x045e, 0x028e, 0, PadKind::Xbox));
    CHECK(&pad_slot_profile(slot) == &pad_preset(PadKind::Xbox)->profile[0]);
    pad_store_set(nullptr, 0);
    pad_slot_give(slot);
}

// Отчёты 057e:2009 из журнала платы: счётчик в байте 1 кнопками не
// читается, ось Y вверх растёт, крестовина - байт 5.
void switch_pro_tests() {
    CHECK(fixed_map(0x057e, 0x2009, 203) != nullptr);
    const ReportMap& map = *fixed_map(0x057e, 0x2009, 203);
    uint8_t r[64]        = {0x30, 0x01, 0x60, 0x00, 0x80, 0x00, 0x00, 0x08, 0x7F, 0x00, 0x08, 0x7F, 0x0A};
    joystick_reset();
    for (uint8_t t = 0; t < 32; ++t) {
        r[1] = t;
        CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    }
    // Первый отчёт пульта - ответ 0x81, не трогает ничего.
    const uint8_t hello[16] = {0x81, 0x01, 0x00, 0x03, 0x20, 0x20, 0x07, 0x14, 0x9F, 0x7B};
    CHECK_EQ(kempston(map, hello, sizeof(hello)), 0);
    r[5] = 0x02; // крестовина вверх
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyUp);
    r[5] = 0x05; // вниз и вправо
    CHECK_EQ(kempston(map, r, sizeof(r)), static_cast<uint8_t>(kJoyDown | kJoyRight));
    r[5] = 0x00;
    r[7] = 0xF8; // левый стик до упора вверх: Y = 4095
    r[8] = 0xFF;
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyUp);
    r[7] = 0x08;
    r[8] = 0x00; // вниз: Y = 0
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyDown);
    r[8] = 0x7F;
    r[6] = 0xFF; // вправо: X = 4095, старшая тетрада X - младшая байта 7
    r[7] = 0x0F;
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyRight);
    r[6] = 0x00;
    r[7] = 0x08;
    r[3] = 0x04; // B
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyFire);
    pad_gamepad_release_all();
}

void ds4_tests() {
    const ReportMap& map = *fixed_map(0x054c, 0x09cc, 0);
    uint8_t r[64]        = {0x01, 0x80, 0x80, 0x80, 0x80, 0x08};
    joystick_reset();
    CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    r[5] = 0x00; // шляпка вверх
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyUp);
    r[5] = 0x28; // покой шляпки, крест
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyFire);
    r[5] = 0x08;
    r[1] = 0x00; // левый стик влево
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyLeft);
    r[1] = 0x80;
    r[7] = 0x01; // PS - по умолчанию пусто
    CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    r[7] = 0x00;
    r[5] = 0x28;
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyFire);
    // Отчёт другого номера не трогает состояние.
    const uint8_t other[10] = {0x05, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    CHECK_EQ(kempston(map, other, sizeof(other)), kJoyFire);
    pad_gamepad_release_all();
}

void dualsense_tests() {
    const ReportMap& map = *fixed_map(0x054c, 0x0ce6, 0);
    uint8_t r[64]        = {0x01, 0x80, 0x80, 0x80, 0x80, 0x00, 0x00, 0x33, 0x08};
    joystick_reset();
    CHECK_EQ(kempston(map, r, sizeof(r)), 0);
    r[8] = 0x02; // шляпка вправо
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyRight);
    r[8] = 0x28; // крест
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyFire);
    r[8] = 0x08;
    r[2] = 0xFF; // левый стик вниз
    CHECK_EQ(kempston(map, r, sizeof(r)), kJoyDown);
    pad_gamepad_release_all();
}

void put16(uint8_t* p, int16_t v) {
    p[0] = static_cast<uint8_t>(static_cast<uint16_t>(v));
    p[1] = static_cast<uint8_t>(static_cast<uint16_t>(v) >> 8);
}

void xbox360_tests() {
    uint8_t in[20] = {0x00, 0x14};
    uint8_t out[kPadReportBytes];
    joystick_reset();
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(static_cast<int>(out[0]), 8);
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), 0);

    in[2] = 0x01; // крестовина вверх
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), kJoyUp);
    in[2] = 0x03; // вверх и вниз разом гасят друг друга
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), 0);
    in[2] = 0x0A; // вниз-вправо
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(static_cast<int>(out[0]), 3);
    in[2] = 0x00;

    in[3] = 0x10; // A
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), kJoyFire);
    CHECK_EQ(static_cast<int>(out[1]), 0x01);
    in[3] = 0x04; // кнопка Xbox - одиннадцатая
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(static_cast<int>(out[2]), 0x04);
    in[3] = 0x00;

    // Стик: X влево до упора, Y вверх положителен - в HID это минус.
    put16(in + 6, -32768);
    put16(in + 8, 32767);
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), static_cast<uint8_t>(kJoyLeft | kJoyUp));
    put16(in + 6, 0);
    put16(in + 8, -32768);
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), kJoyDown);
    // Мёртвая зона: четверть хода от середины.
    put16(in + 8, 6000);
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), 0);

    in[4] = 0xFF; // левый курок - ось Z
    CHECK(xbox_to_pad(XboxProto::X360, in, sizeof(in), out));
    CHECK_EQ(static_cast<int>(out[11]), 255);

    // Пакет светодиода (01 03 ..) и обрезанный - не про кнопки.
    const uint8_t led[3] = {0x01, 0x03, 0x0E};
    CHECK(!xbox_to_pad(XboxProto::X360, led, sizeof(led), out));
    CHECK(!xbox_to_pad(XboxProto::X360, in, 13, out));
    pad_gamepad_release_all();
}

void xbox_one_tests() {
    uint8_t in[18] = {0x20, 0x00, 0x05, 0x0E};
    uint8_t out[kPadReportBytes];
    joystick_reset();
    CHECK(xbox_to_pad(XboxProto::One, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), 0);
    in[5] = 0x08; // крестовина вправо
    CHECK(xbox_to_pad(XboxProto::One, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), kJoyRight);
    in[5] = 0x00;
    in[4] = 0x10; // A
    CHECK(xbox_to_pad(XboxProto::One, in, sizeof(in), out));
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), kJoyFire);
    in[4] = 0x00;
    put16(in + 8, 1023); // правый курок, 10 разрядов
    put16(in + 12, 32767);
    CHECK(xbox_to_pad(XboxProto::One, in, sizeof(in), out));
    CHECK_EQ(static_cast<int>(out[12]), 255);
    CHECK_EQ(kempston(kPadMap, out, sizeof(out)), kJoyUp);
    // Пульс GIP (0x03) и кнопка Xbox (0x07) - не этот пакет.
    const uint8_t beat[4] = {0x03, 0x20, 0x01, 0x04};
    CHECK(!xbox_to_pad(XboxProto::One, beat, sizeof(beat), out));
    CHECK(!xbox_to_pad(XboxProto::One, in, 17, out));
    pad_gamepad_release_all();
}

} // namespace

void run_pad_layout_tests() {
    std::printf("hid: gamepads past the descriptor - VID:PID layouts, Xbox packets\n");
    table_tests();
    dragonrise_tests();
    twin_stick_tests();
    profile_tests();
    entry_tests();
    switch_pro_tests();
    ds3_tests();
    ds4_tests();
    dualsense_tests();
    xbox360_tests();
    xbox_one_tests();
}
