// SPDX-License-Identifier: MIT
#include "devices/hid/usb_map.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstring>

#include "platform/compiler.h"
#include "platform/log.h"
#include "platform/mono_time.h"

#include "devices/hal/host_signals.h"
#include "devices/hal/z80_ports.h"
#include "devices/hid/joystick.h"
#include "devices/hid/keyboard.h"
#include "devices/hid/mouse.h"
#include "devices/hid/pad_profile.h"

namespace devices::hid {
namespace {

constexpr uint8_t kNoKey = 0xff;

// Коды клавиш USB HID (страница 7), нужные по имени.
constexpr uint8_t kHidEnter  = 0x28;
constexpr uint8_t kHidSpace  = 0x2c;
constexpr uint8_t kHidF1     = 0x3a; // F1..F12 подряд
constexpr uint8_t kHidF2     = 0x3b;
constexpr uint8_t kHidF3     = 0x3c;
constexpr uint8_t kHidF4     = 0x3d;
constexpr uint8_t kHidF10    = 0x43;
constexpr uint8_t kHidF11    = 0x44;
constexpr uint8_t kHidF12    = 0x45;
constexpr uint8_t kHidDelete = 0x4c;
constexpr uint8_t kHidRight  = 0x4f;
constexpr uint8_t kHidLeft   = 0x50;
constexpr uint8_t kHidDown   = 0x51;
constexpr uint8_t kHidUp     = 0x52;

// Клавиша матрицы одним байтом: строка в старших разрядах, разряд в
// младших.
constexpr uint8_t zx(uint8_t row, uint8_t bit) {
    return static_cast<uint8_t>((row << 3) | bit);
}
constexpr uint8_t zx_row(uint8_t key) {
    return static_cast<uint8_t>(key >> 3);
}
constexpr uint8_t zx_bit(uint8_t key) {
    return static_cast<uint8_t>(key & 0x07u);
}

constexpr uint8_t kCapsShift = zx(0, 0);
constexpr uint8_t kSymShift  = zx(7, 1);

// Две клавиши на код: у ZX половина знаков набирается с CAPS или SYMBOL
// SHIFT, и нажимать их надо вместе.
struct Combo {
    uint8_t first;
    uint8_t second;
};

// Таблица вдвое длиннее числа кодов: вторая половина - то же с нажатым
// левым Shift, то есть отображается набранный знак, а не клавиша.
constexpr uint16_t kShifted = 0x100;

constexpr std::array<Combo, 512> build_keymap() {
    std::array<Combo, 512> m{};
    for (Combo& c : m) {
        c = Combo{kNoKey, kNoKey};
    }

    // Буквы: коды 0x04..0x1D идут по латинскому алфавиту.
    m[0x04] = {zx(1, 0), kNoKey}; // A
    m[0x05] = {zx(7, 4), kNoKey}; // B
    m[0x06] = {zx(0, 3), kNoKey}; // C
    m[0x07] = {zx(1, 2), kNoKey}; // D
    m[0x08] = {zx(2, 2), kNoKey}; // E
    m[0x09] = {zx(1, 3), kNoKey}; // F
    m[0x0a] = {zx(1, 4), kNoKey}; // G
    m[0x0b] = {zx(6, 4), kNoKey}; // H
    m[0x0c] = {zx(5, 2), kNoKey}; // I
    m[0x0d] = {zx(6, 3), kNoKey}; // J
    m[0x0e] = {zx(6, 2), kNoKey}; // K
    m[0x0f] = {zx(6, 1), kNoKey}; // L
    m[0x10] = {zx(7, 2), kNoKey}; // M
    m[0x11] = {zx(7, 3), kNoKey}; // N
    m[0x12] = {zx(5, 1), kNoKey}; // O
    m[0x13] = {zx(5, 0), kNoKey}; // P
    m[0x14] = {zx(2, 0), kNoKey}; // Q
    m[0x15] = {zx(2, 3), kNoKey}; // R
    m[0x16] = {zx(1, 1), kNoKey}; // S
    m[0x17] = {zx(2, 4), kNoKey}; // T
    m[0x18] = {zx(5, 3), kNoKey}; // U
    m[0x19] = {zx(0, 4), kNoKey}; // V
    m[0x1a] = {zx(2, 1), kNoKey}; // W
    m[0x1b] = {zx(0, 2), kNoKey}; // X
    m[0x1c] = {zx(5, 4), kNoKey}; // Y
    m[0x1d] = {zx(0, 1), kNoKey}; // Z

    // Цифры: 1..5 в своей строке слева направо, 6..0 в соседней справа
    // налево - как на самой машине.
    m[0x1e] = {zx(3, 0), kNoKey}; // 1
    m[0x1f] = {zx(3, 1), kNoKey}; // 2
    m[0x20] = {zx(3, 2), kNoKey}; // 3
    m[0x21] = {zx(3, 3), kNoKey}; // 4
    m[0x22] = {zx(3, 4), kNoKey}; // 5
    m[0x23] = {zx(4, 4), kNoKey}; // 6
    m[0x24] = {zx(4, 3), kNoKey}; // 7
    m[0x25] = {zx(4, 2), kNoKey}; // 8
    m[0x26] = {zx(4, 1), kNoKey}; // 9
    m[0x27] = {zx(4, 0), kNoKey}; // 0

    m[kHidEnter] = {zx(6, 0), kNoKey};      // Enter
    m[0x29]      = {kCapsShift, zx(7, 0)};  // Escape - BREAK
    m[0x2a]      = {kCapsShift, zx(4, 0)};  // Backspace - DELETE
    m[0x2b]      = {kCapsShift, kSymShift}; // Tab - расширенный режим
    m[kHidSpace] = {zx(7, 0), kNoKey};      // пробел

    // Знаки набираются с SYMBOL SHIFT.
    m[0x2d] = {kSymShift, zx(6, 3)}; // минус
    m[0x2e] = {kSymShift, zx(6, 1)}; // равно
    m[0x33] = {kSymShift, zx(5, 1)}; // точка с запятой
    m[0x34] = {kSymShift, zx(4, 3)}; // апостроф
    m[0x36] = {kSymShift, zx(7, 3)}; // запятая
    m[0x37] = {kSymShift, zx(7, 2)}; // точка
    m[0x38] = {kSymShift, zx(0, 4)}; // косая черта

    // Стрелки - с CAPS SHIFT, как на резиновой клавиатуре.
    m[kHidRight] = {kCapsShift, zx(4, 2)}; // вправо - 8
    m[kHidLeft]  = {kCapsShift, zx(3, 4)}; // влево - 5
    m[kHidDown]  = {kCapsShift, zx(4, 4)}; // вниз - 6
    m[kHidUp]    = {kCapsShift, zx(4, 3)}; // вверх - 7

    // Скобки и обратная косая.
    m[0x2f] = {kSymShift, zx(5, 4)}; // [ - SS+Y
    m[0x30] = {kSymShift, zx(5, 3)}; // ] - SS+U
    m[0x31] = {kSymShift, zx(1, 2)}; // \ - SS+D

    // Цифровая клавиатура: цифры сами собой, знаки как на основной.
    m[0x59] = {zx(3, 0), kNoKey};    // 1
    m[0x5a] = {zx(3, 1), kNoKey};    // 2
    m[0x5b] = {zx(3, 2), kNoKey};    // 3
    m[0x5c] = {zx(3, 3), kNoKey};    // 4
    m[0x5d] = {zx(3, 4), kNoKey};    // 5
    m[0x5e] = {zx(4, 4), kNoKey};    // 6
    m[0x5f] = {zx(4, 3), kNoKey};    // 7
    m[0x60] = {zx(4, 2), kNoKey};    // 8
    m[0x61] = {zx(4, 1), kNoKey};    // 9
    m[0x62] = {zx(4, 0), kNoKey};    // 0
    m[0x58] = {zx(6, 0), kNoKey};    // Enter
    m[0x63] = {kSymShift, zx(7, 2)}; // . - SS+M
    m[0x54] = {kSymShift, zx(0, 4)}; // / - SS+V
    m[0x55] = {kSymShift, zx(7, 4)}; // * - SS+B
    m[0x56] = {kSymShift, zx(6, 3)}; // - - SS+J
    m[0x57] = {kSymShift, zx(6, 2)}; // + - SS+K

    // Клавиши правки: как на Spectrum+.
    m[0x39] = {kCapsShift, zx(3, 1)}; // Caps Lock - CS+2
    m[0x4b] = {kCapsShift, zx(3, 2)}; // PgUp - CS+3, TRUE VIDEO
    m[0x4e] = {kCapsShift, zx(3, 3)}; // PgDn - CS+4, INV VIDEO
    m[0x4c] = {kCapsShift, zx(4, 1)}; // Delete - CS+9, GRAPH
    m[0x35] = {kCapsShift, zx(3, 0)}; // ` - CS+1, EDIT

    // Знаки сравнения: на ПК их нечем набрать одной клавишей, поэтому они
    // сидят на трёх клавишах правки, которые машине иначе не нужны.
    m[0x4a] = {kSymShift, zx(2, 0)}; // Home - SS+Q, <=
    m[0x49] = {kSymShift, zx(2, 1)}; // Insert - SS+W, <>
    m[0x4d] = {kSymShift, zx(2, 2)}; // End - SS+E, >=

    // --- Верхний регистр: то же с левым Shift ---
    //
    // Знаки по раскладке US: что напечатано на верхней грани клавиши.
    m[kShifted | 0x1e] = {kSymShift, zx(3, 0)}; // ! - SS+1
    m[kShifted | 0x1f] = {kSymShift, zx(3, 1)}; // @ - SS+2
    m[kShifted | 0x20] = {kSymShift, zx(3, 2)}; // # - SS+3
    m[kShifted | 0x21] = {kSymShift, zx(3, 3)}; // $ - SS+4
    m[kShifted | 0x22] = {kSymShift, zx(3, 4)}; // % - SS+5
    m[kShifted | 0x23] = {kSymShift, zx(6, 4)}; // ^ - SS+H
    m[kShifted | 0x24] = {kSymShift, zx(4, 4)}; // & - SS+6
    m[kShifted | 0x25] = {kSymShift, zx(7, 4)}; // * - SS+B
    m[kShifted | 0x26] = {kSymShift, zx(4, 2)}; // ( - SS+8
    m[kShifted | 0x27] = {kSymShift, zx(4, 1)}; // ) - SS+9
    m[kShifted | 0x2d] = {kSymShift, zx(4, 0)}; // _ - SS+0
    m[kShifted | 0x2e] = {kSymShift, zx(6, 2)}; // + - SS+K
    m[kShifted | 0x2f] = {kSymShift, zx(1, 3)}; // { - SS+F
    m[kShifted | 0x30] = {kSymShift, zx(1, 4)}; // } - SS+G
    m[kShifted | 0x31] = {kSymShift, zx(1, 1)}; // | - SS+S
    m[kShifted | 0x33] = {kSymShift, zx(0, 1)}; // : - SS+Z
    m[kShifted | 0x34] = {kSymShift, zx(5, 0)}; // " - SS+P
    m[kShifted | 0x35] = {kSymShift, zx(1, 0)}; // ~ - SS+A
    m[kShifted | 0x36] = {kSymShift, zx(2, 3)}; // < - SS+R
    m[kShifted | 0x37] = {kSymShift, zx(2, 4)}; // > - SS+T
    m[kShifted | 0x38] = {kSymShift, zx(0, 3)}; // ? - SS+C
    return m;
}

// Во флеше - две половины по фактической длине: из 512 записей заполнено
// около 160.
constexpr std::array<Combo, 512> kKeymapFull = build_keymap();

constexpr bool combo_empty(const Combo& c) {
    return c.first == kNoKey && c.second == kNoKey;
}

// Длина половины от base: до последней заполненной записи.
constexpr size_t keymap_len(uint16_t base) {
    for (size_t i = 256; i > 0; --i) {
        if (!combo_empty(kKeymapFull[base + i - 1])) return i;
    }
    return 0;
}

template <size_t N>
constexpr std::array<Combo, N> keymap_half(uint16_t base) {
    std::array<Combo, N> m{};
    for (size_t i = 0; i < N; ++i) {
        m[i] = kKeymapFull[base + i];
    }
    return m;
}

constexpr auto kKeymap        = keymap_half<keymap_len(0)>(0);
constexpr auto kKeymapShifted = keymap_half<keymap_len(kShifted)>(kShifted);
constexpr Combo kNoCombo{kNoKey, kNoKey};

// Назначения HID модификаторов: слева Ctrl, Shift, Alt, Gui, затем те же
// справа. Разряд i байта модификаторов загрузочного отчёта - назначение
// kUsageLeftCtrl + i.
constexpr uint8_t kUsageLeftCtrl     = 0xe0;
constexpr uint8_t kUsageLeftShift    = 0xe1;
constexpr uint8_t kUsageLeftAlt      = 0xe2;
constexpr uint8_t kUsageLeftGui      = 0xe3;
constexpr uint8_t kUsageRightCtrl    = 0xe4;
constexpr uint8_t kUsageRightShift   = 0xe5;
constexpr uint8_t kUsageRightAlt     = 0xe6;
constexpr uint8_t kUsageRightGui     = 0xe7;
constexpr uint8_t kBootModifierCount = 8;
static_assert(kUsageLeftCtrl + kBootModifierCount - 1u == kUsageRightGui, "boot modifier bits map onto 0xE0..0xE7");

// Карта загрузочной клавиатуры: байт модификаторов (разряд i - назначение
// kUsageLeftCtrl + i), байт запаса, шесть кодов по байту. Раскладка задана
// спецификацией и одинакова у всех.
constexpr uint16_t kBootKeyboardBytes = 8;
constexpr KeyboardMap boot_keyboard_map() {
    KeyboardMap k{};
    for (uint8_t i = 0; i < kBootModifierCount; ++i) {
        k.modifier[i].bit_offset = i;
        k.modifier_usage[i]      = static_cast<uint8_t>(kUsageLeftCtrl + i);
    }
    k.modifier_count  = kBootModifierCount;
    k.slot_bit_offset = 16;
    k.slot_bit_size   = 8;
    k.slot_count      = 6;
    return k;
}
constexpr KeyboardMap kBootKeyboardMap = boot_keyboard_map();

// Роли, тонкость мыши и клавиши джойстика задаёт config_apply до подъёма
// хоста USB: умолчания нулевые, чтобы лежать в .bss.
ModifierRoles s_roles{ModRole::None, ModRole::None, ModRole::None, ModRole::None, ModRole::None};
// Нажатий по кодам без записи в раскладке.
uint32_t s_unmapped = 0;
MouseTuning s_mouse{0, false, false};

// Предел скорости мыши: программа читает счётчик раз в кадр, и разность
// больше 127 для неё - ход назад. Запас оси - kPaceCap плюс kPaceRate за
// 20 мс: 52 за кадр, 126 за три; излишек отбрасывается. Запас в долях
// 1/kPaceWindowUs отсчёта: при опросе 8 кГц прибавка за отчёт меньше
// отсчёта.
constexpr uint32_t kPaceWindowUs = 20000;
constexpr uint32_t kPaceRate     = 36;
constexpr uint32_t kPaceCap      = 16;
constexpr uint32_t kPaceFull     = kPaceCap * kPaceWindowUs;

// Колесо идёт в порт через очередь: по щелчку раз в kWheelPaceMs, встречные
// гасят друг друга, больше kWheelQueue не копится. Программа делает шаг за
// опрос, а 8 щелчков между опросами для неё - ход назад (счётчик 4 разряда):
// Z-Player 5.1, #B5B3.
constexpr uint16_t kWheelPaceMs = 45;
constexpr int32_t kWheelQueue   = 4;
// Изношенный датчик посреди вращения шлёт до 40% щелчков в обратную сторону
// через 8-60 мс. Разворот быстрее kWheelTurnMs прибавляет kWheelNoiseStep,
// прочий щелчок убавляет единицу; с kWheelNoisy для разворота нужно
// kWheelNoisyTurn щелчков, после паузы kWheelPauseMs - один.
constexpr uint16_t kWheelTurnMs   = 60;
constexpr uint16_t kWheelPauseMs  = 600;
constexpr uint8_t kWheelNoiseStep = 8;
constexpr uint8_t kWheelNoisy     = 16;
constexpr uint8_t kWheelNoiseMax  = 64;
constexpr int32_t kWheelNoisyTurn = 3;

// Состояние мыши между отчётами; usb_map_set_mouse его сбрасывает.
struct MouseState {
    // Остаток деления по каждой оси. Без него медленное движение
    // пропадает целиком: датчик шлёт приращения по единице, а при скорости
    // ниже четырёх четвертей каждое из них округляется в ноль.
    int32_t rem_x = 0;
    int32_t rem_y = 0;
    // Жест обмена кнопок: с какого отчёта зажаты обе, сработал ли уже.
    uint32_t both_since_us = 0;
    bool both_held         = false;
    bool autoswap_done     = false;
    // Прошлое положение абсолютных осей в отсчётах Kempston; до первого
    // отчёта его нет.
    int32_t abs_x = 0;
    int32_t abs_y = 0;
    bool abs_seen = false;
    // Запас скорости по осям и время прошлого пополнения. Нулевой запас
    // первый же отчёт доводит до kPaceFull: с pace_us = 0 прошло больше окна.
    uint32_t pace_us  = 0;
    uint32_t budget_x = 0;
    uint32_t budget_y = 0;
    // Колесо: время прошлого щелчка мыши и прошлого в порт, знак прошлого,
    // очередь, направление в порту (0 - любое), мера дребезга.
    uint16_t wheel_ms     = 0;
    uint16_t wheel_out_ms = 0;
    int8_t wheel_sign     = 0;
    int8_t wheel_queue    = 0;
    int8_t wheel_dir      = 0;
    uint8_t wheel_noise   = 0;
};
MouseState s_ms;

// Абсолютная ось: положение переводится в отсчёты Kempston (весь диапазон
// поля - 256), приращение - разность с выданным: дробь и излишек сверх
// запаса скорости не теряются, курсор догоняет руку. Первый отчёт только
// запоминается. Значение вне Logical Min..Max (Null State, перо оторвано)
// положением не считается: false.
bool absolute_delta(const Field& f, int32_t v, int32_t prev, int32_t& delta) {
    delta              = 0;
    const int64_t span = static_cast<int64_t>(f.logical_max) - f.logical_min + 1;
    if (span <= 0 || v < f.logical_min || v > f.logical_max) return false;
    const auto p = static_cast<int32_t>((static_cast<int64_t>(v) - f.logical_min) * 256 / span);
    delta        = p - prev;
    return true;
}

// Приращение в пределах запаса; запас уменьшается на взятое.
int32_t pace(int32_t delta, uint32_t& budget) {
    const auto can   = static_cast<int32_t>(budget / kPaceWindowUs);
    const int32_t v  = delta > can ? can : delta < -can ? -can : delta;
    budget          -= static_cast<uint32_t>(v < 0 ? -v : v) * kPaceWindowUs;
    return v;
}

// --- Обмен кнопок жестом ---
//
// Обе кнопки, зажатые полсекунды, меняют левую и правую местами. Полсекунды
// нужны, чтобы жест не ловился случайно: обе кнопки разом нажимают и в
// играх, но коротко.
//
// Неподвижная мышь отчётов не шлёт (SET_IDLE 0): срок проверяется и
// отчётом, и проходом цикла USB (usb_map_mouse_tick). Повторно жест не
// срабатывает, пока кнопки не отпустят, иначе обмен щёлкал бы без конца.
constexpr uint32_t kAutoSwapHoldUs = 500000;

void autoswap_check(uint32_t now_us) {
    if (!s_ms.both_held || s_ms.autoswap_done || !s_mouse.autoswap) return;
    if (now_us - s_ms.both_since_us < kAutoSwapHoldUs) return;
    s_ms.autoswap_done   = true;
    s_mouse.swap_buttons = !s_mouse.swap_buttons;
    debug_logf("hid: mouse buttons %s\n", s_mouse.swap_buttons ? "swapped" : "normal");
}

void note_both_buttons(bool both) {
    if (!both) {
        s_ms.both_held     = false;
        s_ms.autoswap_done = false;
        return;
    }
    const uint32_t now = platform::mono_us();
    if (!s_ms.both_held) {
        s_ms.both_held     = true;
        s_ms.both_since_us = now;
        return;
    }
    autoswap_check(now);
}

// Приращение в четвертях с накоплением остатка. Остаток того же
// знака, что и частное: тогда движение туда-сюда не накапливает сдвиг.
int32_t scale_with_remainder(int32_t delta, int32_t& rem) {
    const int32_t total = delta * static_cast<int32_t>(s_mouse.speed) + rem;
    const int32_t step  = total / 4;
    rem                 = total - step * 4;
    return step;
}

// --- Сигнальные клавиши ---
//
// Стоят выше раскладки: в матрице машины их нет ни в одной, поэтому
// назначить их клавишам нельзя, а других источников этих сигналов нет. Сигнал
// уходит на нажатие; пока клавиша держится, повтора нет.

// Нажатые сигнальные клавиши и модификаторы - разрядами Signals.
enum SigBit : uint8_t {
    kBitNmi,          // F11
    kBitReset,        // F12
    kBitDel,          // Delete - в тройке Ctrl+Alt+Delete
    kBitModeNormal,   // F1 - обычный режим
    kBitModeKempston, // F2 - стрелки как Kempston
    kBitSwapAB,       // F3 - дисководы A и B местами
    kBitMusicStop,    // F10 - остановка музыки
    kBitPadProfile,   // F4..F9 - профили геймпадов, по три на гнездо
    kBitCtrl = kBitPadProfile + 6,
    kBitAlt,
    kBitGui,
};
using Signals                      = uint16_t;
constexpr Signals kSigNmi          = 1u << kBitNmi;
constexpr Signals kSigReset        = 1u << kBitReset;
constexpr Signals kSigDel          = 1u << kBitDel;
constexpr Signals kSigModeNormal   = 1u << kBitModeNormal;
constexpr Signals kSigModeKempston = 1u << kBitModeKempston;
constexpr Signals kSigSwapAB       = 1u << kBitSwapAB;
constexpr Signals kSigMusicStop    = 1u << kBitMusicStop;
constexpr Signals kSigPadProfile   = 1u << kBitPadProfile; // и пять следом
constexpr Signals kSigCtrl         = 1u << kBitCtrl;
constexpr Signals kSigAlt          = 1u << kBitAlt;
constexpr Signals kSigGui          = 1u << kBitGui;
static_assert(kBitGui == 15, "Signals is 16 bits");

// Коды сигнальных клавиш; разряд i в Signals - код kSignalCodes[i].
constexpr std::array<uint8_t, kBitCtrl> signal_codes() {
    std::array<uint8_t, kBitCtrl> c{};
    c[kBitNmi]          = kHidF11;
    c[kBitReset]        = kHidF12;
    c[kBitDel]          = kHidDelete;
    c[kBitModeNormal]   = kHidF1;
    c[kBitModeKempston] = kHidF2;
    c[kBitSwapAB]       = kHidF3;
    c[kBitMusicStop]    = kHidF10;
    for (uint8_t i = 0; i < 6; ++i) {
        c[kBitPadProfile + i] = static_cast<uint8_t>(kHidF4 + i);
    }
    return c;
}
constexpr std::array<uint8_t, kBitCtrl> kSignalCodes = signal_codes();
static_assert(kPadSlots * kPadProfiles == 6, "Win+F4..F9 cover every slot and profile");

// Полный сброс - тройкой, как на ПК: одной клавишей такое не вешают.
constexpr Signals kHardCombo = kSigCtrl | kSigAlt | kSigDel;
// Win+F12 - вход в конфигуратор настроек. Одиночный F12 при этом машину
// не сбрасывает: так же тройка Ctrl+Alt+Delete не отдаёт ей одиночный
// Delete.
constexpr Signals kConfigCombo = kSigGui | kSigReset;

// --- Быстрый режим управления ---
//
// Клавиши из таблицы привязок - либо клавиши машины, либо Kempston. Режим
// живёт до выключения: поля в настройках нет.
KeyMode s_key_mode = KeyMode::Normal;

// Клавиши действий джойстика, по строке на разряд порта. Код ноль - клавиши
// нет.
uint8_t s_joy_keys[kJoyKeyActions][kJoyKeySlots] = {};

// Разряды Kempston для клавиши. Ноль - клавиша не из этих, идёт в матрицу
// обычным порядком.
uint8_t kempston_bits(uint8_t code) {
    if (code == 0) return 0;
    uint8_t bits = 0;
    for (uint32_t a = 0; a < kJoyKeyActions; ++a) {
        for (const uint8_t k : s_joy_keys[a]) {
            if (k == code) bits = static_cast<uint8_t>(bits | (1u << a));
        }
    }
    return bits;
}

Signals s_signals = 0;

// --- Захват клавиши для конфигуратора ---

// Ждём, пока отпустят всё (нажатое при входе не берётся), затем первую
// нажатую клавишу.
enum class Capture : uint8_t { Off, WaitRelease, Listen, Done };
Capture s_capture      = Capture::Off;
uint8_t s_capture_code = 0;

// Коды ниже 4 - не клавиши: пусто и переполнение.
constexpr uint8_t kUsageFirstKey = 0x04;

// Целый отчёт клавиатуры: key - первая клавиша в нём, 0 - клавиш нет.
// Оборванный переполнением отчёт сюда не попадает.
void capture_feed(uint8_t key) {
    if (s_capture == Capture::WaitRelease && key == 0) {
        s_capture = Capture::Listen;
    } else if (s_capture == Capture::Listen && key != 0) {
        s_capture_code = key;
        s_capture      = Capture::Done;
    }
}

// Сигнал взводится отпусканием: полный сброс перезапускает плату, и
// зажатая тройка иначе сбрасывала бы её по кругу.
bool s_signals_armed = false;

void note_signal(Signals& now, uint8_t code) {
    for (uint32_t i = 0; i < kSignalCodes.size(); ++i) {
        if (kSignalCodes[i] == code) now |= static_cast<Signals>(1u << i);
    }
}

void fire_signals(Signals now) {
    if (!s_signals_armed) {
        // Клавиши ещё не отпускали с подключения: сигнал не подаём, но
        // состояние помним - иначе отпускание не станет фронтом.
        s_signals_armed = (now & (kSigNmi | kSigReset)) == 0 && (now & kHardCombo) != kHardCombo;
        s_signals       = now;
        return;
    }
    // Фронт сочетания: все его клавиши нажаты сейчас и не были все нажаты
    // прошлым отчётом.
    const auto rose   = [now](Signals mask) { return (now & mask) == mask && (s_signals & mask) != mask; };
    const bool hard   = rose(kHardCombo);
    const bool config = rose(kConfigCombo);
    const bool reset  = rose(kSigReset) && (now & kSigGui) == 0;
    const bool nmi    = rose(kSigNmi);
    // Сброс и NMI возвращают обычный режим клавиш: машина после них ждёт
    // клавиатуру. Снимается и при RESET_SIGNAL=0: нажатие - намерение
    // сбросить.
    if (hard | config | reset | nmi) usb_map_set_key_mode(KeyMode::Normal);
    if (hard) hal::host_hard_reset_request();
    if (nmi) hal::host_nmi_request();
    if (config) hal::host_configurator_request();
    if (reset) hal::host_reset_request();
    // Смена режима - только с Win: одиночные F1 и F2 в матрице машины ничего
    // не значат, но занимать их молча всё равно нельзя.
    if (rose(kSigGui | kSigModeNormal)) usb_map_set_key_mode(KeyMode::Normal);
    if (rose(kSigGui | kSigModeKempston)) usb_map_set_key_mode(KeyMode::KempstonArrows);
    // Win+F4..F6 - профиль 1..3 первого геймпада, Win+F7..F9 - второго.
    for (uint8_t i = 0; i < kPadSlots * kPadProfiles; ++i) {
        if (!rose(static_cast<Signals>(kSigGui | (kSigPadProfile << i)))) continue;
        pad_slot_select(i / kPadProfiles, i % kPadProfiles);
        debug_logf("hid: gamepad %u profile %u\n", i / kPadProfiles + 1u, i % kPadProfiles + 1u);
    }
    // Win+F3 - образы дисководов A и B местами (Beta Disk платы).
    if (rose(kSigGui | kSigSwapAB)) hal::host_drive_swap_request();
    // F10 - остановить музыку платы, машину не сбрасывая. У Спектрума F10 нет.
    if (rose(kSigMusicStop)) hal::host_music_stop_request();
    s_signals = now;
}

} // namespace

// Сочетание с системной кнопкой геймпада: те же действия, что у клавиш.
void pad_action(uint8_t slot, PadAction a) {
    const auto n = static_cast<uint8_t>(a);
    debug_logf("hid: gamepad %u combo %u\n", slot + 1u, n);
    if (n < kPadProfiles) {
        pad_slot_select(slot, n);
        return;
    }
    usb_map_set_key_mode(KeyMode::Normal);
    if (a == PadAction::Nmi) hal::host_nmi_request();
    if (a == PadAction::Reset) hal::host_reset_request();
    if (a == PadAction::FullReset) hal::host_hard_reset_request();
    if (a == PadAction::Configurator) hal::host_configurator_request();
}

namespace {

void press(uint8_t (&rows)[kKeyboardRows], uint8_t key) {
    if (key == kNoKey) return;
    const uint8_t row = zx_row(key);
    const uint8_t bit = zx_bit(key);
    rows[row]         = static_cast<uint8_t>(rows[row] & ~(1u << bit));
}

bool pressed(const uint8_t (&rows)[kKeyboardRows], uint8_t key) {
    return (rows[zx_row(key)] & (1u << zx_bit(key))) == 0u;
}

void press_role(uint8_t (&rows)[kKeyboardRows], ModRole role) {
    if (role == ModRole::CapsShift) press(rows, kCapsShift);
    if (role == ModRole::SymbolShift) press(rows, kSymShift);
}

// Код клавиши в матрицу. При нажатом левом Shift сперва ищется запись
// верхнего знака, и только если её нет - обычная. Возвращает false на
// признаке переполнения массива: что нажато на самом деле, из такого
// отчёта не узнать.
bool press_code(uint8_t (&rows)[kKeyboardRows], uint8_t code, bool shifted) {
    if (code == 0u) return true;
    if (code == 1u) return false; // ErrorRollOver
    const Combo& c = shifted && code < kKeymapShifted.size() && kKeymapShifted[code].first != kNoKey ? kKeymapShifted[code]
                     : code < kKeymap.size()                                                         ? kKeymap[code]
                                                                                                     : kNoCombo;
    // Записи нет: клавиша не нажимается, нажатие считается.
    if (c.first == kNoKey && c.second == kNoKey) {
        ++s_unmapped;
        return true;
    }
    press(rows, c.first);
    press(rows, c.second);
    return true;
}

// Модификатор в матрицу по настроенной роли, строка - usage -
// kUsageLeftCtrl. Левый Shift сюда не попадает: он не клавиша, а выбор
// верхнего знака; клавиши Gui машине неизвестны.
constexpr ModRole ModifierRoles::*kRoleOf[kBootModifierCount] = {
    &ModifierRoles::left_ctrl, nullptr, &ModifierRoles::left_alt, nullptr, &ModifierRoles::right_ctrl, &ModifierRoles::right_shift,
    &ModifierRoles::right_alt, nullptr,
};
void press_modifier(uint8_t (&rows)[kKeyboardRows], uint8_t usage) {
    const uint32_t i = static_cast<uint8_t>(usage - kUsageLeftCtrl);
    if (i < kBootModifierCount && kRoleOf[i] != nullptr) press_role(rows, s_roles.*kRoleOf[i]);
}

// Нажатый модификатор: сигналы, выбор верхнего знака (левый Shift) или
// роль в матрице.
void apply_modifier(uint8_t (&rows)[kKeyboardRows], Signals& signals, bool& shifted, uint8_t usage) {
    if (usage == kUsageLeftCtrl || usage == kUsageRightCtrl) signals |= kSigCtrl;
    if (usage == kUsageLeftAlt || usage == kUsageRightAlt) signals |= kSigAlt;
    if (usage == kUsageLeftGui || usage == kUsageRightGui) signals |= kSigGui;
    if (usage == kUsageLeftShift) {
        shifted = true;
        return;
    }
    press_modifier(rows, usage);
}

// Левый Shift, которому не нашлось верхнего знака, становится CAPS SHIFT.
// С SYMBOL SHIFT он не складывается - это уже набранный знак.
void finish_shift(uint8_t (&rows)[kKeyboardRows], bool shifted) {
    if (shifted && !pressed(rows, kSymShift)) press(rows, kCapsShift);
}

// Код клавиши из отчёта: сигналы, Kempston на стрелках, матрица. false -
// признак переполнения, отчёт пропускается.
bool apply_key_code(uint8_t (&rows)[kKeyboardRows], Signals& signals, uint8_t& joy, uint8_t code, bool shifted) {
    note_signal(signals, code);
    // Тройка полного сброса в матрицу не идёт: Delete сам по себе
    // нужен, а в тройке он часть сигнала.
    if (code == kHidDelete && (signals & (kSigCtrl | kSigAlt)) == (kSigCtrl | kSigAlt)) return true;
    if (s_key_mode == KeyMode::KempstonArrows) {
        const uint8_t jb = kempston_bits(code);
        if (jb != 0) {
            joy = static_cast<uint8_t>(joy | jb);
            return true; // в матрицу такая клавиша не идёт вовсе
        }
    }
    return press_code(rows, code, shifted);
}

// Отчёт по карте клавиатуры: модификаторы разрядами, коды слотами
// массива. Разобранное - машине: джойстик, сигналы, матрица.
void keyboard_apply(const KeyboardMap& k, const uint8_t* report, uint16_t len) {
    uint8_t rows[kKeyboardRows];
    for (uint8_t& r : rows) {
        r = 0xff;
    }

    bool shifted    = false;
    Signals signals = 0;
    for (uint8_t i = 0; i < k.modifier_count; ++i) {
        if (report_button_read(k.modifier[i], report, len)) apply_modifier(rows, signals, shifted, k.modifier_usage[i]);
    }

    bool any      = false;
    uint8_t joy   = 0;
    uint8_t first = 0; // первая клавиша отчёта, для захвата
    for (uint8_t slot = 0; slot < k.slot_count; ++slot) {
        uint8_t code = 0;
        if (!report_key_read(k, slot, report, len, code)) continue;
        any = true;
        if (first == 0 && code >= kUsageFirstKey) first = code;
        if (!apply_key_code(rows, signals, joy, code, shifted)) return; // переполнение: отчёт пропускаем
    }
    // Ни один слот не прочитался - отчёт не этого устройства.
    if (!any) return;

    capture_feed(first);
    if (s_key_mode == KeyMode::KempstonArrows) joystick_set_keys(joy);
    fire_signals(signals);
    finish_shift(rows, shifted);
    keyboard_set_rows(rows);
}

} // namespace

void usb_map_keyboard(const ReportMap& map, const uint8_t* report, uint16_t len) {
    if (report == nullptr) return;
    // Загрузочная раскладка задана спецификацией и у всех одна. Карта
    // дескриптора нужна только тем, кто шлёт отчёты с номерами: там первый
    // байт номер, а не модификаторы. Так читаются и клавиатуры, которые не
    // перешли в загрузочный протокол, и те, у кого слотов больше шести.
    if (map.keyboard.present() && map.uses_report_ids) {
        keyboard_apply(map.keyboard, report, len);
    } else if (len >= kBootKeyboardBytes) {
        keyboard_apply(kBootKeyboardMap, report, len);
    }
}

void usb_map_capture_arm() {
    s_capture = Capture::WaitRelease;
}

void usb_map_capture_cancel() {
    s_capture = Capture::Off;
}

bool usb_map_capture_take(uint8_t& code) {
    if (s_capture != Capture::Done) return false;
    code      = s_capture_code;
    s_capture = Capture::Off;
    return true;
}

void usb_map_set_joy_keys(const uint8_t (&keys)[kJoyKeyActions][kJoyKeySlots]) {
    std::memcpy(s_joy_keys, keys, sizeof(s_joy_keys));
}

void usb_map_set_modifiers(const ModifierRoles& roles) {
    s_roles = roles;
}

void usb_map_set_mouse(const MouseTuning& t) {
    s_mouse = t;
    if (s_mouse.speed == 0) s_mouse.speed = 1;
    s_ms = MouseState{};
}

void usb_map_mouse_attached() {
    s_ms.abs_seen = false;
}

bool usb_map_mouse_swapped() {
    return s_mouse.swap_buttons;
}

ModifierRoles usb_map_modifiers() {
    return s_roles;
}

uint32_t usb_map_unmapped_presses() {
    return s_unmapped;
}

void usb_map_log_health() {
    // Kempston: режим клавиатуры, кто держит порт и что порт 0x1F отвечает
    // на шине на самом деле (ячейка таблицы портов, а не состояние
    // устройства). Только когда порт кто-то держит или режим включён.
    const bool arrows = s_key_mode == KeyMode::KempstonArrows;
    const bool keys   = joystick_keys_held();
    const bool pad    = joystick_pad_held();
    if (arrows || keys || pad) {
        const int32_t a = hal::z80_port_answer(kJoystickPort);
        debug_logf("usb: kempston mode %s, held keys %u pad %u, bits %02X, port 1F answers %s%02X\n", arrows ? "arrows" : "normal", keys ? 1u : 0u,
                   pad ? 1u : 0u, joystick_state(), a == hal::kPortAnswerMachine ? "NOTHING " : (a == hal::kPortAnswerPage ? "PAGE " : ""),
                   a < 0 ? 0u : static_cast<unsigned>(a));
    }
    // Нажатия без раскладки - только когда они есть.
    if (s_unmapped != 0) debug_logf("usb: keys without a keymap entry %" PRIu32 "\n", s_unmapped);
}

KeyMode usb_map_key_mode() {
    return s_key_mode;
}

// Не встраивается: зовётся из пяти мест.
SOUNDSINTH_NOINLINE void usb_map_set_key_mode(KeyMode mode) {
    if (mode == s_key_mode) return;
    s_key_mode = mode;
    // Порт Kempston режим берёт при любой настройке геймпада: его включает
    // пользователь, и нужен он там, где геймпада нет.
    if (mode == KeyMode::KempstonArrows) {
        joystick_keys_attach();
    } else {
        joystick_keys_detach();
    }
    debug_logf("hid: keyboard mode %s\n", mode == KeyMode::KempstonArrows ? "kempston arrows" : "normal");
}

void usb_map_keyboard_release_all() {
    // Устройство отключено: состояние сигнальных клавиш снимается, а
    // подать сигнал снова сможет только отпускание.
    s_signals       = 0;
    s_signals_armed = false;
    // Зажатое направление иначе осталось бы висеть на джойстике.
    joystick_set_keys(0);
    keyboard_reset();
}

namespace {

// Щелчок из очереди в порт, если пора.
void wheel_out(uint16_t now_ms) {
    const int32_t queue = s_ms.wheel_queue;
    if (queue == 0 || static_cast<uint16_t>(now_ms - s_ms.wheel_out_ms) < kWheelPaceMs) return;
    const int8_t sign = queue > 0 ? 1 : -1;
    if (s_ms.wheel_dir == -sign && s_ms.wheel_noise >= kWheelNoisy && queue * sign < kWheelNoisyTurn) return;
    s_ms.wheel_dir    = sign;
    s_ms.wheel_queue  = static_cast<int8_t>(queue - sign);
    s_ms.wheel_out_ms = now_ms;
    mouse_wheel(sign);
}

} // namespace

void usb_map_mouse_tick() {
    const uint32_t now_us = platform::mono_us();
    autoswap_check(now_us);
    wheel_out(static_cast<uint16_t>(now_us / 1000u));
}

namespace {

// Абсолютные оси (abs_x, abs_y): положение в dx, dy -> ход от прошлого
// положения. Первое положение - точка отсчёта, хода нет. Без скорости
// MOUSE_SPEED: весь диапазон поля и так ровно 256 отсчётов, иначе курсор
// не доходил бы до краёв или упирался раньше.
void absolute_to_delta(const ReportMap& map, bool abs_x, bool abs_y, int32_t& dx, int32_t& dy) {
    const bool seen    = s_ms.abs_seen;
    int32_t ax         = 0;
    int32_t ay         = 0;
    const bool valid_x = abs_x && absolute_delta(map.field(Axis::X), dx, s_ms.abs_x, ax);
    const bool valid_y = abs_y && absolute_delta(map.field(Axis::Y), dy, s_ms.abs_y, ay);
    if (!seen) {
        s_ms.abs_x += ax;
        s_ms.abs_y += ay;
        ax          = 0;
        ay          = 0;
    }
    if (abs_x) dx = ax;
    if (abs_y) dy = ay;
    s_ms.abs_seen = seen || valid_x || valid_y;
}

// Кнопки Kempston-мыши (ноль - нажата) по нажатым HID: левая, правая,
// средняя; левая и правая - с обменом из настройки.
uint8_t zx_buttons_of(bool down_0, bool down_1, bool down_2) {
    const uint8_t first  = s_mouse.swap_buttons ? kMouseButtonRight : kMouseButtonLeft;
    const uint8_t second = s_mouse.swap_buttons ? kMouseButtonLeft : kMouseButtonRight;
    uint8_t b            = kMouseButtonsIdle;
    if (down_0) b &= static_cast<uint8_t>(~first);
    if (down_1) b &= static_cast<uint8_t>(~second);
    if (down_2) b &= static_cast<uint8_t>(~kMouseButtonMiddle);
    return b;
}

uint32_t pace_add(uint32_t budget, uint32_t add) {
    return kPaceFull - budget < add ? kPaceFull : budget + add;
}

// Запас скорости по осям пополняется по прошедшему времени, не дольше окна.
void refill_budget() {
    const uint32_t now = platform::mono_us();
    uint32_t elapsed   = now - s_ms.pace_us;
    s_ms.pace_us       = now;
    elapsed            = elapsed < kPaceWindowUs ? elapsed : kPaceWindowUs;
    const uint32_t add = elapsed * kPaceRate;
    s_ms.budget_x      = pace_add(s_ms.budget_x, add);
    s_ms.budget_y      = pace_add(s_ms.budget_y, add);
}

void wheel_add(int32_t wheel, uint16_t now_ms) {
    const auto gap    = static_cast<uint16_t>(now_ms - s_ms.wheel_ms);
    const int8_t sign = wheel > 0 ? 1 : -1;
    if (s_ms.wheel_sign == -sign && gap < kWheelTurnMs) {
        s_ms.wheel_noise = std::min<uint8_t>(s_ms.wheel_noise + kWheelNoiseStep, kWheelNoiseMax);
    } else if (s_ms.wheel_noise != 0) {
        --s_ms.wheel_noise;
    }
    if (gap > kWheelPauseMs) {
        s_ms.wheel_queue = 0;
        s_ms.wheel_dir   = 0;
    }
    s_ms.wheel_ms    = now_ms;
    s_ms.wheel_sign  = sign;
    s_ms.wheel_queue = static_cast<int8_t>(std::clamp(s_ms.wheel_queue + std::clamp(wheel, -kWheelQueue, kWheelQueue), -kWheelQueue, kWheelQueue));
}

} // namespace

void usb_map_mouse(const ReportMap& map, const uint8_t* report, uint16_t len, uint8_t source) {
    // Пустой отчёт (ZLP) - не "всё отпущено": перетаскивание не рвётся.
    if (len == 0) return;
    // Отчёт не того номера: он не про мышь, состояние не трогаем. Жест тоже:
    // чужой отчёт не значит, что кнопки отпустили.
    if (!report_id_matches(pointer_report_id(map), report, len)) return;

    // Кнопки по карте: порядок HID - левая, правая, средняя.
    const bool down_0 = map.button_count > 0 && report_button_read(map.button[0], report, len);
    const bool down_1 = map.button_count > 1 && report_button_read(map.button[1], report, len);
    const bool down_2 = map.button_count > 2 && report_button_read(map.button[2], report, len);

    int32_t dx       = 0;
    int32_t dy       = 0;
    const bool got_x = report_field_read(map.field(Axis::X), report, len, dx);
    const bool got_y = report_field_read(map.field(Axis::Y), report, len, dy);
    const bool abs_x = got_x && map.is_absolute(Axis::X);
    const bool abs_y = got_y && map.is_absolute(Axis::Y);
    if (abs_x || abs_y) absolute_to_delta(map, abs_x, abs_y, dx, dy);

    // Жест смотрит нажатое на самом деле, до обмена: иначе он опознавался бы
    // по тому, что сам и меняет.
    note_both_buttons(down_0 && down_1);

    mouse_set_buttons(zx_buttons_of(down_0, down_1, down_2), source);
    // Y у Kempston растёт вверх, у USB вниз. Приращение - в пределах запаса
    // скорости, он же держит его в байте.
    if (!abs_x) dx = scale_with_remainder(dx, s_ms.rem_x);
    if (!abs_y) dy = scale_with_remainder(dy, s_ms.rem_y);
    refill_budget();
    const int32_t mx = pace(dx, s_ms.budget_x);
    const int32_t my = pace(-dy, s_ms.budget_y);
    // Абсолютная ось помнит выданное, а не положение: излишек сверх запаса
    // выйдет следующими отчётами.
    if (abs_x) s_ms.abs_x += mx;
    if (abs_y) s_ms.abs_y -= my;
    mouse_move(static_cast<int8_t>(mx), static_cast<int8_t>(my));

    // Колесо - в старшую половину порта кнопок.
    int32_t wheel = 0;
    if (report_field_read(map.field(Axis::Wheel), report, len, wheel) && wheel != 0) {
        const auto now_ms = static_cast<uint16_t>(platform::mono_us() / 1000u);
        wheel_add(wheel, now_ms);
        wheel_out(now_ms);
    }
}

} // namespace devices::hid
