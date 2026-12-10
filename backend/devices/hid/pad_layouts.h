// SPDX-License-Identifier: MIT
#pragma once

// Геймпады, которые нельзя читать по их дескриптору.
//
// Случаев два. Дескриптор врёт или не по силам разборщику (у DS4 и
// DualSense номеров отчёта больше потолка разборщика, 16) - раскладка берётся из
// таблицы по VID:PID. Дескриптора HID нет вовсе (Xbox, класс USB 0xFF) -
// пакет переводится в отчёт kPadReportBytes и читается картой kPadMap.
// Дальше оба случая идут общим путём, как любой геймпад HID.
//
// Порядок кнопок во всех раскладках один: нижняя, правая, левая, верхняя
// (A B X Y у Xbox), левый и правый бамперы, выбор, старт, нажатия левого и
// правого стиков, главная; у PlayStation за ними курки L2 и R2. Исключение -
// Switch Pro: ZL и ZR стоят сразу за бамперами, остальное сдвинуто на два.
//
// Раскладки сняты по фактам из драйверов Linux (hid-dr, hid-playstation,
// xpad); кода оттуда здесь нет.

#include <cstdint>

#include "devices/hid/report_map.h"

namespace devices::hid {

// Раскладка устройства вместо его дескриптора, nullptr - читать по
// дескриптору. desc_len - длина дескриптора: исправленная ревизия модели
// узнаётся по другой длине и читается по своему дескриптору.
const ReportMap* fixed_map(uint16_t vid, uint16_t pid, uint16_t desc_len);

// Отчёт, в который переводятся пакеты Xbox. Номера отчёта нет. Байт 0 -
// шляпка (0..7 по часовой от "вверх", 8 - покой), байты 1-2 - кнопки,
// 3-10 - X, Y, Rx, Ry по 16 разрядов со знаком (Y вниз положителен, как
// в HID), 11-12 - курки Z и Rz, 0..255.
inline constexpr uint8_t kPadReportBytes = 13;
extern const ReportMap kPadMap;

enum class XboxProto : uint8_t { X360, One };

// Пакет Xbox в отчёт. false - пакет не про кнопки и оси (светодиод,
// служебный пакет GIP), отчёт не тронут.
bool xbox_to_pad(XboxProto proto, const uint8_t* in, uint16_t len, uint8_t (&out)[kPadReportBytes]);

// Вид геймпада - для имён органов в редакторе профилей. Hid - раскладка по
// дескриптору, имён нет.
enum class PadKind : uint8_t { Hid, Xbox, Ds3, Ds4, DualSense, SwitchPro };

// Вид по VID:PID из таблицы раскладок. Xbox узнаётся по пути пакетов
// (kPadMap), не здесь.
PadKind pad_kind(uint16_t vid, uint16_t pid);

// Отчёт настройки (Feature), который геймпад ждёт до первого отчёта: номер и
// длина, len 0 - не нужен. Настоящий DualShock 3 по USB молчит, пока не
// прочитан 0xF2 (17 Б); клонам запрос не мешает.
struct PadStartReport {
    uint8_t id;
    uint8_t len;
};
inline constexpr uint8_t kPadStartReportMax = 17;
PadStartReport pad_start_report(PadKind kind);

// Имя вида, до 10 знаков.
const char* pad_kind_name(PadKind kind);

// Имя кнопки i в порядке раскладки, до 8 знаков; nullptr - имени нет.
const char* pad_button_name(PadKind kind, uint8_t i);

// Имя курка на оси Z (right = false) или Rz; nullptr - там не курок.
const char* pad_trigger_name(PadKind kind, bool right);

} // namespace devices::hid
