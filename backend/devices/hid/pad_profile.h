// SPDX-License-Identifier: MIT
#pragma once

// Сопоставление геймпада: органы управления геймпада -> разряды Kempston и
// клавиши Спектрума.
//
// Отчёт сначала сводится к набору органов, нажатых сейчас (pad_controls),
// затем профиль переводит набор в разряды и клавиши (pad_apply). Набор же
// нужен редактору: привязка идёт нажатием.
//
// Работают два геймпада разом, у каждого своё гнездо: разряды и клавиши
// гнёзд складываются, отпускание на одном не гасит другой.

#include <cstdint>

#include "devices/hid/keyboard.h"
#include "devices/hid/report_map.h"

namespace devices::hid {

// Органы. Номера записаны во флеше, не переставлять.
inline constexpr uint8_t kPadButtonFirst = 0;  // кнопки 1..16 в порядке ReportMap
inline constexpr uint8_t kPadHatFirst    = 16; // шляпка: вверх, вправо, вниз, влево
inline constexpr uint8_t kPadAxisFirst   = 20; // 20 + 2 * ось + (0 - к минимуму, 1 - к максимуму)
inline constexpr uint8_t kPadAxes        = 8;  // X .. Dial, колесо не привязывается
inline constexpr uint8_t kPadControls    = kPadAxisFirst + 2 * kPadAxes;
static_assert(kPadHatFirst == kPadButtonFirst + kMaxButtons, "the hat follows the buttons");
inline constexpr uint8_t kHatUp    = kPadHatFirst + 0;
inline constexpr uint8_t kHatRight = kPadHatFirst + 1;
inline constexpr uint8_t kHatDown  = kPadHatFirst + 2;
inline constexpr uint8_t kHatLeft  = kPadHatFirst + 3;

constexpr uint8_t pad_axis_control(Axis a, bool high) {
    return static_cast<uint8_t>(kPadAxisFirst + 2u * static_cast<uint8_t>(a) + (high ? 1u : 0u));
}

// Нажатые органы, разряд на орган.
using PadControls = uint64_t;
static_assert(kPadControls <= 64, "a control set fits one word");

// Цель органа, байт: 0 - ничего, 0x01..0x08 - разряд Kempston 0..7,
// 0x10 + строка * 5 + клавиша - клавиша Спектрума, 0x40 + PadMouse - мышь
// Kempston.
inline constexpr uint8_t kTargetNone       = 0;
inline constexpr uint8_t kTargetJoyFirst   = 0x01;
inline constexpr uint8_t kJoyTargets       = 8; // разрядов Kempston
inline constexpr uint8_t kTargetJoyLast    = kTargetJoyFirst + kJoyTargets - 1;
inline constexpr uint8_t kTargetKeyFirst   = 0x10;
inline constexpr uint8_t kTargetKeyLast    = kTargetKeyFirst + kKeyboardRows * kKeyboardKeysPerRow - 1;
inline constexpr uint8_t kTargetMouseFirst = 0x40;

// Цели мыши; номера лежат во флеше.
enum class PadMouse : uint8_t { Up, Down, Left, Right, ButtonL, ButtonR, ButtonM, WheelUp, WheelDown, Count };
inline constexpr uint8_t kPadMouseTargets = static_cast<uint8_t>(PadMouse::Count);
inline constexpr uint8_t kTargetMouseLast = kTargetMouseFirst + kPadMouseTargets - 1;

constexpr uint8_t target_joy(uint8_t bit) {
    return static_cast<uint8_t>(kTargetJoyFirst + bit);
}
constexpr uint8_t target_key(uint8_t row, uint8_t key) {
    return static_cast<uint8_t>(kTargetKeyFirst + row * kKeyboardKeysPerRow + key);
}
constexpr uint8_t target_mouse(PadMouse m) {
    return static_cast<uint8_t>(kTargetMouseFirst + static_cast<uint8_t>(m));
}

inline constexpr uint8_t kPadTargets = 2;

// Профиль лежит во флеше как есть: поля не переставлять.
struct PadProfile {
    // Скорость мыши: 2..9 - ступени 1..8, прочее (в том числе 0 и 1 старых
    // записей) - ступень по умолчанию.
    uint8_t mouse_speed;
    uint8_t target[kPadControls][kPadTargets];
};
static_assert(sizeof(PadProfile) == 1 + kPadControls * kPadTargets, "the profile is stored byte for byte");

// Без своего профиля: оси X и Y и шляпка - направления, кнопки 1..4 -
// FIRE..FIRE4, прочее пусто.
extern const PadProfile kDefaultPadProfile;

// Что нажато в отчёте. false - отчёт не того номера: ни одно поле не
// прочиталось. depth - отклонение половин осей за мёртвой зоной, 0..255,
// по номеру органа от kPadAxisFirst; nullptr - не нужно.
bool pad_controls(const ReportMap& map, const uint8_t* report, uint16_t len, PadControls& out, uint8_t* depth = nullptr);

// Какие органы у карты есть вообще: их показывает редактор.
PadControls pad_present(const ReportMap& map);

// Профиль по нажатым органам. rows - нажатые клавиши, разряд на клавишу
// строки, единица - нажата.
// Мышь - скоростями: точек и щелчков колеса в секунду, Y и колесо вверх
// со знаком плюс; кнопки - разрядами kMouseButton*, единица - нажата.
struct PadOutput {
    uint8_t joy                 = 0;
    uint8_t rows[kKeyboardRows] = {};
    int16_t mouse_x             = 0;
    int16_t mouse_y             = 0;
    int16_t wheel               = 0;
    uint8_t mouse_buttons       = 0;
};
// depth - как у pad_controls; у кнопки и без depth отклонение полное.
// shift - цели слоя модификатора: у органов из shifted они вместо целей
// профиля; слой органа пуст (обе цели) - цели профиля.
PadOutput pad_apply(const PadProfile& p, PadControls controls, const uint8_t* depth = nullptr, const uint8_t (*shift)[kPadTargets] = nullptr,
                    PadControls shifted = 0);

// Скорость мыши ступени профиля, точек в секунду при полном отклонении.
uint16_t pad_mouse_speed(const PadProfile& p);
inline constexpr uint8_t kPadMouseSpeeds       = 8;
inline constexpr uint8_t kPadMouseSpeedDefault = 5;

// Повторы X и Y по первому отчёту своего номера: в покое настоящая ось
// стоит в мёртвой зоне, ложная у края (DragonRise держит 0x01). У края
// отбрасываются; если у края все, остаётся первое вхождение. true - карта
// выбрана этим отчётом.
bool pad_gamepad_settle(ReportMap& map, const uint8_t* report, uint16_t len);

// --- Гнёзда ---

inline constexpr uint8_t kPadSlots    = 2;
inline constexpr uint8_t kPadNoSlot   = 0xff;
inline constexpr uint8_t kPadProfiles = 3;
struct PadSystem;
struct PadModifier;
enum class PadKind : uint8_t;

// Свободное гнездо для геймпада на устройстве dev или kPadNoSlot: третий
// геймпад не работает.
uint8_t pad_slot_take(uint8_t dev);
// Устройство геймпада в гнезде, 0 - гнездо свободно.
uint8_t pad_slot_dev(uint8_t slot);
// Отпустить гнездо: его разряды и клавиши гаснут, профиль - по умолчанию.
void pad_slot_give(uint8_t slot);

// Профили геймпада в гнезде; nullptr - геймпад не записан, у него профиль по
// умолчанию. Указатель живёт, пока не перезаписана страница настроек.
// system - его системная кнопка, modifier - модификатор, nullptr - нет.
void pad_slot_bind(uint8_t slot, const PadProfile (*profiles)[kPadProfiles], const PadSystem* system = nullptr, const PadModifier* modifier = nullptr);
// Выбрать профиль 0..2. До выключения, при подключении - нулевой.
void pad_slot_select(uint8_t slot, uint8_t profile);
uint8_t pad_slot_selected(uint8_t slot);
const PadProfile& pad_slot_profile(uint8_t slot);

// --- Записанные геймпады ---
//
// Пять геймпадов, у каждого три профиля; лежат во флеше записью настроек
// и читаются прямо оттуда. Только байты:
// запись лежит во флеше без выравнивания.
inline constexpr uint8_t kPadEntries = 5;
struct PadEntry {
    uint8_t vid[2]; // младшим вперёд; VID и PID ноль - место пусто
    uint8_t pid[2];
    uint8_t serial_crc[4]; // CRC32 серийного номера, ноль - номера нет
    PadProfile profile[kPadProfiles];
};
static_assert(sizeof(PadEntry) == 8 + kPadProfiles * sizeof(PadProfile), "the entry is stored byte for byte");

// Системная кнопка геймпада, одна на три профиля: сама ничего не нажимает,
// а с органом даёт действие. Номера действий лежат во флеше.
enum class PadAction : uint8_t { Profile1, Profile2, Profile3, Nmi, Reset, FullReset, Configurator, Count };
inline constexpr uint8_t kPadActions = static_cast<uint8_t>(PadAction::Count);
static_assert(static_cast<uint8_t>(PadAction::Profile3) == kPadProfiles - 1u, "the first actions are the profiles");
struct PadSystem {
    uint8_t button;             // орган + 1, 0 - нет
    uint8_t combo[kPadActions]; // орган + 1 при зажатой системной, 0 - нет
};

// Модификатор геймпада, один на три профиля: сам ничего не нажимает, а орган,
// нажатый при нём, до отпускания берёт цели из слоя профиля.
struct PadModifier {
    uint8_t button; // орган + 1, 0 - нет
    uint8_t target[kPadProfiles][kPadControls][kPadTargets];
};

// Запись геймпадов целиком; system и modifier - в порядке entry. Старая
// запись короче: только entry или entry и system.
struct PadStore {
    PadEntry entry[kPadEntries];
    PadSystem system[kPadEntries];
    PadModifier modifier[kPadEntries];
};
static_assert(sizeof(PadStore) == kPadEntries * (sizeof(PadEntry) + sizeof(PadSystem) + sizeof(PadModifier)), "the store is stored byte for byte");

// Шаг системной кнопки и модификатора по нажатым органам. Возвращает
// органы для профиля: без системной, без модификатора и без нажатых при
// системной, пока их не отпустят. action - сочетание, нажатое этим
// отчётом, или kPadActions. modifier - орган + 1, 0 - нет.
struct PadSystemState {
    // Отпущенные прошлым отчётом. Ноль с подключения: зажатое тогда фронтом
    // не считается, и гнёзда остаются в .bss.
    PadControls released = 0;
    PadControls muted    = 0;
    PadControls shifted  = 0; // нажатые при модификаторе: их цели из слоя
};
PadControls pad_system_step(const PadSystem* sys, uint8_t modifier, PadControls now, PadSystemState& st, uint8_t& action);

// Действие сочетания геймпада в гнезде.
void pad_action(uint8_t slot, PadAction a);

// Запись геймпада: сначала VID, PID и серийный номер разом, иначе первая с
// теми же VID и PID - так узнаётся и геймпад без номера, и геймпад, чей номер
// ещё не прочитан. nullptr - не записан.
const PadEntry* pad_entry_find(const PadEntry* entries, uint16_t vid, uint16_t pid, uint32_t serial_crc);

// Записанные геймпады: PadStore во флеше и её длина (старая запись
// короче). Ставит
// применение настроек; страница настроек меняется только с перезагрузкой,
// поэтому указатель живёт до неё. nullptr - записей нет.
void pad_store_set(const uint8_t* store, uint32_t bytes);

// Профили геймпада по VID, PID и CRC32 серийного номера (0 - номер не
// прочитан) - в гнездо. false - геймпад не записан: пресет вида kind,
// без пресета - профиль по умолчанию.
bool pad_slot_bind_stored(uint8_t slot, uint16_t vid, uint16_t pid, uint32_t serial_crc, PadKind kind);

// Отчёт геймпада в гнезде - на порт джойстика и в слой клавиш.
void pad_gamepad(uint8_t slot, const ReportMap& map, const uint8_t* report, uint16_t len);

// Отпустить всё у всех гнёзд.
void pad_gamepad_release_all();

// Пока открыт редактор геймпадов: геймпады машине ничего не нажимают и
// сочетаний не дают; редактор видит нажатия своим путём.
void pad_gamepad_mute(bool on);

// Мышь от геймпадов по времени, а не по отчётам: геймпад Xbox при неподвижном
// стике отчётов не шлёт. Звать часто, раз в несколько миллисекунд.
void pad_gamepad_tick(uint32_t now_us);

} // namespace devices::hid
